// SPDX-License-Identifier: GPL-2.0-only
#include "stage.h"

#include "hosts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crypto.h"
#include "wb.h"

#define CHUNK (4u * 1024 * 1024)
#define NODE 0x4000u
#define MAX_HASH_AREA (512u * 1024 * 1024)

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void wr64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static bool fail(char *err, size_t errn, const char *text) {
    snprintf(err, errn, "%s", text);
    return false;
}

// A base or program section: AES-CTR (3), or stored in clear (1) as in plaintext Switch 2 dumps,
// whose NCAs pkg.c already reads. Patch sections (BKTR, 4) are looked up as they are.
static bool plain_or_ctr_section(Nca *n, int fs_type, NcaSection *s) {
    return nca_section(n, fs_type, 3, s) || nca_section(n, fs_type, 1, s);
}
static bool data_section(Nca *base, Nca *patch, NcaSection *s) {
    return patch ? nca_section(patch, 0, 4, s) : plain_or_ctr_section(base, 0, s);
}

// ---- ExeFS

bool stage_exefs(Nca *program, uint64_t program_id, StageExefs *out, char *err, size_t errn) {
    memset(out, 0, sizeof(*out));
    NcaSection s;
    if (!plain_or_ctr_section(program, 1, &s)) return fail(err, errn, "The game's program has no code section (ExeFS).");
    uint64_t pfs_off = rd64(s.fs + 0x40), pfs_size = rd64(s.fs + 0x48);
    if (pfs_off + pfs_size > s.end - s.start || pfs_size > 96u * 1024 * 1024)
        return fail(err, errn, "The game's code section lies outside its NCA; the dump is damaged.");
    uint8_t h[16];
    if (!nca_section_read(program, &s, pfs_off, h, 16) || memcmp(h, "PFS0", 4))
        return fail(err, errn, "The game's code does not decrypt: the title key or the keys file does not fit the dump.");
    uint32_t count = rd32(h + 4), strsize = rd32(h + 8);
    if (!count || count > STAGE_MAX_FILES || strsize > 0x10000)
        return fail(err, errn, "The game's code section has an unexpected file table.");
    size_t table = 16 + 0x18 * (size_t)count + strsize;
    uint8_t *t = malloc(table + 1);
    if (!t || !nca_section_read(program, &s, pfs_off, t, table)) {
        free(t);
        return fail(err, errn, "The game's code section could not be read.");
    }
    t[table] = 0;
    bool ok = true, have[4] = {0};
    for (uint32_t i = 0; ok && i < count; i++) {
        const uint8_t *r = t + 16 + 0x18 * i;
        uint64_t off = rd64(r), size = rd64(r + 8);
        uint32_t name_at = rd32(r + 16);
        const char *name = name_at < strsize ? (const char *)t + 16 + 0x18 * count + name_at : "";
        if (!name[0] || strlen(name) >= 32 || strchr(name, '/') || strchr(name, '\\') || !strcmp(name, ".") ||
            !strcmp(name, "..") || table + off + size > pfs_size) {
            ok = false;
            break;
        }
        uint8_t *data = malloc(size ? (size_t)size : 1);
        if (!data || !nca_section_read(program, &s, pfs_off + table + off, data, (size_t)size)) {
            free(data);
            ok = false;
            break;
        }
        if (!strcmp(name, "main.npdm")) {
            out->game_npdm = data;
            out->game_npdm_size = (size_t)size;
            have[0] = true;
            continue;
        }
        StageFile *f = &out->files[out->count++];
        snprintf(f->name, sizeof(f->name), "%s", name);
        f->data = data;
        f->size = (size_t)size;
        have[1] |= !strcmp(name, "main");
        have[2] |= !strcmp(name, "rtld");
        have[3] |= !strcmp(name, "sdk");
    }
    free(t);
    if (!ok) {
        stage_exefs_free(out);
        return fail(err, errn, "A file in the game's code section is damaged or could not be read.");
    }
    if (!have[0] || !have[1] || !have[2] || !have[3]) {
        stage_exefs_free(out);
        return fail(err, errn, "The game's code section lacks main.npdm, main, rtld or sdk.");
    }
    const uint8_t *n = out->game_npdm;
    size_t nn = out->game_npdm_size;
    uint32_t aci = nn >= 0x80 ? rd32(n + 0x70) : 0, aci_size = nn >= 0x80 ? rd32(n + 0x74) : 0;
    if (nn < 0x80 || memcmp(n, "META", 4) || (uint64_t)aci + aci_size > nn || aci_size < 0x40 || memcmp(n + aci, "ACI0", 4) ||
        rd64(n + aci + 0x10) != program_id) {
        stage_exefs_free(out);
        return fail(err, errn, "The game's main.npdm does not name this program; the dump is damaged.");
    }
    return true;
}

void stage_exefs_free(StageExefs *x) {
    for (int i = 0; i < x->count; i++) free(x->files[i].data);
    free(x->game_npdm);
    memset(x, 0, sizeof(*x));
}

StageFile *stage_file(StageExefs *x, const char *name) {
    for (int i = 0; i < x->count; i++)
        if (!strcmp(x->files[i].name, name)) return &x->files[i];
    return NULL;
}

// sha256 of Seedsow's main.npdm with the transplanted fields zeroed (1604 bytes)
static const uint8_t HOST_MASKED[32] = {0x3b, 0xc1, 0x52, 0x4a, 0xb3, 0xfe, 0xe8, 0xaa, 0x35, 0x67, 0xb8,
                                        0xae, 0xcc, 0x28, 0x06, 0x91, 0x9d, 0x6e, 0x65, 0xf1, 0x4a, 0xe4,
                                        0xf7, 0x91, 0xb4, 0x8e, 0x4a, 0xd3, 0x74, 0xbf, 0x97, 0x69};
static const uint8_t META_FIELDS[][2] = {{0x0C, 0x0D}, {0x0E, 0x10}, {0x14, 0x18}, {0x1C, 0x20}};

bool host_npdm_valid(const uint8_t *npdm, size_t n) {
    if (n != 1604) return false;
    uint8_t *copy = malloc(n), digest[32];
    if (!copy) return false;
    memcpy(copy, npdm, n);
    for (int i = 0; i < 4; i++) memset(copy + META_FIELDS[i][0], 0, META_FIELDS[i][1] - META_FIELDS[i][0]);
    fsha256(copy, n, digest);
    free(copy);
    return !memcmp(digest, HOST_MASKED, 32);
}

bool stage_npdm(const uint8_t *host, size_t host_size, const uint8_t *game, size_t game_size, uint8_t **out, char *err,
                size_t errn) {
    // A second look at an NPDM already checked where it was read (hosts_npdm -> npdm_host_ok: a
    // Switch 1 host's ACID signature, a Switch 2 host's code data under the key its own ACID carries).
    // Nintendo's RSA-3072 ACID key is not known here, so a Switch 2 NPDM's signature cannot be checked
    // at all and its shape is as far as this gets; the console's Loader checks the ACID at launch.
    if (!host_npdm_valid(host, host_size) && !npdm_acid_signed(host, host_size) &&
        npdm_acid_key_bits(host, host_size) != 3072)
        return fail(err, errn, "The host's NPDM SeedSwap found is not signed by Nintendo.");
    if (game_size < 0x20 || memcmp(game, "META", 4)) return fail(err, errn, "The game's main.npdm is damaged.");
    uint8_t *n = malloc(host_size);
    if (!n) return fail(err, errn, "Not enough memory.");
    memcpy(n, host, host_size);
    for (int i = 0; i < 4; i++)
        memcpy(n + META_FIELDS[i][0], game + META_FIELDS[i][0], META_FIELDS[i][1] - META_FIELDS[i][0]);
    *out = n;
    return true;
}

static int cmp_file(const void *a, const void *b) { return strcmp(((const StagePfsFile *)a)->name, ((const StagePfsFile *)b)->name); }

static size_t pad_of(const StagePfsFile *f, size_t npdm_pad) { return strcmp(f->name, "main.npdm") ? 0 : npdm_pad; }

static size_t pfs0_header(StagePfsFile *f, int n, uint8_t *out, size_t npdm_pad) {
    qsort(f, (size_t)n, sizeof(f[0]), cmp_file);
    size_t names = 0;
    for (int i = 0; i < n; i++) names += strlen(f[i].name) + 1;
    size_t header = 16 + 0x18 * (size_t)n + names;
    if (!out) return header;
    memset(out, 0, header);
    memcpy(out, "PFS0", 4);
    wr32(out + 4, (uint32_t)n);
    wr32(out + 8, (uint32_t)names);
    size_t name_at = 0;
    uint64_t at = 0;
    for (int i = 0; i < n; i++) {
        uint8_t *r = out + 16 + 0x18 * i;
        wr64(r, at);
        wr64(r + 8, f[i].size);
        wr32(r + 16, (uint32_t)name_at);
        memcpy(out + 16 + 0x18 * n + name_at, f[i].name, strlen(f[i].name) + 1);
        name_at += strlen(f[i].name) + 1;
        at += f[i].size + pad_of(&f[i], npdm_pad);
    }
    return header;
}

size_t stage_pfs0_header(StagePfsFile *f, int n, uint8_t *out) { return pfs0_header(f, n, out, 0); }

size_t stage_image_size(size_t unpadded) {
    if (unpadded <= STAGE_EXEFS_PAD) return STAGE_EXEFS_PAD;
    size_t mib = (size_t)1 << 20;
    return (unpadded + mib - 1) / mib * mib + STAGE_EXEFS_ROOM;
}

bool stage_image(const StageExefs *x, const uint8_t *npdm, size_t npdm_size, size_t npdm_pad, uint8_t **image,
                 size_t *unpadded, char *err, size_t errn) {
    StagePfsFile f[STAGE_MAX_FILES + 1];
    int n = 0;
    for (int i = 0; i < x->count; i++) f[n++] = (StagePfsFile){x->files[i].name, x->files[i].data, x->files[i].size};
    f[n++] = (StagePfsFile){"main.npdm", npdm, npdm_size};
    size_t header = pfs0_header(f, n, NULL, npdm_pad), total = header;
    for (int i = 0; i < n; i++) total += f[i].size + pad_of(&f[i], npdm_pad);
    if (total > STAGE_EXEFS_MAX) {
        snprintf(err, errn, "The game's code is %zu bytes, more than the %u MiB a SeedSwap game image can hold.", total,
                 (unsigned)(STAGE_EXEFS_MAX >> 20));
        return false;
    }
    uint8_t *img = calloc(1, stage_image_size(total));
    if (!img) return fail(err, errn, "Not enough memory.");
    pfs0_header(f, n, img, npdm_pad);
    size_t at = header;
    for (int i = 0; i < n; i++) {
        memcpy(img + at, f[i].data, f[i].size);
        at += f[i].size + pad_of(&f[i], npdm_pad);
    }
    *image = img;
    *unpadded = total;
    return true;
}

// ---- permissions

typedef struct {
    const uint8_t *aci, *acid;
    uint32_t aci_size, acid_size;
    uint32_t acid_hdr;   // where the ACID header starts: 0x200 (Switch 1, RSA-2048), 0x300 (Switch 2, RSA-3072)
    const uint8_t *data;
    size_t size;
} Npdm;

static bool npdm_open(const uint8_t *d, size_t n, Npdm *x) {
    if (n < 0x80 || memcmp(d, "META", 4)) return false;
    uint32_t a = rd32(d + 0x70), as = rd32(d + 0x74), b = rd32(d + 0x78), bs = rd32(d + 0x7c);
    if ((uint64_t)a + as > n || (uint64_t)b + bs > n || as < 0x40 || bs < 0x240) return false;
    x->aci = d + a;
    x->aci_size = as;
    x->acid = d + b;
    x->acid_size = bs;
    if (memcmp(x->aci, "ACI0", 4)) return false;
    if (!memcmp(x->acid + 0x200, "ACID", 4)) x->acid_hdr = 0x200;
    else if (bs >= 0x340 && !memcmp(x->acid + 0x300, "ACID", 4)) x->acid_hdr = 0x300;
    else return false;
    return true;
}

static const uint8_t *region(const uint8_t *block, uint32_t block_size, uint32_t at, uint32_t *size) {
    uint32_t off = rd32(block + at), sz = rd32(block + at + 4);
    if ((uint64_t)off + sz > block_size) { *size = 0; return block; }
    *size = sz;
    return block + off;
}

// A kernel capability word's type: the number of low one bits (32 = an empty word, skipped).
static int cap_id(uint32_t v) {
    int k = 0;
    while (k < 32 && (v >> k & 1)) k++;
    return k;
}

int npdm_fit_acid(uint8_t *npdm, size_t n, char *note, size_t noten) {
    note[0] = 0;
    Npdm x;
    if (!npdm_open(npdm, n, &x)) return -1;
    uint8_t *aci = npdm + (x.aci - npdm);
    uint32_t koff = rd32(aci + 0x30), kn = rd32(aci + 0x34), dn;
    const uint8_t *dk = region(x.acid, x.acid_size, x.acid_hdr + 0x30, &dn);
    if ((uint64_t)koff + kn > x.aci_size) return -1;
    uint8_t *k = aci + koff;
    int changed = 0;
    for (uint32_t i = 0; i + 4 <= kn; i += 4) {
        uint32_t v = rd32(k + i), want = v;
        int id = cap_id(v);
        if (id < 13 || id > 16) continue;   // application type, kernel version, handle table, debug flags
        uint32_t r = 0;
        bool found = false;
        for (uint32_t j = 0; !found && j + 4 <= dn; j += 4)
            if (cap_id(rd32(dk + j)) == id) found = true, r = rd32(dk + j);
        if (!found) want = 0xFFFFFFFFu;   // the ACID has none: the word goes (an empty word is skipped)
        else if (id == 13 || id == 14) want = r;   // must equal
        else if (id == 15) {   // the handle table no larger than the ACID's
            uint32_t size = (v >> 16) & 0x3ff, limit = (r >> 16) & 0x3ff;
            if (size > limit) want = (v & ~(0x3ffu << 16)) | limit << 16;
        } else {   // debug flags: a subset of the ACID's, at most one
            uint32_t flags = (v >> 17) & 7 & (r >> 17) & 7;
            flags &= (uint32_t)-(int32_t)flags;   // the lowest one
            want = 0xFFFFu | flags << 17;
        }
        if (want == v) continue;
        char item[64];
        if (id == 14 && want != 0xFFFFFFFFu)
            snprintf(item, sizeof(item), "kernel version %u.%u to %u.%u", v >> 19, (v >> 15) & 0xf, want >> 19,
                     (want >> 15) & 0xf);
        else
            snprintf(item, sizeof(item), "%s %s", id == 13 ? "program type" : id == 14 ? "kernel version"
                     : id == 15 ? "handle table" : "debug flags", want == 0xFFFFFFFFu ? "removed" : "lowered");
        size_t at = strlen(note);
        snprintf(note + at, noten - at, "%s%s", at ? ", " : "", item);
        wr32(k + i, want);
        changed++;
    }
    return changed;
}

// The ACI0's file-system access header: u8 version, u64 flags at +4, then offset/size pairs (from its start) of
// the content-owner info (+0xc) and the save-data-owner info (+0x14). The latter is a u32 count, one access byte
// per owner, padding to 4, then the owners' IDs.
int npdm_save_owners(const uint8_t *npdm, size_t n, uint64_t *out, int max) {
    Npdm x;
    if (!npdm_open(npdm, n, &x)) return -1;
    uint32_t fn;
    const uint8_t *f = region(x.aci, x.aci_size, 0x20, &fn);
    if (fn < 0x1c) return fn ? -1 : 0;
    uint32_t so = rd32(f + 0x14), ss = rd32(f + 0x18);
    if (!ss) return 0;
    if (ss < 4 || (uint64_t)so + ss > fn) return -1;
    uint32_t count = rd32(f + so), ids = 4 + ((count + 3) & ~3u);
    if (count > 256 || (uint64_t)ids + 8ull * count > ss) return -1;
    for (uint32_t i = 0; i < count && (int)i < max; i++) out[i] = rd64(f + so + ids + 8 * i);
    return (int)count;
}

static uint64_t fs_flags(const uint8_t *block, uint32_t block_size, uint32_t at) {
    uint32_t n;
    const uint8_t *r = region(block, block_size, at, &n);
    return n >= 12 ? rd64(r + 4) : 0;
}

typedef struct {
    uint32_t syscalls[8];      // bitmap of 256
    bool thread;
    int lowest, highest, min_core, max_core;
    int handle_table, program_type, debug_flags;
    char kernel_version[12];
    uint32_t other[32];
    int other_count;
} Kcaps;

static void kcaps(const uint8_t *block, uint32_t block_size, uint32_t at, Kcaps *k) {
    memset(k, 0, sizeof(*k));
    k->handle_table = k->program_type = k->debug_flags = -1;
    uint32_t n;
    const uint8_t *r = region(block, block_size, at, &n);
    for (uint32_t i = 0; i + 4 <= n; i += 4) {
        uint32_t v = rd32(r + i);
        int ones = 0;
        while (ones < 32 && (v >> ones & 1)) ones++;
        if (ones == 3) {
            k->thread = true;
            k->lowest = (v >> 4) & 0x3f;
            k->highest = (v >> 10) & 0x3f;
            k->min_core = (v >> 16) & 0xff;
            k->max_core = (v >> 24) & 0xff;
        } else if (ones == 4) {
            uint32_t index = v >> 29, mask = (v >> 5) & 0xffffff;
            for (int b = 0; b < 24; b++)
                if (mask >> b & 1 && index * 24 + b < 256) k->syscalls[(index * 24 + b) / 32] |= 1u << ((index * 24 + b) % 32);
        } else if (ones == 13) k->program_type = (v >> 14) & 7;
        else if (ones == 14) snprintf(k->kernel_version, sizeof(k->kernel_version), "%u.%u", v >> 19, (v >> 15) & 0xf);
        else if (ones == 15) k->handle_table = (v >> 16) & 0x3ff;
        else if (ones == 16) k->debug_flags = (v >> 17) & 7;
        else if (k->other_count < 32) k->other[k->other_count++] = v;
    }
}

static const char *FS_BITS[64] = {
    [0] = "ApplicationInfo", [1] = "BootModeControl", [2] = "Calibration", [3] = "SystemSaveData", [4] = "GameCard",
    [5] = "SaveDataBackUp", [6] = "SaveDataManagement", [7] = "BisAllRaw", [8] = "GameCardRaw",
    [9] = "GameCardPrivate", [10] = "SetTime", [11] = "ContentManager", [12] = "ImageManager", [13] = "CreateSaveData",
    [14] = "SystemSaveDataManagement", [15] = "BisFileSystem", [16] = "SystemUpdate", [17] = "SaveDataMeta",
    [18] = "DeviceSaveData", [19] = "SettingsControl", [20] = "SystemData", [21] = "SdCard", [22] = "Host",
    [23] = "FillBis", [24] = "CorruptSaveData", [25] = "SaveDataForDebug", [26] = "FormatSdCard", [27] = "GetRightsId",
    [28] = "RegisterExternalKey", [29] = "RegisterUpdatePartition", [30] = "SaveDataTransfer",
    [31] = "DeviceDetection", [32] = "AccessFailureResolution", [33] = "SaveDataTransferVersion2",
    [34] = "RegisterProgramIndexMapInfo", [35] = "CreateOwnSaveData", [36] = "MoveCacheStorage", [62] = "Debug",
    [63] = "FullPermission"};

static bool has_service(const uint8_t *r, uint32_t n, const uint8_t *entry) {
    for (uint32_t at = 0; at < n;) {
        uint32_t len = (r[at] & 7) + 1;
        if (at + 1 + len > n) break;
        if (r[at] == entry[0] && !memcmp(r + at + 1, entry + 1, len)) return true;
        at += 1 + len;
    }
    return false;
}

static int add_line(PolicyLine *out, int n, int max, int level, const char *text) {
    if (n >= max) return n;
    out[n].level = level;
    snprintf(out[n].text, sizeof(out[n].text), "%s", text);
    return n + 1;
}

int stage_policy(const uint8_t *game, size_t game_size, const uint8_t *host, size_t host_size, int device_save,
                 const char *host_name, PolicyLine *out, int max) {
    const char *H = host_name && host_name[0] ? host_name : "the host";
    Npdm g, h;
    int n = 0;
    char text[320];
    if (!npdm_open(game, game_size, &g) || !npdm_open(host, host_size, &h))
        return add_line(out, n, max, POLICY_WARNING, "The game's permissions could not be read.");
    bool gaps = false;
    // services
    uint32_t gs, hs;
    const uint8_t *gr = region(g.aci, g.aci_size, 0x28, &gs), *hr = region(h.aci, h.aci_size, 0x28, &hs);
    char missing[256] = "";
    bool jit = false;
    for (uint32_t at = 0; at < gs;) {
        uint32_t len = (gr[at] & 7) + 1;
        if (at + 1 + len > gs) break;
        if (!has_service(hr, hs, gr + at)) {
            char name[12];
            snprintf(name, sizeof(name), "%.*s", (int)len, (const char *)gr + at + 1);
            if (!strncmp(name, "jit", 3)) jit = true;
            else if (strlen(missing) + strlen(name) + 3 < sizeof(missing))
                snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s%s", missing[0] ? ", " : "", name);
        }
        at += 1 + len;
    }
    if (jit) {
        gaps = true;
        snprintf(text, sizeof(text), "The game asks for the JIT service (jit:u), which %s may not use and which Switch 2 "
                 "does not have. It will close at start.", H);
        n = add_line(out, n, max, POLICY_BLOCKER, text);
    }
    if (missing[0]) {
        gaps = true;
        snprintf(text, sizeof(text), "The game asks for system services that %s is not allowed to open: %s. Opening "
                 "them fails; many games only use such services optionally and run anyway.", H, missing);
        n = add_line(out, n, max, POLICY_WARNING, text);
    }
    // file-system rights
    uint64_t host_fs = fs_flags(h.aci, h.aci_size, 0x20) & fs_flags(h.acid, h.acid_size, h.acid_hdr + 0x20);
    uint64_t game_fs = fs_flags(g.aci, g.aci_size, 0x20);
    for (int bit = 0; bit < 64; bit++) {
        if (!((game_fs & ~host_fs) >> bit & 1)) continue;
        gaps = true;
        if (bit == 18) {
            snprintf(text, sizeof(text), "The game declares device save data (a save shared by all users); %s has "
                     "no right to it.%s", H, device_save == 2 ? " The fix applied here redirects it to the account save."
                     : device_save == 1 ? " Its code mounts it (nn::fs::MountDeviceSaveData), and the refused mount "
                     "usually closes the game at start. There is no fix for this game yet."
                     : " Its main program does not mount it directly, so this may not matter.");
            n = add_line(out, n, max, device_save == 2 ? POLICY_NOTE : POLICY_WARNING, text);
        } else {
            char unknown[12];
            snprintf(unknown, sizeof(unknown), "bit%d", bit);
            snprintf(text, sizeof(text), "The game declares the file-system right %s, which %s lacks. A call that "
                     "needs it is refused.", FS_BITS[bit] ? FS_BITS[bit] : unknown, H);
            n = add_line(out, n, max, POLICY_WARNING, text);
        }
    }
    Kcaps gk, hk;
    kcaps(g.aci, g.aci_size, 0x30, &gk);
    kcaps(h.aci, h.aci_size, 0x30, &hk);
    char calls[160] = "";
    bool jit_calls = false;
    for (int s = 0; s < 256; s++)
        if ((gk.syscalls[s / 32] >> (s % 32) & 1) && !(hk.syscalls[s / 32] >> (s % 32) & 1)) {
            if (s == 0x4b || s == 0x4c) jit_calls = true;
            if (strlen(calls) + 32 < sizeof(calls))
                snprintf(calls + strlen(calls), sizeof(calls) - strlen(calls), "%s%#04x%s", calls[0] ? ", " : "", s,
                         s == 0x4b ? " CreateCodeMemory (JIT)" : s == 0x4c ? " ControlCodeMemory (JIT)" : "");
        }
    if (calls[0]) {
        gaps = true;
        snprintf(text, sizeof(text), "The game may use system calls that %s's signed permissions do not include: %s. "
                 "The kernel refuses them%s.", H, calls, jit_calls ? "; a game that needs JIT closes at start" : "");
        n = add_line(out, n, max, jit_calls ? POLICY_BLOCKER : POLICY_WARNING, text);
    }
    if (!(gk.thread && hk.thread && hk.highest <= gk.highest && gk.lowest <= hk.lowest && hk.min_core <= gk.min_core &&
          gk.max_core <= hk.max_core)) {
        gaps = true;
        snprintf(text, sizeof(text), "The game wants thread priorities or CPU cores outside what %s may use. Creating "
                 "such a thread fails.", H);
        n = add_line(out, n, max, POLICY_WARNING, text);
    }
    if (gk.handle_table > (hk.handle_table < 0 ? 0 : hk.handle_table)) {
        gaps = true;
        snprintf(text, sizeof(text), "The game asks for a larger handle table (%d) than %s has (%d); a game that opens "
                 "very many handles could run out.", gk.handle_table, H, hk.handle_table);
        n = add_line(out, n, max, POLICY_WARNING, text);
    }
    if (gk.program_type != hk.program_type || gk.debug_flags != hk.debug_flags) {
        gaps = true;
        snprintf(text, sizeof(text), "The game's kernel settings (program type or debug flags) differ from %s's.", H);
        n = add_line(out, n, max, POLICY_WARNING, text);
    }
    for (int i = 0; i < gk.other_count; i++) {
        bool found = false;
        for (int j = 0; j < hk.other_count; j++) found |= gk.other[i] == hk.other[j];
        if (!found) {
            gaps = true;
            snprintf(text, sizeof(text), "The game declares kernel capabilities (memory maps or interrupts) that %s's do "
                     "not include.", H);
            n = add_line(out, n, max, POLICY_WARNING, text);
            break;
        }
    }
    if (!gaps) {
        snprintf(text, sizeof(text), "Everything the game declares (services, file-system rights, system calls, threads) is "
                 "covered by %s's signed permissions.", H);
        n = add_line(out, n, max, POLICY_OK, text);
    }
    if (strcmp(gk.kernel_version, hk.kernel_version)) {
        snprintf(text, sizeof(text), "The game was built for kernel %s and runs with %s's declared %s (harmless).",
                 gk.kernel_version, H, hk.kernel_version);
        n = add_line(out, n, max, POLICY_NOTE, text);
    }
    return n;
}

// ---- RomFS

typedef struct {
    uint64_t virt, len, phys, upper;
    uint8_t src;       // 0 base, 1 patch
    uint8_t raw;       // stored unencrypted
    uint8_t sparse;    // base, stored packed at `pos` (NCA offset) but encrypted for its section offset `phys`
    uint64_t pos;
} Extent;

typedef struct {
    Nca *base, *patch;
    NcaSection bs, ps;
    const uint8_t *fs;          // the IVFC header's section (patch when patched)
    int levels;
    uint64_t off[6], size[6];
    uint32_t log2[6];
    uint64_t vsize;             // the (patched) section's size
    Extent *ext;
    size_t next, cap;
    // a sparse base section (cartridge base with a bundled update): its map, 20-byte rows (virtual offset,
    // packed offset, storage 0 = held / 1 = absent); sp_count 0 with sparse set = nothing held at all
    bool sparse;
    uint8_t *sp_rows;
    uint32_t sp_count;
    uint64_t sp_phys, sp_table, sp_upper;
    // the compression layer (newer games): the hash tree's data level holds packed blocks and, at pk_off, their
    // table (a bucket tree of 0x18-byte rows); the RomFS is what those blocks unpack to
    bool packed;
    uint64_t pk_off, pk_size;
    uint8_t pk_hdr[16];
    VfsFile *pk_file;           // the data level as staged on the SD card, while it is unpacked
    // the data level's hash table, for the blocks unpack reads back from the card
    const uint8_t *table;
    uint64_t table_size, data_size;
    size_t block;
    uint8_t *seen;              // blocks already checked on the card
    char *err;
    size_t errn;
} Romfs;

static bool push(Romfs *r, Extent e) {
    if (r->next == r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 1024;
        Extent *x = realloc(r->ext, cap * sizeof(Extent));
        if (!x) return false;
        r->ext = x;
        r->cap = cap;
    }
    r->ext[r->next++] = e;
    return true;
}

typedef bool (*TreeRead)(Romfs *r, uint64_t off, void *buf, size_t n);
static bool patch_meta_read(Romfs *r, uint64_t off, void *buf, size_t n) {
    return nca_section_read(r->patch, &r->ps, off, buf, n);
}
// The sparse map lies after the packed data, encrypted with the section's counter whose low 32 bits are the
// sparse generation << 16.
static bool sparse_meta_read(Romfs *r, uint64_t off, void *buf, size_t n) {
    return nca_read_ctr(r->base, r->sp_phys + r->sp_table + off, buf, n, r->sp_upper);
}

// A bucket tree (the patch's tables, or a sparse map): its rows, entry_size bytes each.
static bool bucket_tree_from(Romfs *r, TreeRead read, uint64_t table_off, uint64_t table_size, const uint8_t *hdr,
                             size_t entry_size, uint8_t **rows_out, uint32_t *count_out, uint64_t *end_out);
static bool bucket_tree(Romfs *r, uint64_t table_off, uint64_t table_size, const uint8_t *hdr, size_t entry_size,
                        uint8_t **rows_out, uint32_t *count_out, uint64_t *end_out) {
    return bucket_tree_from(r, patch_meta_read, table_off, table_size, hdr, entry_size, rows_out, count_out, end_out);
}
static bool bucket_tree_from(Romfs *r, TreeRead read, uint64_t table_off, uint64_t table_size, const uint8_t *hdr,
                             size_t entry_size, uint8_t **rows_out, uint32_t *count_out, uint64_t *end_out) {
    if (memcmp(hdr, "BKTR", 4)) return fail(r->err, r->errn, "The update's patch tables are damaged (no BKTR header).");
    int32_t count = (int32_t)rd32(hdr + 8);
    if (count <= 0 || count > 10000000) return fail(r->err, r->errn, "The update's patch tables are damaged.");
    uint64_t per_set = (NODE - 0x10) / entry_size, per_node = (NODE - 0x10) / 8;
    uint64_t sets = ((uint64_t)count + per_set - 1) / per_set, l2 = 0;
    if (sets > per_node) {
        l2 = (sets + per_node - 1) / per_node;
        l2 = (sets - (per_node - (l2 - 1)) + per_node - 1) / per_node;
    }
    uint64_t entries_start = table_off + (1 + l2) * NODE;
    if ((1 + l2 + sets) * NODE > table_size) return fail(r->err, r->errn, "The update's patch tables do not fit their area.");
    uint8_t *node = malloc(NODE), *rows = malloc((size_t)count * entry_size);
    if (!node || !rows) {
        free(node);
        free(rows);
        return fail(r->err, r->errn, "Not enough memory.");
    }
    bool ok = read(r, table_off, node, 16) && rd32(node) == 0 && (int32_t)rd32(node + 4) > 0;
    *end_out = ok ? rd64(node + 8) : 0;
    uint32_t got = 0;
    for (uint64_t i = 0; ok && i < sets; i++) {
        ok = read(r, entries_start + i * NODE, node, NODE);
        uint32_t index = rd32(node), n = rd32(node + 4);
        ok = ok && index == i && n > 0 && n <= per_set && got + n <= (uint32_t)count;
        if (ok) {
            memcpy(rows + (size_t)got * entry_size, node + 16, (size_t)n * entry_size);
            got += n;
        }
    }
    free(node);
    if (!ok || got != (uint32_t)count) {
        free(rows);
        return fail(r->err, r->errn, "The update's patch tables do not decrypt or are damaged: the update's ticket or the "
                    "keys file does not fit.");
    }
    *rows_out = rows;
    *count_out = got;
    return true;
}

static const char SPARSE_HOLE[] =
    "This update needs parts of the base game that the cartridge image does not hold: a cartridge that carries an "
    "update keeps only what that update reads. Convert the cartridge image without another update (its own update is "
    "used then), or use a full dump of the base game.";

// The map of a sparse base section (sw2_sparse.py on the PC is the same reader).
static bool sparse_load(Romfs *r) {
    const uint8_t *fs = r->bs.fs;
    r->sparse = true;
    int32_t count = (int32_t)rd32(fs + 0x160);
    if (count == 0) return true;   // the cartridge holds nothing of this section
    r->sp_table = rd64(fs + 0x148);
    uint64_t table_size = rd64(fs + 0x150);
    r->sp_phys = rd64(fs + 0x168);
    uint64_t generation = (uint64_t)fs[0x170] | (uint64_t)fs[0x171] << 8;
    r->sp_upper = (r->bs.upper & 0xFFFFFFFF00000000ull) | generation << 16;
    uint64_t end = 0, size = r->bs.end - r->bs.start;
    if (count < 0 || !bucket_tree_from(r, sparse_meta_read, 0, table_size, fs + 0x158, 20, &r->sp_rows, &r->sp_count, &end))
        return fail(r->err, r->errn, "The cartridge's base game is stored sparse, and its map does not decrypt or is "
                    "damaged: the keys file does not fit, or the cartridge image is damaged.");
    bool ok = end == size && rd64(r->sp_rows) == 0;
    for (uint32_t i = 0; ok && i < r->sp_count; i++) {
        const uint8_t *e = r->sp_rows + 20 * (size_t)i;
        uint64_t v = rd64(e), p = rd64(e + 8), stop = i + 1 < r->sp_count ? rd64(e + 20) : size;
        uint32_t storage = rd32(e + 16);
        ok = v < stop && storage <= 1 && (storage || (p + (stop - v) <= r->sp_table && ((p - v) & 15) == 0));
    }
    if (!ok) return fail(r->err, r->errn, "The cartridge's base game is stored sparse, and its map is damaged.");
    return true;
}

// A piece of the base section [p, p+len) placed at virt: through the sparse map when there is one.
static bool push_base(Romfs *r, uint64_t virt, uint64_t len, uint64_t p) {
    if (!r->sparse)
        return push(r, (Extent){virt, len, p, r->bs.upper, 0, 0, 0, 0}) || fail(r->err, r->errn, "Not enough memory.");
    uint64_t size = r->bs.end - r->bs.start;
    while (len) {
        if (!r->sp_count) return fail(r->err, r->errn, SPARSE_HOLE);
        uint32_t lo = 0, hi = r->sp_count;
        while (hi - lo > 1) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (rd64(r->sp_rows + 20 * (size_t)mid) <= p) lo = mid;
            else hi = mid;
        }
        const uint8_t *e = r->sp_rows + 20 * (size_t)lo;
        uint64_t rv = rd64(e), rp = rd64(e + 8), stop = lo + 1 < r->sp_count ? rd64(e + 20) : size;
        if (rd32(e + 16) != 0 || p < rv || p >= stop) return fail(r->err, r->errn, SPARSE_HOLE);
        uint64_t k = stop - p < len ? stop - p : len;
        if (!push(r, (Extent){virt, k, p, r->bs.upper, 0, 0, 1, r->sp_phys + rp + (p - rv)}))
            return fail(r->err, r->errn, "Not enough memory.");
        virt += k;
        p += k;
        len -= k;
    }
    return true;
}

static bool plan(Romfs *r) {
    if (!plain_or_ctr_section(r->base, 0, &r->bs))
        return fail(r->err, r->errn, "The base game's program has no game data (RomFS) section that SeedSwap can read.");
    if (r->patch && !nca_section(r->patch, 0, 4, &r->ps))
        return fail(r->err, r->errn, "The update's program has no patch for the game data (BKTR section).");
    r->fs = r->patch ? r->ps.fs : r->bs.fs;
    if (memcmp(r->fs + 8, "IVFC", 4)) return fail(r->err, r->errn, "The game data has no hash tree (IVFC).");
    uint32_t layers = rd32(r->fs + 0x14);
    if (layers < 2 || layers > 7 || rd32(r->fs + 0x10) > 0x40)
        return fail(r->err, r->errn, "The game data's hash tree has an unexpected shape.");
    r->levels = (int)layers - 1;
    for (int l = 0; l < r->levels; l++) {
        r->off[l] = rd64(r->fs + 0x18 + 0x18 * l);
        r->size[l] = rd64(r->fs + 0x20 + 0x18 * l);
        r->log2[l] = rd32(r->fs + 0x28 + 0x18 * l);
        if (r->log2[l] < 9 || r->log2[l] > 24) return fail(r->err, r->errn, "The game data's hash tree has an unexpected block size.");
    }
    int d = r->levels - 1;
    for (int l = 0; l < d; l++)
        if (r->off[l] + r->size[l] > r->off[d])
            return fail(r->err, r->errn, "The game data's hash tree is laid out in a way SeedSwap does not handle.");
    if (r->off[d] > MAX_HASH_AREA) return fail(r->err, r->errn, "The game data's hash tree is larger than expected.");
    // The compression layer sits above the hash tree (Atmosphère's NcaFileSystemDriver: integrity, then
    // compression). Patched, it is the update's: the base game is then read below both.
    const uint8_t *cfs = r->patch ? r->ps.fs : r->bs.fs;
    r->pk_off = rd64(cfs + 0x178);
    r->pk_size = rd64(cfs + 0x180);
    r->packed = r->pk_off && r->pk_size;
    if (r->packed) {
        memcpy(r->pk_hdr, cfs + 0x188, 16);
        if (memcmp(r->pk_hdr, "BKTR", 4) || r->pk_off > r->size[d] || r->pk_size > r->size[d] - r->pk_off)
            return fail(r->err, r->errn, "The game data's compression table is damaged.");
    }
    if (!memcmp(r->bs.fs + 0x158, "BKTR", 4)) {
        if (!r->patch)
            return fail(r->err, r->errn, "This base game is stored sparse (a cartridge that carries an update keeps only "
                        "what that update reads), so it can only be converted together with an update.");
        if (!sparse_load(r)) return false;
    } else {
        for (int i = 0x148; i < 0x178; i++)
            if (r->bs.fs[i]) return fail(r->err, r->errn, "This game stores its data in a sparse layout that SeedSwap does "
                                         "not read.");
    }
    if (!r->patch) {
        r->vsize = r->bs.end - r->bs.start;
        if (r->off[d] + r->size[d] > r->vsize) return fail(r->err, r->errn, "The game data runs past its section; the dump is damaged.");
        return push_base(r, 0, r->vsize, 0);
    }
    const uint8_t *fs = r->ps.fs;
    for (int i = 0x148; i < 0x178; i++)
        if (fs[i]) return fail(r->err, r->errn, "This update stores its data in a sparse layout that SeedSwap does not "
                               "read.");
    uint8_t *ind = NULL, *ctr = NULL;
    uint32_t nind = 0, nctr = 0;
    uint64_t ctr_end = 0;
    if (!bucket_tree(r, rd64(fs + 0x100), rd64(fs + 0x108), fs + 0x110, 20, &ind, &nind, &r->vsize)) return false;
    if (!bucket_tree(r, rd64(fs + 0x120), rd64(fs + 0x128), fs + 0x130, 16, &ctr, &nctr, &ctr_end)) {
        free(ind);
        return false;
    }
    bool ok = rd64(ind) == 0 && rd64(ctr) == 0 && r->off[d] + r->size[d] <= r->vsize;
    uint64_t base_size = r->bs.end - r->bs.start;
    uint32_t j = 0;
    for (uint32_t i = 0; ok && i < nind; i++) {
        const uint8_t *e = ind + 20 * (size_t)i;
        uint64_t v = rd64(e), p = rd64(e + 8), end = i + 1 < nind ? rd64(ind + 20 * (size_t)(i + 1)) : r->vsize;
        uint32_t storage = rd32(e + 16);
        if (!(v < end) || storage > 1 || p + (end - v) > (storage ? ctr_end : base_size) || (int64_t)p < 0) {
            ok = false;
            break;
        }
        if (storage == 0) {
            if (!push_base(r, v, end - v, p)) {   // its own sentence (memory, or a piece a sparse base lacks)
                free(ind);
                free(ctr);
                return false;
            }
            continue;
        }
        // in the patch: split where the encryption entries change
        uint64_t at = p, left = end - v, virt = v;
        while (ok && left) {
            while (j + 1 < nctr && rd64(ctr + 16 * (size_t)(j + 1)) <= at) j++;
            while (j > 0 && rd64(ctr + 16 * (size_t)j) > at) j--;
            const uint8_t *c = ctr + 16 * (size_t)j;
            uint64_t c_end = j + 1 < nctr ? rd64(ctr + 16 * (size_t)(j + 1)) : ctr_end;
            if (c_end <= at || c[8] > 1) { ok = false; break; }
            uint64_t k = c_end - at < left ? c_end - at : left;
            uint64_t upper = (r->ps.upper & 0xFFFFFFFF00000000ull) | rd32(c + 12);
            ok = push(r, (Extent){virt, k, at, upper, 1, c[8] == 1, 0, 0});
            at += k;
            virt += k;
            left -= k;
        }
    }
    free(ind);
    free(ctr);
    if (!ok) return fail(r->err, r->errn, "The update's patch tables point outside the game data: the update does not "
                         "belong to this base game, or one of the files is damaged.");
    return true;
}

static int cmp_extent(const void *a, const void *b) {
    const Extent *x = a, *y = b;
    if (x->src != y->src) return x->src < y->src ? -1 : 1;
    return x->phys < y->phys ? -1 : x->phys > y->phys ? 1 : 0;
}

static int cmp_virt(const void *a, const void *b) {
    const Extent *x = a, *y = b;
    return x->virt < y->virt ? -1 : x->virt > y->virt ? 1 : 0;
}

static bool extent_read(Romfs *r, const Extent *e, uint64_t skip, uint8_t *buf, size_t n) {
    if (e->src == 0 && e->sparse)
        return nca_read_ctr_at(r->base, e->pos + skip, r->bs.start + e->phys + skip, buf, n, e->upper);
    if (e->src == 0 && r->bs.encryption == 1) return nca_read_raw(r->base, r->bs.start + e->phys + skip, buf, n);
    if (e->src == 0) return nca_read_ctr(r->base, r->bs.start + e->phys + skip, buf, n, e->upper);
    if (e->raw) return nca_read_raw(r->patch, r->ps.start + e->phys + skip, buf, n);
    return nca_read_ctr(r->patch, r->ps.start + e->phys + skip, buf, n, e->upper);
}

static bool blocks_ok(const uint8_t *table, uint64_t table_size, uint64_t first, const uint8_t *data, size_t size,
                      size_t block) {
    uint8_t digest[32];
    for (size_t at = 0, i = (size_t)first; at < size; at += block, i++) {
        if ((i + 1) * 32 > table_size) return false;
        size_t n = size - at < block ? size - at : block;
        fsha256(data + at, n, digest);
        if (!memcmp(digest, table + 32 * i, 32)) continue;
        if (n == block) return false;
        FastSha256 ctx;
        fsha256_init(&ctx);
        fsha256_update(&ctx, data + at, n);
        static const uint8_t zero[4096];
        for (size_t left = block - n; left;) {
            size_t k = left < sizeof(zero) ? left : sizeof(zero);
            fsha256_update(&ctx, zero, k);
            left -= k;
        }
        fsha256_final(&ctx, digest);
        if (memcmp(digest, table + 32 * i, 32)) return false;
    }
    return true;
}

typedef struct {
    ProgressFn cb;
    uint64_t done, total;
    uint64_t last_ms;
} Progress;

static bool tick(Progress *p, uint64_t add, const char *phase, uint64_t of_done, uint64_t of_total) {
    p->done += add;
    uint64_t now = plat_ms();
    if (!p->cb || (now - p->last_ms < 250 && p->done < p->total)) return true;
    p->last_ms = now;
    char text[160];
    snprintf(text, sizeof(text), "%s: %.2f of %.2f GB", phase, (double)of_done / 1e9, (double)of_total / 1e9);
    return p->cb(p->total ? (float)((double)p->done / (double)p->total) : -1.0f, text);
}

static void mark(uint8_t *bits, uint64_t i) { bits[i >> 3] |= (uint8_t)(1u << (i & 7)); }
static bool marked(const uint8_t *bits, uint64_t i) { return bits[i >> 3] >> (i & 7) & 1; }

// The whole blocks of the data level inside [p, p + k) (the data at b) checked against the hash table; a block the
// piece covers only in part is marked in `later`, to be read back from the card once everything is written.
static bool piece_ok(const uint8_t *table, uint64_t table_size, uint64_t data_size, size_t block, uint64_t p,
                     const uint8_t *b, size_t k, uint8_t *later) {
    uint64_t q = p + k, nblocks = (data_size + block - 1) / block;
    if (p % block) mark(later, p / block);
    if (q % block && q != data_size) mark(later, q / block);
    uint64_t b0 = (p + block - 1) / block, b1 = q == data_size ? nblocks : q / block;
    if (b1 <= b0) return true;
    uint64_t s = b0 * block, e = b1 * block < data_size ? b1 * block : data_size;
    return blocks_ok(table, table_size, b0, b + (s - p), (size_t)(e - s), block);
}

// The marked blocks of the staged data level read back from the card (runs of them at once) and checked against the
// hash table. header: the data starts with a RomFS header (it is not packed).
static bool card_blocks(VfsFile *f, const uint8_t *table, uint64_t table_size, uint64_t data_size, size_t block,
                        const uint8_t *marks, uint8_t *buf, bool header, Progress *pr, RomfsResult *out, bool patched,
                        char *err, size_t errn) {
    uint64_t nblocks = (data_size + block - 1) / block, per = CHUNK / block, count = 0, checked = 0;
    for (uint64_t i = 0; i < nblocks; i++) count += marked(marks, i);
    uint64_t bytes = count * block;
    pr->total += bytes;
    for (uint64_t i = 0; i < nblocks;) {
        if (!marked(marks, i)) {
            i++;
            continue;
        }
        uint64_t j = i + 1;
        while (j < nblocks && j - i < per && marked(marks, j)) j++;
        uint64_t at = i * block, end = j * block < data_size ? j * block : data_size;
        size_t k = (size_t)(end - at), got = 0;
        if (vfs_read(f, (int64_t)at, buf, k, &got) != 0 || got != k) {
            snprintf(err, errn, "Reading the game data back from the SD card failed (%s).", vfs_last_error());
            return false;
        }
        if (at == 0 && header && (k < 8 || rd64(buf) != 0x50))
            return fail(err, errn, "The game data does not start with a RomFS header.");
        if (!blocks_ok(table, table_size, i, buf, k, block)) {
            snprintf(err, errn, "The game data read back from the SD card fails its checksum near %.2f GB: %s",
                     (double)at / 1e9, patched ? "the update does not fit this base game, or a dump or the SD card is damaged."
                                               : "the dump or the SD card is damaged.");
            return false;
        }
        out->card_checked += k;
        checked += k;
        i = j;
        if (!tick(pr, k, "Checking the SD card", checked, bytes)) return fail(err, errn, "Stopped.");
    }
    return true;
}

// ---- the compression layer

// One LZ4 block (the raw block format, no frame): exactly dst_n bytes out, every read and write in bounds.
bool stage_lz4_block(const uint8_t *src, size_t src_n, uint8_t *dst, size_t dst_n) {
    size_t ip = 0, op = 0;
    while (ip < src_n) {
        uint8_t token = src[ip++];
        size_t lit = token >> 4;
        if (lit == 15) {
            uint8_t b;
            do {
                if (ip >= src_n) return false;
                b = src[ip++];
                lit += b;
            } while (b == 255);
        }
        if (lit > src_n - ip || lit > dst_n - op) return false;
        memcpy(dst + op, src + ip, lit);
        ip += lit;
        op += lit;
        if (ip == src_n) break;   // the last sequence is literals only
        if (src_n - ip < 2) return false;
        size_t dist = (size_t)src[ip] | (size_t)src[ip + 1] << 8;
        ip += 2;
        if (!dist || dist > op) return false;
        size_t len = token & 15;
        if (len == 15) {
            uint8_t b;
            do {
                if (ip >= src_n) return false;
                b = src[ip++];
                len += b;
            } while (b == 255);
        }
        len += 4;
        if (len > dst_n - op) return false;
        for (size_t i = 0; i < len; i++, op++) dst[op] = dst[op - dist];   // the copy may overlap itself
    }
    return op == dst_n;
}

enum { PACK_NONE = 0, PACK_ZEROS = 1, PACK_LZ4 = 3 };
#define PACK_ROW 0x18

static bool packed_meta_read(Romfs *r, uint64_t off, void *buf, size_t n) {
    size_t got = 0;
    return vfs_read(r->pk_file, (int64_t)off, buf, n, &got) == 0 && got == n;
}

// The packed blocks' table, checked the way Atmosphère's CompressedStorage checks each row before it reads it.
static bool packed_rows(Romfs *r, uint8_t **rows, uint32_t *count, uint64_t *end) {
    if (!bucket_tree_from(r, packed_meta_read, r->pk_off, r->pk_size, r->pk_hdr, PACK_ROW, rows, count, end))
        return fail(r->err, r->errn, "The game data's compression table is damaged.");
    const uint8_t *t = *rows;
    bool ok = *end > 0 && rd64(t) == 0;
    for (uint32_t i = 0; ok && i < *count; i++) {
        const uint8_t *e = t + PACK_ROW * (size_t)i;
        uint64_t v = rd64(e), p = rd64(e + 8), next = i + 1 < *count ? rd64(e + PACK_ROW) : *end;
        uint32_t psize = rd32(e + 0x14);
        uint8_t type = e[0x10];
        if (!(v < next) || p > r->pk_off) ok = false;
        else if (type == PACK_NONE) ok = next - v <= r->pk_off - p;
        else if (type == PACK_LZ4)
            ok = p % 16 == 0 && psize && psize <= r->pk_off - p && psize <= CHUNK && next - v <= CHUNK;
        else if (type != PACK_ZEROS) {
            free(*rows);
            *rows = NULL;
            char text[160];
            snprintf(text, sizeof(text), "The game data uses a kind of compression SeedSwap does not know (type %u).", type);
            return fail(r->err, r->errn, text);
        }
    }
    if (!ok) {
        free(*rows);
        *rows = NULL;
        return fail(r->err, r->errn, "The game data's compression table is damaged.");
    }
    return true;
}

// The whole blocks of a window read from the staged data level, each checked once against the hash table (what
// unpack reads from the card is what was checked in memory before it was written).
static bool window_ok(Romfs *r, uint64_t win, const uint8_t *data, uint64_t n) {
    uint64_t end = win + n, nblocks = (r->data_size + r->block - 1) / r->block;
    uint64_t i = (win + r->block - 1) / r->block, b1 = end >= r->data_size ? nblocks : end / r->block;
    while (i < b1) {
        if (marked(r->seen, i)) {
            i++;
            continue;
        }
        uint64_t j = i + 1;
        while (j < b1 && !marked(r->seen, j)) j++;
        uint64_t s = i * r->block, e = j * r->block < r->data_size ? j * r->block : r->data_size;
        if (!blocks_ok(r->table, r->table_size, i, data + (s - win), (size_t)(e - s), r->block)) return false;
        for (uint64_t x = i; x < j; x++) mark(r->seen, x);
        i = j;
    }
    return true;
}

// What unpack holds goes out at *written; the first piece must start with a RomFS header (1 if it does not, -1 when
// a write failed).
static int unpack_put(Wb *w, const uint8_t *ob, size_t held, uint64_t *written) {
    if (*written == 0 && (held < 8 || rd64(ob) != 0x50)) return 1;
    if (held && !wb_put(w, *written, held)) return -1;
    *written += held;
    return 0;
}

// The packed data level (staged at r->pk_file, checked against the hash tree) unpacked into `path`: written behind,
// its SHA-256 taken in memory, then samples of it read back from the card.
static bool unpack(Romfs *r, const char *path, Progress *pr, RomfsResult *out) {
    uint8_t *rows = NULL, *in = NULL;
    uint32_t count = 0;
    uint64_t end = 0;
    VfsFile *f = NULL;
    Wb *w = NULL;
    bool ok = false, created = false;
    if (!packed_rows(r, &rows, &count, &end)) return false;
    in = malloc(CHUNK);
    if (!in) {
        fail(r->err, r->errn, "Not enough memory.");
        goto done;
    }
    int64_t free_now = vfs_free_space(VFS_SD);
    if (free_now >= 0 && (uint64_t)free_now < end + 64ull * 1024 * 1024) {
        snprintf(r->err, r->errn, "Not enough room on the SD card to unpack the game data: it needs %.2f GB, %.2f GB are "
                 "free.", (double)end / 1e9, (double)free_now / 1e9);
        goto done;
    }
    pr->total = pr->done + end;
    vfs_delete(VFS_SD, path);
    if (vfs_create(VFS_SD, path, (int64_t)end) != 0) {
        snprintf(r->err, r->errn, "SeedSwap could not create a %.2f GB file on the SD card (%s).", (double)end / 1e9,
                 vfs_last_error());
        goto done;
    }
    created = true;
    f = vfs_open(VFS_SD, path, true);
    if (!f) {
        snprintf(r->err, r->errn, "SeedSwap could not open %s for writing (%s).", path, vfs_last_error());
        goto done;
    }
    if (!(w = wb_start(wb_vfs_write, f, vfs_last_error, CHUNK))) {
        fail(r->err, r->errn, "Not enough memory.");
        goto done;
    }
    wb_sample(w, WB_SPOT_EVERY, WB_SPOT_LEN);
    uint64_t t0 = plat_ms();
    FastSha256 whole;
    fsha256_init(&whole);
    uint64_t win = 0, win_n = 0, written = 0;
    size_t held = 0;   // bytes in ob, to be written at `written`
    uint8_t *ob = wb_buf(w);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = rows + PACK_ROW * (size_t)i;
        uint64_t v = rd64(e), p = rd64(e + 8), next = i + 1 < count ? rd64(e + PACK_ROW) : end;
        uint8_t type = e[0x10];
        for (uint64_t at = 0; at < next - v;) {
            // this row, a piece at a time (an LZ4 block is one piece: it is at most CHUNK unpacked)
            size_t k = next - v - at < CHUNK ? (size_t)(next - v - at) : CHUNK;
            if (CHUNK - held < k) {
                int put = unpack_put(w, ob, held, &written);
                if (put > 0) goto no_header;
                if (put < 0) goto write_failed;
                held = 0;
                ob = wb_buf(w);
            }
            uint8_t *dst = ob + held;
            if (type == PACK_ZEROS) memset(dst, 0, k);
            else {
                uint64_t from = type == PACK_LZ4 ? p : p + at, n = type == PACK_LZ4 ? rd32(e + 0x14) : k;
                if (from < win || from + n > win + win_n) {
                    win = from / r->block * r->block;   // windows on block boundaries: every block in one is whole
                    if (from + n > win + CHUNK) win = from;
                    win_n = r->pk_off - win < CHUNK ? r->pk_off - win : CHUNK;
                    if (!packed_meta_read(r, win, in, (size_t)win_n)) {
                        snprintf(r->err, r->errn, "Reading the staged game data back from the SD card failed (%s).",
                                 vfs_last_error());
                        goto done;
                    }
                    if (!window_ok(r, win, in, win_n)) {
                        snprintf(r->err, r->errn, "The game data read back from the SD card fails its checksum near "
                                 "%.2f GB: the SD card is damaged.", (double)win / 1e9);
                        goto done;
                    }
                }
                const uint8_t *src = in + (from - win);
                if (type == PACK_NONE) memcpy(dst, src, k);
                else if (!stage_lz4_block(src, (size_t)n, dst, k)) {
                    snprintf(r->err, r->errn, "A compressed block of the game data does not unpack (near %.2f GB): the "
                             "dump is damaged.", (double)v / 1e9);
                    goto done;
                }
            }
            fsha256_update(&whole, dst, k);
            held += k;
            at += k;
            if (!tick(pr, k, "Unpacking the game data", written + held, end)) {
                fail(r->err, r->errn, "Stopped.");
                goto done;
            }
        }
    }
    int put = unpack_put(w, ob, held, &written);
    if (put > 0) goto no_header;
    if (put < 0 || !wb_finish(w) || vfs_flush(f) != 0) goto write_failed;
    vfs_close(f);
    f = NULL;
    fsha256_final(&whole, out->sha256);
    out->sha_known = true;
    out->ms += plat_ms() - t0;
    out->wait_ms += wb_wait_ms(w);

    // the card: the size, then the samples taken while writing
    f = vfs_open(VFS_SD, path, false);
    if (!f || vfs_size(f) != (int64_t)end) {
        fail(r->err, r->errn, "The game data file on the SD card does not have the size it was written with.");
        goto done;
    }
    uint64_t bad = 0;
    int c = wb_check(w, wb_vfs_read, f, &bad);
    if (c < 0) {
        snprintf(r->err, r->errn, "Reading the game data back from the SD card failed (%s).", vfs_last_error());
        goto done;
    }
    if (c > 0) {
        snprintf(r->err, r->errn, "The game data read back from the SD card is not what was written (near %.2f GB): the "
                 "SD card is damaged.", (double)bad / 1e9);
        goto done;
    }
    out->card_checked += (uint64_t)wb_samples(w) * WB_SPOT_LEN;
    out->size = end;
    ok = true;
    goto done;
no_header:
    fail(r->err, r->errn, "The unpacked game data does not start with a RomFS header.");
    goto done;
write_failed:
    snprintf(r->err, r->errn, "Writing to the SD card failed (%s).", wb_failed(w) ? wb_error(w) : vfs_last_error());
done:
    wb_free(w);
    if (f) vfs_close(f);
    if (!ok && created) vfs_delete(VFS_SD, path);
    free(rows);
    free(in);
    return ok;
}

bool stage_romfs_packed(Nca *base, Nca *patch) {
    NcaSection s;
    if (!data_section(base, patch, &s)) return false;
    return rd64(s.fs + 0x178) && rd64(s.fs + 0x180);
}

bool stage_romfs_size(Nca *base, Nca *patch, uint64_t *size, char *err, size_t errn) {
    NcaSection s;
    if (!data_section(base, patch, &s) || memcmp(s.fs + 8, "IVFC", 4)) {
        snprintf(err, errn, "The game data section cannot be found.");
        return false;
    }
    uint32_t layers = rd32(s.fs + 0x14);
    if (layers < 2 || layers > 7) {
        snprintf(err, errn, "The game data's hash tree has an unexpected shape.");
        return false;
    }
    *size = rd64(s.fs + 0x20 + 0x18 * (layers - 2));
    return true;
}

bool stage_romfs(Nca *base, Nca *patch, const char *path, ProgressFn cb, RomfsResult *out, char *err, size_t errn) {
    memset(out, 0, sizeof(*out));
    Romfs r = {.base = base, .patch = patch, .err = err, .errn = errn};
    uint8_t *hashes = NULL, *buf = NULL, *marks = NULL;
    VfsFile *f = NULL;
    Wb *w = NULL;
    bool ok = false, created = false;
    char packed[300] = "";
    const char *staged = path;   // where the data level goes: romfs.bin, or beside it while it is packed
    if (!plan(&r)) goto done;
    if (r.packed) {
        snprintf(packed, sizeof(packed), "%s.packed", path);
        staged = packed;
    }
    int d = r.levels - 1;
    if (d < 1) {
        fail(err, errn, "The game data's hash tree has only one level.");
        goto done;
    }
    uint64_t data_off = r.off[d], data_size = r.size[d], hash_end = data_off;
    size_t block = (size_t)1 << r.log2[d];
    if (block > CHUNK) {
        fail(err, errn, "The game data uses blocks larger than SeedSwap reads at once.");
        goto done;
    }
    uint64_t nblocks = (data_size + block - 1) / block;
    out->size = data_size;
    out->levels = r.levels;
    out->patched = patch != NULL;
    hashes = malloc(hash_end ? (size_t)hash_end : 1);
    buf = malloc(CHUNK);
    marks = calloc((size_t)(nblocks / 8 + 1), 1);
    if (!hashes || !buf || !marks) {
        fail(err, errn, "Not enough memory.");
        goto done;
    }
    // compressed dumps (.nsz, .xcz) in the order the data lies in them (each unpacks front to back); the others in
    // the game data's own order: romfs.bin is then written front to back and its SHA-256 taken on the way
    bool compressed = base->ncz || (patch && patch->ncz);
    qsort(r.ext, r.next, sizeof(Extent), compressed ? cmp_extent : cmp_virt);
    Progress pr = {.cb = cb, .total = hash_end + data_size + (r.packed ? data_size : 0)};

    // 1. the hash levels, checked against the master hash before anything is written
    for (size_t i = 0; i < r.next; i++) {
        const Extent *e = &r.ext[i];
        if (e->virt >= hash_end) continue;
        uint64_t len = e->virt + e->len > hash_end ? hash_end - e->virt : e->len;
        for (uint64_t at = 0; at < len;) {
            size_t k = len - at < CHUNK ? (size_t)(len - at) : CHUNK;
            if (!extent_read(&r, e, at, hashes + e->virt + at, k)) {
                fail(err, errn, "The game data could not be read; the dump is cut short or damaged.");
                goto done;
            }
            at += k;
            if (!tick(&pr, k, "Reading the hash tree", pr.done, hash_end)) {
                fail(err, errn, "Stopped.");
                goto done;
            }
        }
    }
    const uint8_t *master = r.fs + 0xc8;
    uint32_t master_size = rd32(r.fs + 0x10);
    uint8_t digest[32];
    fsha256(hashes + r.off[0], (size_t)r.size[0], digest);
    bool chain = !memcmp(digest, master, 32) ||
                 blocks_ok(master, master_size, 0, hashes + r.off[0], (size_t)r.size[0], (size_t)1 << r.log2[0]);
    for (int l = 1; chain && l < d; l++)
        chain = blocks_ok(hashes + r.off[l - 1], r.size[l - 1], 0, hashes + r.off[l], (size_t)r.size[l], (size_t)1 << r.log2[l]);
    if (!chain) {
        fail(err, errn, patch ? "The update does not fit this base game: after combining the two, the game data's hash "
                                "tree is wrong. The update was made for another base dump (another region or revision), "
                                "or one of the two files is damaged, or a ticket does not fit."
                              : "The game data fails its own checksums: the dump is damaged, or its ticket and the keys "
                                "file do not fit. Dump or download it again.");
        goto done;
    }
    const uint8_t *table = hashes + r.off[d - 1];
    uint64_t table_size = r.size[d - 1];

    // 2. the data, each piece checked in memory against the hash table and written where it belongs by the writer
    // thread while the next piece is read
    vfs_delete(VFS_SD, staged);
    if (vfs_create(VFS_SD, staged, (int64_t)data_size) != 0) {
        snprintf(err, errn, "SeedSwap could not create a %.2f GB file on the SD card (%s).", (double)data_size / 1e9,
                 vfs_last_error());
        goto done;
    }
    created = true;
    f = vfs_open(VFS_SD, staged, true);
    if (!f) {
        snprintf(err, errn, "SeedSwap could not open %s for writing (%s).", staged, vfs_last_error());
        goto done;
    }
    if (!(w = wb_start(wb_vfs_write, f, vfs_last_error, CHUNK))) {
        fail(err, errn, "Not enough memory.");
        goto done;
    }
    out->threaded = wb_threaded(w);
    uint64_t t0 = plat_ms(), copied = 0, sha_next = 0;
    FastSha256 whole;
    fsha256_init(&whole);
    for (size_t i = 0; i < r.next; i++) {
        const Extent *e = &r.ext[i];
        uint64_t from = e->virt < data_off ? data_off : e->virt;
        uint64_t to = e->virt + e->len < data_off + data_size ? e->virt + e->len : data_off + data_size;
        if (from >= to) continue;
        for (uint64_t at = from; at < to;) {
            uint64_t p = at - data_off;
            size_t k = CHUNK - (size_t)(p % block);   // pieces end on block boundaries where they can
            if (to - at < k) k = (size_t)(to - at);
            uint8_t *b = wb_buf(w);
            if (!extent_read(&r, e, at - e->virt, b, k)) {
                fail(err, errn, "The game data could not be read; the dump is cut short or damaged.");
                goto done;
            }
            if (!piece_ok(table, table_size, data_size, block, p, b, k, marks)) {
                snprintf(err, errn, "The game data fails its checksum near %.2f GB: %s", (double)p / 1e9,
                         patch ? "the update does not fit this base game, or one of the two files is damaged."
                               : "the dump is damaged. Dump or download it again.");
                goto done;
            }
            if (p == sha_next) {   // the whole file's SHA-256, while the pieces come in order
                fsha256_update(&whole, b, k);
                sha_next += k;
            } else sha_next = UINT64_MAX;
            if (!wb_put(w, p, k)) {
                snprintf(err, errn, "Writing to the SD card failed (%s).", wb_error(w));
                goto done;
            }
            if (e->src == 0) out->from_base += k;
            else out->from_patch += k;
            at += k;
            copied += k;
            if (!tick(&pr, k, "Copying the game data", copied, data_size)) {
                fail(err, errn, "Stopped.");
                goto done;
            }
        }
    }
    if (!wb_finish(w) || vfs_flush(f) != 0) {
        snprintf(err, errn, "Writing to the SD card failed (%s).", wb_failed(w) ? wb_error(w) : vfs_last_error());
        goto done;
    }
    vfs_close(f);
    f = NULL;
    out->ms = plat_ms() - t0;
    out->wait_ms = wb_wait_ms(w);
    if (!r.packed && sha_next == data_size) {
        fsha256_final(&whole, out->sha256);
        out->sha_known = true;
    }

    // 3. the card: the blocks no single piece covered, the first, one in every 64 MiB and the last (with a packed
    // data level also its table), read back and checked against the hash table
    f = vfs_open(VFS_SD, staged, false);
    if (!f || vfs_size(f) != (int64_t)data_size) {
        fail(err, errn, "The game data file on the SD card does not have the size it was written with.");
        goto done;
    }
    for (uint64_t m = 0; m < data_size; m += WB_SPOT_EVERY) mark(marks, m / block);
    if (nblocks) mark(marks, nblocks - 1);
    if (copied != data_size) {
        // the pieces did not cover the data (no dump seen so far does that): blocks nothing was written to are
        // checked too, so all of it is read back, as before the in-memory check
        app_log("romfs: the pieces cover %llu of %llu bytes; all of it is read back", (unsigned long long)copied,
                (unsigned long long)data_size);
        memset(marks, 0xff, (size_t)(nblocks / 8 + 1));
    }
    if (r.packed)
        for (uint64_t at = r.pk_off / block * block; at < r.pk_off + r.pk_size && at < data_size; at += block)
            mark(marks, at / block);
    if (!card_blocks(f, table, table_size, data_size, block, marks, buf, !r.packed, &pr, out, patch != NULL, err, errn))
        goto done;

    // 4. a packed data level, now checked: unpacked into romfs.bin (the blocks it reads from the card are checked
    // as they come)
    if (r.packed) {
        r.pk_file = f;
        f = NULL;
        r.table = table;
        r.table_size = table_size;
        r.data_size = data_size;
        r.block = block;
        r.seen = marks;
        bool unpacked = unpack(&r, path, &pr, out);
        vfs_close(r.pk_file);
        vfs_delete(VFS_SD, packed);
        if (!unpacked) goto done;
        out->packed = true;
        out->packed_size = data_size;
    }
    out->restarts = (base->ncz ? ncz_restarts(base->ncz) : 0) + (patch && patch->ncz ? ncz_restarts(patch->ncz) : 0);
    ok = true;
done:
    wb_free(w);   // before the file: the writer may still hold it
    if (f) vfs_close(f);
    if (!ok && created) vfs_delete(VFS_SD, staged);
    free(hashes);
    free(buf);
    free(marks);
    free(r.ext);
    free(r.sp_rows);
    return ok;
}
