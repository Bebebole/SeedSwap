// SPDX-License-Identifier: GPL-2.0-only
#include "dlc_game.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "aoc.h"
#include "compat/nsofile.h"
#include "compat_game.h"
#include "dlcpkg.h"
#include "dumpcheck.h"
#include "nup.h"

_Static_assert(DLC_IDS_TEXT > 17 * AOC_MAX_ADD_ONS, "game.ini dlc holds AOC_MAX_ADD_ONS IDs");

#define CHUNK (1024 * 1024)
#define HEADER_MAX 0x8000

static const struct { uint64_t id; const char *name; } KNOWN[] = {
    {0x0100152000023001ull, "Booster Course Pass"},  // Mario Kart 8 Deluxe
    // Switch 2 Edition upgrade packs (System/AoCUpgradeVersion.txt and NVN2 shaders in their files)
    {0x01007EF00011F003ull, "Switch 2 Edition upgrade"},  // The Legend of Zelda: Breath of the Wild
};

const char *dlc_known_name(uint64_t title_id) {
    for (size_t i = 0; i < sizeof(KNOWN) / sizeof(*KNOWN); i++)
        if (KNOWN[i].id == title_id) return KNOWN[i].name;
    return "";
}

static int vfs_cb(void *user, uint64_t off, void *buf, size_t n) {
    size_t got = 0;
    return vfs_read((VfsFile *)user, (int64_t)off, buf, n, &got) != 0 || got != n;
}

static bool read_at(VfsFile *f, int64_t off, void *buf, size_t n) { return vfs_cb(f, (uint64_t)off, buf, n) == 0; }

static void hexs(const uint8_t *d, size_t n, char *out) {
    for (size_t i = 0; i < n; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
}

static bool unhex(const char *s, uint8_t *out, size_t n) {
    if (strlen(s) < 2 * n) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

// game.ini: set a key (value NULL removes it). *text is replaced.
static void ini_set(char **text, const char *key, const char *value) {
    const char *t = *text ? *text : "";
    size_t kl = strlen(key), cap = strlen(t) + (value ? strlen(value) : 0) + kl + 4;
    char *out = malloc(cap), *o = out;
    if (!out) return;
    bool done = false;
    for (const char *line = t; *line;) {
        const char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        bool match = len > kl && !strncmp(line, key, kl) && line[kl] == '=';
        if (!match) {
            memcpy(o, line, len);
            o += len;
            *o++ = '\n';
        } else if (value && !done) {
            o += sprintf(o, "%s=%s\n", key, value);
            done = true;
        }
        line += len + (nl ? 1 : 0);
    }
    if (value && !done) o += sprintf(o, "%s=%s\n", key, value);
    *o = 0;
    free(*text);
    *text = out;
}

static bool exists(const char *path, int64_t *size) {
    bool dir = false;
    int64_t s = 0;
    bool ok = vfs_stat(VFS_SD, path, &dir, &s) == 0 && !dir;
    if (size) *size = s;
    return ok;
}

// ---- one code image: the same image with sdk's four bodies replaced, written to `part`
typedef struct {
    uint8_t header[HEADER_MAX];
    size_t header_size;
    Pfs0Entry entries[64];
    int count;
    int64_t size;
} Image;

static bool load_entry(VfsFile *f, const Image *x, const char *name, uint8_t **data, size_t *size, int *index) {
    for (int i = 0; i < x->count; i++)
        if (!strcmp(x->entries[i].name, name)) {
            *size = (size_t)x->entries[i].size;
            *data = malloc(*size ? *size : 1);
            *index = i;
            return *data && read_at(f, (int64_t)x->entries[i].offset, *data, *size);
        }
    return false;
}

// Whether a module of the game image (sdk and rtld aside) mounts add-on content: 1 yes, 0 never, -1 not
// known. A game that never does only counts and lists its add-ons (Super Smash Bros. Ultimate: unlocks),
// so the files in a pack do not matter to it.
static bool has_text(const uint8_t *buf, size_t n, const char *text) {
    size_t k = strlen(text);
    for (size_t i = 0; i + k <= n; i++)
        if (buf[i] == (uint8_t)text[0] && !memcmp(buf + i, text, k)) return true;
    return false;
}

static int romfs_nros_mount(VfsFile *rf, const uint8_t header[0x50]) {
    uint64_t h[10];
    memcpy(h, header, sizeof(h));
    if (!rf || h[0] != 0x50 || !h[8] || h[8] > (64u << 20)) return -1;
    uint8_t *fm = malloc((size_t)h[8]), *strtab = NULL;
    int verdict = -1, nros = 0;
    if (!fm || !read_at(rf, (int64_t)h[7], fm, (size_t)h[8])) goto out;
    verdict = 0;
    for (size_t pos = 0; pos + 0x20 <= h[8] && verdict == 0;) {
        uint64_t off, size;
        uint32_t nl;
        memcpy(&off, fm + pos + 8, 8);
        memcpy(&size, fm + pos + 16, 8);
        memcpy(&nl, fm + pos + 28, 4);
        if (pos + 0x20 + nl > h[8]) break;
        const char *name = (const char *)fm + pos + 0x20;
        pos += 0x20 + ((nl + 3) & ~3u);
        if (nl < 4 || strncasecmp(name + nl - 4, ".nro", 4) || size < 0x80) continue;
        nros++;
        uint64_t base = h[9] + off;
        uint8_t hdr[0x80], mod0[8], dyn[0x400];
        int32_t rel;
        uint32_t m0;
        if (!read_at(rf, (int64_t)base, hdr, sizeof(hdr)) || memcmp(hdr + 0x10, "NRO0", 4)) continue;
        memcpy(&m0, hdr + 4, 4);
        if (m0 + 8 > size || !read_at(rf, (int64_t)(base + m0), mod0, 8)) continue;
        memcpy(&rel, mod0 + 4, 4);
        int64_t d = (int64_t)m0 + rel;
        if (d < 0 || (uint64_t)d + sizeof(dyn) > size || !read_at(rf, (int64_t)base + d, dyn, sizeof(dyn))) continue;
        uint64_t str_at = 0, str_size = 0;
        for (size_t i = 0; i + 16 <= sizeof(dyn); i += 16) {
            uint64_t tag, val;
            memcpy(&tag, dyn + i, 8);
            memcpy(&val, dyn + i + 8, 8);
            if (!tag) break;
            if (tag == 5 && !str_at) str_at = val;
            if (tag == 10 && !str_size) str_size = val;
        }
        if (!str_at || !str_size || str_size > (4u << 20) || str_at + str_size > size) continue;
        uint8_t *t = realloc(strtab, (size_t)str_size);
        if (!t) { verdict = -1; break; }
        strtab = t;
        if (!read_at(rf, (int64_t)(base + str_at), strtab, (size_t)str_size)) { verdict = -1; break; }
        if (has_text(strtab, (size_t)str_size, "MountAddOnContent")) verdict = 1;
    }
    if (verdict == 0 && !nros) verdict = -2;
out:
    free(strtab);
    free(fm);
    return verdict;
}

static int image_mounts_add_ons(const char *exefs, VfsFile *rf, const uint8_t romfs_header[0x50]) {
    Image *x = calloc(1, sizeof(Image));
    VfsFile *f = vfs_open(VFS_SD, exefs, false);
    int verdict = -1, modules = 0;
    bool loads = false;
    if (!x || !f) goto out;
    x->size = vfs_size(f);
    size_t want = x->size < HEADER_MAX ? (size_t)x->size : HEADER_MAX;
    if (x->size < 0x10 || !read_at(f, 0, x->header, want) ||
        (x->count = pfs0_parse(x->header, want, (uint64_t)x->size, x->entries, 64, &x->header_size)) < 0)
        goto out;
    verdict = 0;
    for (int i = 0; i < x->count && verdict == 0; i++) {
        const char *n = x->entries[i].name;
        if (!strcmp(n, "sdk") || !strcmp(n, "rtld")) continue;
        uint8_t *data = NULL;
        size_t size = 0;
        int index;
        NsoImage nso = {0};
        char why[100];
        if (!load_entry(f, x, n, &data, &size, &index)) verdict = -1;
        else if (size >= 4 && !memcmp(data, "NSO0", 4)) {  // main.npdm and the like are not code
            if (nso_load(data, size, &nso, why, sizeof(why))) verdict = -1;
            else {
                modules++;
                if (aoc_module_mounts(&nso)) verdict = 1;
                if (aoc_module_loads(&nso)) loads = true;
            }
        }
        nso_free(&nso);
        free(data);
    }
    if (verdict == 0 && !modules) verdict = -1;
    if (verdict == 0 && loads) {
        int r = romfs_nros_mount(rf, romfs_header);
        if (r != -2) verdict = r;
    }
out:
    if (f) vfs_close(f);
    free(x);
    return verdict;
}

static bool patch_image(const char *src, const char *part, const int *indices, int count, uint8_t digest[32],
                        DlcResult *res, ProgressFn cb, float from, float to, char *err, size_t errn) {
    bool ok = false;
    Image *x = calloc(1, sizeof(Image));
    VfsFile *f = vfs_open(VFS_SD, src, false), *o = NULL;
    uint8_t *main_file = NULL, *sdk_file = NULL, *new_sdk = NULL, *buf = NULL;
    size_t main_size = 0, sdk_size = 0, new_size = 0;
    int mi = -1, si = -1;
    NsoImage main_nso = {0}, sdk_nso = {0};
    char why[200];
    if (!x || !f) { snprintf(err, errn, "%s could not be opened.", src); goto out; }
    x->size = vfs_size(f);
    size_t want = x->size < HEADER_MAX ? (size_t)x->size : HEADER_MAX;
    if (x->size < 0x10 || !read_at(f, 0, x->header, want) ||
        (x->count = pfs0_parse(x->header, want, (uint64_t)x->size, x->entries, 64, &x->header_size)) < 0 ||
        !load_entry(f, x, "main", &main_file, &main_size, &mi) || !load_entry(f, x, "sdk", &sdk_file, &sdk_size, &si)) {
        snprintf(err, errn, "%s is not a game image SeedSwap can read (no main or sdk).", src);
        goto out;
    }
    if (cb) cb(from + 0.1f * (to - from), "Reading the game's code…");
    if (nso_load(main_file, main_size, &main_nso, why, sizeof(why)) || nso_load(sdk_file, sdk_size, &sdk_nso, why, sizeof(why))) {
        snprintf(err, errn, "The game's code could not be loaded: %s", why);
        goto out;
    }
    AocSites s;
    if (!aoc_locate(&sdk_nso, &main_nso, &s, err, errn)) goto out;
    int changed = aoc_apply(&sdk_nso, &s, indices, count, err, errn);
    if (changed < 0) goto out;
    if (cb) cb(from + 0.3f * (to - from), "Checking the new code in the interpreter…");
    if (!aoc_check(&sdk_nso, &s, indices, count, why, sizeof(why))) {
        snprintf(err, errn, "The new sdk code does not behave as intended: %s Nothing was changed.", why);
        goto out;
    }
    res->changed = changed;
    if (nso_build(&sdk_nso, 1, &new_sdk, &new_size)) { snprintf(err, errn, "The new sdk could not be built."); goto out; }
    {   // check: the rebuilt sdk loads, and its code is what was intended
        NsoImage back = {0};
        bool same = !nso_load(new_sdk, new_size, &back, why, sizeof(why)) && back.size[0] == sdk_nso.size[0] &&
                    !memcmp(back.image, sdk_nso.image, back.image_size < sdk_nso.image_size ? back.image_size : sdk_nso.image_size);
        nso_free(&back);
        if (!same) { snprintf(err, errn, "The rebuilt sdk does not read back as intended."); goto out; }
    }
    Pfs0Entry entries[64];
    uint64_t total = x->header_size;
    for (int i = 0; i < x->count; i++) {
        entries[i] = x->entries[i];
        if (i == si) entries[i].size = new_size;
        total += entries[i].size;
    }
    if (total > (uint64_t)x->size) { snprintf(err, errn, "The changed game no longer fits in its %lld-byte image.", (long long)x->size); goto out; }
    buf = malloc(CHUNK);
    vfs_delete(VFS_SD, part);
    o = buf && vfs_create(VFS_SD, part, x->size) == 0 ? vfs_open(VFS_SD, part, true) : NULL;
    if (!o) { snprintf(err, errn, "%s could not be created: %s", part, vfs_last_error()); goto out; }
    Sha256 ctx;
    sha256_init(&ctx);
    size_t hs = pfs0_header(x->header, entries, x->count, buf);
    bool w = vfs_write(o, 0, buf, hs) == 0;
    sha256_update(&ctx, buf, hs);
    int64_t at = (int64_t)hs;
    for (int i = 0; w && i < x->count; i++) {
        for (uint64_t done = 0; w && done < entries[i].size;) {
            size_t n = entries[i].size - done > CHUNK ? CHUNK : (size_t)(entries[i].size - done);
            const uint8_t *data = buf;
            if (i == si) data = new_sdk + done;
            else w = read_at(f, (int64_t)(x->entries[i].offset + done), buf, n);
            w = w && vfs_write(o, at, data, n) == 0;
            sha256_update(&ctx, data, n);
            at += (int64_t)n;
            done += n;
        }
    }
    memset(buf, 0, CHUNK);
    while (w && at < x->size) {
        size_t n = x->size - at > CHUNK ? CHUNK : (size_t)(x->size - at);
        w = vfs_write(o, at, buf, n) == 0;
        sha256_update(&ctx, buf, n);
        at += (int64_t)n;
        if (cb) cb(from + (0.4f + 0.3f * (float)at / (float)x->size) * (to - from), "Writing the new game image…");
    }
    w = w && vfs_flush(o) == 0;
    vfs_close(o);
    o = NULL;
    sha256_final(&ctx, digest);
    if (!w) { snprintf(err, errn, "Writing %s failed: %s", part, vfs_last_error()); goto out; }
    // read back
    {
        VfsFile *r = vfs_open(VFS_SD, part, false);
        uint8_t back[32];
        sha256_init(&ctx);
        bool rb = r && vfs_size(r) == x->size;
        for (int64_t p = 0; rb && p < x->size;) {
            size_t n = x->size - p > CHUNK ? CHUNK : (size_t)(x->size - p);
            rb = read_at(r, p, buf, n);
            sha256_update(&ctx, buf, n);
            p += (int64_t)n;
            if (cb) cb(from + (0.7f + 0.3f * (float)p / (float)x->size) * (to - from), "Reading it back…");
        }
        sha256_final(&ctx, back);
        if (r) vfs_close(r);
        if (!rb || memcmp(back, digest, 32)) { snprintf(err, errn, "%s did not read back from the SD card as written.", part); goto out; }
    }
    ok = true;
out:
    if (!ok) vfs_delete(VFS_SD, part);
    if (o) vfs_close(o);
    if (f) vfs_close(f);
    nso_free(&main_nso);
    nso_free(&sdk_nso);
    free(main_file);
    free(sdk_file);
    free(new_sdk);
    free(buf);
    free(x);
    return ok;
}

// The DLC images already built into the game (to build them in again next to a new one).
typedef struct {
    int index;
    uint8_t *image;
    size_t size;
    uint64_t at;
    char name[16];
    int is_signed;          // from game.ini dlc_signed: 1 / 0; -1 when game.ini does not say (older record)
    char label[40];
} Built;

static bool id_listed(const char *list, uint64_t id) {
    char want[20];
    snprintf(want, sizeof(want), "%016llx", (unsigned long long)id);
    for (const char *p = list; (p = strstr(p, want)); p += 16)
        if ((p == list || p[-1] == ',') && (p[16] == 0 || p[16] == ',')) return true;
    return false;
}

// Whether the new dump may go in (dumpcheck.h): it is compared with the packs built in already whose
// signature is known, and with the other dumps of the same game on the card (read with the keys).
static DlcVerdict judge_new(const DlcPackage *pkg, const char *label, const Built *built, int nbuilt,
                            const char *const *siblings, int nsiblings, const char *nsp_path, const char *keys,
                            char *msg, size_t msgn) {
    DlcPack me = {label, pkg->image, pkg->image ? pkg->image_size : 0, pkg->is_signed ? 1 : 0};
    // signed, or a .nup file dump, whose files are each checked against the dump's own list as they are copied
    if (pkg->is_signed || pkg->from_nup) { msg[0] = 0; return DLC_OK; }
    if (pkg->stream) {
        snprintf(msg, msgn, "%s isn't signed by Nintendo, and it is too big to check here. Use an original dump of it.",
                 label);
        return DLC_REFUSE;
    }
    DlcPack others[AOC_MAX_ADD_ONS + 8];
    DlcPackage read[8];
    int n = 0, nread = 0;
    for (int i = 0; i < nbuilt; i++)
        others[n++] = (DlcPack){built[i].label, built[i].image, built[i].image ? built[i].size : 0, built[i].is_signed};
    for (int i = 0; i < nsiblings && nread < 8; i++) {
        if (!siblings[i] || !strcmp(siblings[i], nsp_path)) continue;
        VfsFile *f = vfs_open(VFS_SD, siblings[i], false);
        if (!f) continue;
        char e[200];
        DlcPackage *p = &read[nread];
        bool ok = dlcpkg_read(vfs_cb, f, (uint64_t)vfs_size(f), keys, p, e, sizeof(e));
        vfs_close(f);
        if (!ok) continue;
        if (p->application_id != pkg->application_id || p->title_id == pkg->title_id) { dlcpkg_free(p); continue; }
        others[n++] = (DlcPack){"another pack", p->image, p->image ? p->image_size : 0, p->is_signed ? 1 : 0};
        nread++;
    }
    DlcVerdict v = dlc_judge(&me, others, n, msg, msgn);
    for (int i = 0; i < nread; i++) dlcpkg_free(&read[i]);
    return v;
}

static int parse_ids(const char *list, uint64_t *ids, int max) {
    int n = 0;
    for (const char *p = list; p && *p && n < max;) {
        while (*p == ',' || *p == ' ') p++;
        if (!*p) break;
        ids[n++] = strtoull(p, NULL, 16);
        p = strchr(p, ',');
    }
    return n;
}

static bool sha_region(VfsFile *f, int64_t off, int64_t size, uint8_t out[32]) {
    uint8_t *buf = malloc(CHUNK);
    Sha256 ctx;
    sha256_init(&ctx);
    bool ok = buf != NULL;
    for (int64_t p = 0; ok && p < size;) {
        size_t n = size - p > CHUNK ? CHUNK : (size_t)(size - p);
        ok = read_at(f, off + p, buf, n);
        sha256_update(&ctx, buf, n);
        p += (int64_t)n;
    }
    sha256_final(&ctx, out);
    free(buf);
    return ok;
}

// One add-on dump to build in (dlc_add_set).
typedef struct {
    DlcPackage pkg;
    Nup *nup;                  // a .nup file dump: pkg describes it, its RomFS image is built as it is copied
    const NupTitle *nup_title;
    int index;
    char name[96], file[16];
    bool take;
    uint8_t sha[32];
} NewPack;

// A .nup that holds one add-on content's files and nothing else (a Switch 2 Edition upgrade pack): no keys needed.
static bool nup_pack_read(VfsFile *f, NewPack *p, char *err, size_t errn) {
    char e2[300];
    Nup *n = nup_open(vfs_cb, f, (uint64_t)vfs_size(f), e2, sizeof(e2));
    if (!n) {
        snprintf(err, errn, "%s", e2);
        return false;
    }
    int count = nup_addon_count(n);
    const NupTitle *t = count ? nup_addon(n, 0) : NULL;
    uint64_t image = 0, low = t ? t->title_id & 0xFFFull : 0;
    if (!count) snprintf(err, errn, "This .nup holds a game, not DLC.");
    else if (nup_base(n)) snprintf(err, errn, "This .nup holds a game and DLC. Use a .nup with the DLC alone.");
    else if (count > 1) snprintf(err, errn, "This .nup holds %d add-ons. Use one .nup per add-on.", count);
    else if (low == 0 || low == 0x800 || t->title_id < 0x1000)
        snprintf(err, errn, "The .nup's ID %016llx is not a DLC ID.", (unsigned long long)t->title_id);
    else if (nup_romfs_size(n, t, &image, err, errn)) {
        memset(&p->pkg, 0, sizeof(p->pkg));
        p->pkg.title_id = t->title_id;
        p->pkg.application_id = (t->title_id & ~0xFFFull) - 0x1000;
        p->pkg.version = t->version;
        p->pkg.image_size = (size_t)image;
        p->pkg.from_nup = true;
        snprintf(p->pkg.data_nca, sizeof(p->pkg.data_nca), "romfs");
        p->nup = n;
        p->nup_title = t;
        return true;
    }
    nup_close(n);
    return false;
}

static bool is_nup_file(VfsFile *f) {
    uint8_t h[4];
    return read_at(f, 0, h, 4) && nup_is_header(h, 4);
}

// Adds a sentence about a dump that is left out to out->skipped.
static void skip_note(DlcResult *out, const char *text) {
    size_t at = strlen(out->skipped);
    if (at + 8 < sizeof(out->skipped)) snprintf(out->skipped + at, sizeof(out->skipped) - at, "%s%s", at ? " " : "", text);
    app_log("DLC: left out: %s", text);
}

static int rf_write(void *user, uint64_t off, const void *buf, size_t n) {
    return vfs_write((VfsFile *)user, (int64_t)off, buf, n);
}

static bool zero_fill(VfsFile *f, int64_t from, int64_t to) {
    static const uint8_t zero[16];
    while (from < to) {
        size_t n = to - from > 16 ? 16 : (size_t)(to - from);
        if (vfs_write(f, from, zero, n) != 0) return false;
        from += (int64_t)n;
    }
    return true;
}

typedef struct {
    ProgressFn cb;
    const char *name;
    float from, to;
} Copying;

static bool copy_progress(void *user, uint64_t done, uint64_t total) {
    Copying *c = user;
    if (!c->cb) return true;
    char text[160];
    snprintf(text, sizeof(text), "Copying %s (%llu of %llu MB)…", c->name, (unsigned long long)(done >> 20),
             (unsigned long long)(total >> 20));
    return c->cb(c->from + (c->to - c->from) * (float)((double)done / (double)(total ? total : 1)), text);
}

// strict (one dump, dlc_add): any problem stops with its sentence. Otherwise (dlc_add_many) a dump that
// cannot go in is left out with a sentence in out->skipped, and the others go in together.
static bool dlc_add_set(const char *const *paths, int npaths, bool strict, const char *keys_path, const char *folder,
                        const char *game_dir, uint64_t program_id, int64_t version_code, const char *const *siblings,
                        int nsiblings, ProgressFn cb, DlcResult *out, char *err, size_t errn) {
    memset(out, 0, sizeof(*out));
    bool ok = false, header_written = false;
    char *keys = NULL, *ini = NULL;
    NewPack *np = calloc(npaths > 0 ? (size_t)npaths : 1, sizeof(NewPack));
    Built built[AOC_MAX_ADD_ONS];
    int nbuilt = 0, nnew = 0;
    RomfsPlan plan = {0};
    VfsFile *rf = NULL;
    const uint64_t base_id = (program_id & ~0xFFFull) + 0x1000;
    char exefs[300], romfs[300], ini_path[300], part[300], nocompat[300], nocompat_part[300], kept[300], hex[200];
    snprintf(exefs, sizeof(exefs), "%s/exefs.nsp", folder);
    snprintf(romfs, sizeof(romfs), "%s/romfs.bin", folder);
    snprintf(ini_path, sizeof(ini_path), "%s/game.ini", game_dir);
    snprintf(part, sizeof(part), "%s/exefs.nsp.part", folder);
    snprintf(nocompat, sizeof(nocompat), "%s/" COMPAT_ORIGINAL, game_dir);
    snprintf(nocompat_part, sizeof(nocompat_part), "%s/" COMPAT_ORIGINAL ".part", game_dir);
    snprintf(kept, sizeof(kept), "%s/" DLC_KEPT_IMAGE, game_dir);
    uint8_t old_header[0x50], base_header[0x50];
    if (!np || npaths < 1) { snprintf(err, errn, "No add-on content was given."); goto out; }

    // 1. the dumps, and what is built in already
    if (cb) cb(0.01f, "Reading the add-on content…");
    keys = keys_read(keys_path);
    if (!keys) {
        bool all_nup = true;
        for (int k = 0; k < npaths; k++) all_nup &= nup_is_name(paths[k]);
        if (!all_nup) { snprintf(err, errn, "The keys file %s could not be read.", keys_path); goto out; }
        keys = strdup("");   // a .nup needs none
    }
    ini = read_text(VFS_SD, ini_path, 16384);
    if (!ini) ini = strdup("");
    char list[DLC_IDS_TEXT] = "", base_hex[200] = "", signed_list[DLC_IDS_TEXT] = "";
    ini_get(ini, "dlc", list, sizeof(list));
    bool signed_known = ini_get(ini, "dlc_signed", signed_list, sizeof(signed_list));
    uint64_t ids[AOC_MAX_ADD_ONS + 1];
    int nids = parse_ids(list, ids, AOC_MAX_ADD_ONS + 1);
    for (int k = 0; k < npaths; k++) {
        NewPack *p = &np[k];
        char e[400] = "";
        const char *base = strrchr(paths[k], '/');
        snprintf(p->name, sizeof(p->name), "%s", base ? base + 1 : paths[k]);
        if (cb && npaths > 1) cb(0.01f + 0.02f * (float)k / (float)npaths, "Reading the add-on content…");
        VfsFile *nf = vfs_open(VFS_SD, paths[k], false);
        if (!nf) snprintf(e, sizeof(e), "%s could not be opened.", paths[k]);
        else {
            char why[300];
            bool read_ok = is_nup_file(nf) ? nup_pack_read(nf, p, why, sizeof(why))
                                           : dlcpkg_read(vfs_cb, nf, (uint64_t)vfs_size(nf), keys, &p->pkg, why, sizeof(why));
            vfs_close(nf);
            if (!read_ok) {
                if (strict) snprintf(e, sizeof(e), "%s", why);
                else snprintf(e, sizeof(e), "%s: %s", p->name, why);
            }
        }
        if (!e[0]) {
            DlcPackage *pkg = &p->pkg;
            p->index = (int)((int64_t)pkg->title_id - (int64_t)(pkg->application_id + 0x1000));
            const char *known = dlc_known_name(pkg->title_id);
            if (known[0]) snprintf(p->name, sizeof(p->name), "%s", known);
            else snprintf(p->name, sizeof(p->name), "add-on content %d", p->index);
            if (strict) {
                snprintf(out->title_id, sizeof(out->title_id), "%016llx", (unsigned long long)pkg->title_id);
                out->index = p->index;
                out->version = pkg->version;
                out->required_version = pkg->required_version;
                snprintf(out->name, sizeof(out->name), "%s", p->name);
            }
            bool twice = false;
            for (int j = 0; j < k; j++) twice |= np[j].take && np[j].pkg.title_id == pkg->title_id;
            bool in = false;
            for (int i = 0; i < nids; i++) in |= ids[i] == pkg->title_id;
            if (pkg->application_id != (program_id & ~0xFFFull))
                snprintf(e, sizeof(e), "This add-on content is for the game %016llx, not for this one (%016llx).",
                         (unsigned long long)pkg->application_id, (unsigned long long)program_id);
            else if (p->index < 0 || p->index > AOC_MAX_INDEX)
                snprintf(e, sizeof(e), "The add-on content's ID %016llx is not one of this game's add-on content IDs.",
                         (unsigned long long)pkg->title_id);
            else if (version_code >= 0 && pkg->required_version > version_code)
                snprintf(e, sizeof(e), "%s needs version %u or later of the game; the library holds version %lld. "
                         "Update the game first (prepare_game.py with the update, or the console converter once it "
                         "handles updates).", p->name, pkg->required_version, (long long)version_code);
            else if (in) snprintf(e, sizeof(e), "%s is already built into this game.", p->name);
            else if (twice) snprintf(e, sizeof(e), "%s is on the card twice; it goes in once.", p->name);
        }
        if (e[0]) {
            if (strict) { snprintf(err, errn, "%s", e); goto out; }
            skip_note(out, e);
            continue;
        }
        p->take = true;
        nnew++;
    }
    if (nnew && nids + nnew > AOC_MAX_ADD_ONS) {
        if (strict) snprintf(err, errn, "This game has %d add-ons built in, the most SeedSwap can add.", nids);
        else snprintf(err, errn, "That would make %d add-ons; the most SeedSwap can add is %d.", nids + nnew,
                      AOC_MAX_ADD_ONS);
        goto out;
    }
    if (!nnew) {
        snprintf(err, errn, "None of them could be added. %s", out->skipped);
        goto out;
    }
    rf = vfs_open(VFS_SD, romfs, true);
    int64_t romfs_size = rf ? vfs_size(rf) : -1;
    if (!rf || romfs_size < 0x50 || !read_at(rf, 0, old_header, 0x50)) {
        snprintf(err, errn, "The game's romfs.bin could not be opened for writing: %s", vfs_last_error());
        goto out;
    }
    memcpy(base_header, old_header, 0x50);
    if (nids) {
        if (!ini_get(ini, "romfs_base_header", base_hex, sizeof(base_hex)) || !unhex(base_hex, base_header, 0x50)) {
            snprintf(err, errn, "game.ini does not record romfs.bin's header from before its add-on content, so another one "
                     "cannot be added here. Add them together on the PC (prepare_game.py).");
            goto out;
        }
        for (int i = 0; i < nids; i++) {
            Built *b = &built[nbuilt];
            b->index = (int)((int64_t)ids[i] - (int64_t)base_id);
            aoc_image_name(b->index, b->name);
            char path[64];
            snprintf(path, sizeof(path), "/" AOC_DIRECTORY "/%s", b->name);
            uint64_t at = 0, len = 0;
            bool found = romfs_find(vfs_cb, rf, old_header, path, &at, &len);
            if (found && len > DLCPKG_MAX_IMAGE) b->at = at;
            else if (!found || !(b->image = malloc(len ? (size_t)len : 1)) ||
                     !read_at(rf, (int64_t)at, b->image, (size_t)len)) {
                snprintf(err, errn, "The add-on content already built in (%s) could not be read back from romfs.bin.", path);
                goto out;
            }
            b->size = (size_t)len;
            b->is_signed = signed_known ? id_listed(signed_list, ids[i]) : -1;
            const char *kn = dlc_known_name(ids[i]);
            if (kn[0]) snprintf(b->label, sizeof(b->label), "%s", kn);
            else snprintf(b->label, sizeof(b->label), "add-on content %d", b->index);
            nbuilt++;
        }
    }
    // a dump that is not an original: refused when it lacks what the game's original packs hold
    {
        if (cb) cb(0.03f, "Checking that the dumps are originals…");
        int mounts = -2, warned = 0;
        char first_warning[sizeof(out->warning)] = "";
        for (int k = 0; k < npaths; k++) {
            NewPack *p = &np[k];
            if (!p->take) continue;
            char msg[sizeof(out->warning)];
            DlcVerdict v = judge_new(&p->pkg, p->name, built, nbuilt, siblings, nsiblings, paths[k], keys, msg,
                                     sizeof(msg));
            if (v == DLC_REFUSE && mounts == -2) mounts = image_mounts_add_ons(exefs, rf, old_header);
            if (v == DLC_REFUSE && mounts == 0) {  // its files are never opened
                app_log("DLC: let in, as this game never opens add-on files; the dump check said: %s", msg);
                snprintf(msg, sizeof(msg), "%s isn't signed by Nintendo. This game never opens add-on files, so it "
                         "was added anyway.", p->name);
                v = DLC_WARN;
            }
            if (v == DLC_REFUSE) {
                if (strict) { snprintf(err, errn, "%s", msg); goto out; }
                skip_note(out, msg);
                p->take = false;
                nnew--;
                continue;
            }
            if (v == DLC_WARN) {
                if (!warned++) snprintf(first_warning, sizeof(first_warning), "%s", msg);
                app_log("DLC: %s", msg);
            }
        }
        if (warned == 1) snprintf(out->warning, sizeof(out->warning), "%s", first_warning);
        else if (warned > 1)
            snprintf(out->warning, sizeof(out->warning), "%d of them aren't signed by Nintendo, so they may be rebuilt "
                     "dumps. If the game crashes, remove the DLC again.", warned);
        if (!nnew) {
            snprintf(err, errn, "None of them could be added. %s", out->skipped);
            goto out;
        }
    }
    memset(keys, 0, strlen(keys));
    out->first = nids == 0;
    out->added = nnew;
    if (!strict) {
        for (int k = 0; k < npaths; k++)
            if (np[k].take) {
                if (nnew == 1) snprintf(out->name, sizeof(out->name), "%s", np[k].name);
                snprintf(out->title_id, sizeof(out->title_id), "%016llx", (unsigned long long)np[k].pkg.title_id);
                out->index = np[k].index;
                break;
            }
        if (nnew > 1) snprintf(out->name, sizeof(out->name), "%d add-ons", nnew);
    }
    int indices[AOC_MAX_ADD_ONS];
    RomfsNewFile files[AOC_MAX_ADD_ONS];
    for (int i = 0; i < nbuilt; i++) {
        indices[i] = built[i].index;
        files[i] = (RomfsNewFile){built[i].name, built[i].image, built[i].size, built[i].at};
    }
    int count = nbuilt;
    for (int k = 0; k < npaths; k++) {
        if (!np[k].take) continue;
        aoc_image_name(np[k].index, np[k].file);
        indices[count] = np[k].index;
        files[count++] = (RomfsNewFile){np[k].file, np[k].pkg.image, np[k].pkg.image_size, 0};
    }
    // sort by index, as the PC tools do
    for (int i = 1; i < count; i++)
        for (int j = i; j > 0 && indices[j] < indices[j - 1]; j--) {
            int t = indices[j]; indices[j] = indices[j - 1]; indices[j - 1] = t;
            RomfsNewFile tf = files[j]; files[j] = files[j - 1]; files[j - 1] = tf;
        }

    // 3. the RomFS plan (from the tables of the game without DLC)
    if (!romfs_plan(vfs_cb, rf, base_header, (uint64_t)romfs_size, AOC_DIRECTORY, files, count, &plan, err, errn)) goto out;
    out->tail_bytes = (int64_t)(plan.tail_size + plan.streamed);
    int64_t free_space = vfs_free_space(VFS_SD);
    if (free_space >= 0 && free_space < out->tail_bytes + 2 * 33 * 1024 * 1024 + 16 * 1024 * 1024) {
        snprintf(err, errn, "Not enough free space on the SD card (needs about %lld MB).",
                 (long long)((out->tail_bytes + 82 * 1024 * 1024) >> 20));
        goto out;
    }

    // 4. the code images, written beside the old ones and read back
    uint8_t digest[32], digest_nc[32];
    if (!patch_image(exefs, part, indices, count, digest, out, cb, 0.05f, 0.45f, err, errn)) goto out;
    bool have_nocompat = exists(nocompat, NULL);
    if (have_nocompat && !patch_image(nocompat, nocompat_part, indices, count, digest_nc, out, cb, 0.45f, 0.8f, err, errn)) {
        vfs_delete(VFS_SD, part);
        goto out;
    }

    // 5. romfs.bin: the tail, then the header; both read back
    if (cb) cb(0.82f, "Appending the add-on content to romfs.bin…");
    {
        uint8_t want[32], got[32], head[0x50];
        bool w = true;
        int64_t cursor = romfs_size;
        for (int i = 0; w && i < count; i++) {
            if (files[i].data || files[i].at) continue;
            int k = 0;
            while (k < npaths && !(np[k].take && !strcmp(np[k].file, files[i].name))) k++;
            if (k == npaths || (!np[k].pkg.stream && !np[k].nup)) {
                snprintf(err, errn, "Internal error: %s has no data.", files[i].name);
                goto undo;
            }
            w = zero_fill(rf, cursor, (int64_t)plan.file_offset[i]);
            VfsFile *src = w ? vfs_open(VFS_SD, paths[k], false) : NULL;
            Copying cp = {cb, np[k].name, 0.82f, 0.88f};
            if (src && np[k].nup) {   // the RomFS image built from the .nup's files, each checked as it is read
                nup_set_reader(np[k].nup, vfs_cb, src);
                w = nup_romfs_write(np[k].nup, np[k].nup_title, rf_write, rf, plan.file_offset[i], np[k].sha,
                                    copy_progress, &cp, err, errn);
                nup_set_reader(np[k].nup, vfs_cb, NULL);
            } else
                w = src && dlcpkg_copy(&np[k].pkg, vfs_cb, src, rf_write, rf, plan.file_offset[i], np[k].sha,
                                       copy_progress, &cp, err, errn);
            if (src) vfs_close(src);
            if (!w) {
                if (!src) snprintf(err, errn, "%s could not be opened again.", paths[k]);
                goto undo;
            }
            cursor = (int64_t)(plan.file_offset[i] + files[i].size);
            app_log("DLC: %s: %lld bytes copied from its dump into romfs.bin", np[k].name, (long long)files[i].size);
        }
        w = zero_fill(rf, cursor, (int64_t)plan.tail_at) &&
            vfs_write(rf, (int64_t)plan.tail_at, plan.tail, plan.tail_size) == 0 && vfs_flush(rf) == 0;
        sha256(plan.tail, plan.tail_size, want);
        w = w && vfs_size(rf) == (int64_t)plan.new_size &&
            sha_region(rf, (int64_t)plan.tail_at, (int64_t)plan.tail_size, got) && !memcmp(want, got, 32);
        if (!w) {
            snprintf(err, errn, "The add-on content could not be appended to romfs.bin (or did not read back); the game "
                     "is unchanged.");
            goto undo;
        }
        if (cb) cb(0.9f, "Pointing romfs.bin at the new file tables…");
        header_written = true;
        w = vfs_write(rf, 8, plan.new_header + 8, 0x48) == 0 && vfs_flush(rf) == 0 && read_at(rf, 0, head, 0x50) &&
            !memcmp(head, plan.new_header, 0x50);
        for (int i = 0; w && i < count; i++) {
            char path[64];
            snprintf(path, sizeof(path), "/" AOC_DIRECTORY "/%s", files[i].name);
            uint64_t at = 0, len = 0;
            uint8_t *back = NULL;
            w = romfs_find(vfs_cb, rf, plan.new_header, path, &at, &len) && len == files[i].size &&
                at == plan.file_offset[i];
            if (w && files[i].data)
                w = (back = malloc(len ? (size_t)len : 1)) && read_at(rf, (int64_t)at, back, (size_t)len) &&
                    !memcmp(back, files[i].data, (size_t)len);
            else if (w && !files[i].at) {
                if (cb) cb(0.89f, "Reading the add-on content back…");
                int k = 0;
                while (k < npaths && !(np[k].take && !strcmp(np[k].file, files[i].name))) k++;
                w = k < npaths && sha_region(rf, (int64_t)at, (int64_t)len, got) && !memcmp(got, np[k].sha, 32);
            }
            free(back);
        }
        // the new tables hold the game's own files and the new ones
        w = w && romfs_count_files(vfs_cb, rf, plan.new_header) == romfs_count_files(vfs_cb, rf, base_header) + count;
        if (!w) {
            snprintf(err, errn, "romfs.bin does not read back as intended after the header was rewritten; the old "
                     "header was put back and the game is unchanged.");
            goto undo;
        }
    }

    // 6. swap the images in; keep the ones without DLC the first time
    if (cb) cb(0.95f, "Putting the new game image in place…");
    {
        char old_key[17] = "", new_key[17] = "";
        compat_image_key(exefs, old_key);
        mkdirs(VFS_SD, game_dir);
        bool moved = out->first && !exists(kept, NULL) ? vfs_rename(VFS_SD, exefs, kept) == 0 : vfs_delete(VFS_SD, exefs) == 0;
        if (!moved || vfs_rename(VFS_SD, part, exefs) != 0) {
            if (!exists(exefs, NULL) && out->first) vfs_rename(VFS_SD, kept, exefs);
            snprintf(err, errn, "The new game image could not be moved into place.");
            goto undo;
        }
        if (have_nocompat) {
            char kept_nc[300];
            snprintf(kept_nc, sizeof(kept_nc), "%s/exefs-nocompat-nodlc.nsp", game_dir);
            if (out->first && !exists(kept_nc, NULL)) vfs_rename(VFS_SD, nocompat, kept_nc);
            else vfs_delete(VFS_SD, nocompat);
            vfs_rename(VFS_SD, nocompat_part, nocompat);
        }
        if (out->first) {  // Nintendo's patch records of the image without DLC go with it
            static const char *RECORDS[][2] = {{"compat.ini", "compat-nodlc.ini"}, {"compat.json", "compat-nodlc.json"}};
            for (int i = 0; i < 2; i++) {
                char from[300], to[300];
                snprintf(from, sizeof(from), "%s/%s", game_dir, RECORDS[i][0]);
                snprintf(to, sizeof(to), "%s/%s", game_dir, RECORDS[i][1]);
                char *t = exists(to, NULL) ? NULL : read_text(VFS_SD, from, 64 * 1024);
                if (t) write_text(VFS_SD, to, t);
                free(t);
            }
        }
        if (compat_image_key(exefs, new_key) && old_key[0]) compat_rekey(game_dir, old_key, new_key);
    }

    // 7. game.ini
    {
        char ids_text[DLC_IDS_TEXT] = "", names[DLC_NAMES_TEXT] = "", v[64];
        bool names_full = false;
        for (int i = 0; i < count; i++) {
            uint64_t id = base_id + (uint64_t)indices[i];
            const char *n = dlc_known_name(id);
            char fallback[40], item[160];
            snprintf(fallback, sizeof(fallback), "add-on content %d", indices[i]);
            snprintf(ids_text + strlen(ids_text), sizeof(ids_text) - strlen(ids_text), "%s%016llx", i ? "," : "",
                     (unsigned long long)id);
            if (names_full) continue;
            size_t at = strlen(names);
            snprintf(item, sizeof(item), "%s%s", i ? ", " : "", n[0] ? n : fallback);
            if (at + strlen(item) + 24 >= sizeof(names)) {  // the rest as a number
                snprintf(names + at, sizeof(names) - at, " and %d more", count - i);
                names_full = true;
            } else snprintf(names + at, sizeof(names) - at, "%s", item);
        }
        ini_set(&ini, "dlc", ids_text);
        ini_set(&ini, "dlc_names", names);
        // which of them are original dumps (signed by Nintendo), for the next one's check
        char signed_ids[DLC_IDS_TEXT] = "";
        for (int i = 0; i < count; i++) {
            uint64_t id = base_id + (uint64_t)indices[i];
            int fresh = -1;  // one of the new ones
            for (int k = 0; k < npaths; k++)
                if (np[k].take && np[k].pkg.title_id == id) fresh = k;
            bool s = fresh >= 0 ? np[fresh].pkg.is_signed : signed_known && id_listed(signed_list, id);
            if (s)
                snprintf(signed_ids + strlen(signed_ids), sizeof(signed_ids) - strlen(signed_ids), "%s%016llx",
                         signed_ids[0] ? "," : "", (unsigned long long)id);
        }
        if (signed_known || nids == 0) ini_set(&ini, "dlc_signed", signed_ids);
        snprintf(v, sizeof(v), "%lld", (long long)plan.new_size);
        ini_set(&ini, "romfs_size", v);
        char have[200] = "";
        if (!ini_get(ini, "romfs_base_header", have, sizeof(have)) || !have[0]) {
            hexs(old_header, 0x50, hex);
            ini_set(&ini, "romfs_base_header", hex);
            snprintf(v, sizeof(v), "%lld", (long long)romfs_size);
            ini_set(&ini, "romfs_base_size", v);
        }
        ini_set(&ini, "romfs_sha256", NULL);  // the whole file was not hashed here
        hexs(digest, 32, hex);
        ini_set(&ini, "exefs_sha256", hex);
        if (!write_text(VFS_SD, ini_path, ini)) app_log("DLC: game.ini could not be written");
    }
    if (nnew == 1)
        app_log("DLC: %s (%s, number %d) built into %016llx: %d sdk instructions, %lld bytes appended to romfs.bin",
                out->name, out->title_id, out->index, (unsigned long long)program_id, out->changed,
                (long long)out->tail_bytes);
    else
        app_log("DLC: %d add-ons built into %016llx together (%d in all): %d sdk instructions, %lld bytes appended to "
                "romfs.bin", nnew, (unsigned long long)program_id, count, out->changed, (long long)out->tail_bytes);
    if (cb) cb(1.f, "Done");
    ok = true;
    goto out;

undo:
    if (header_written && rf) {
        vfs_write(rf, 8, old_header + 8, 0x48);
        vfs_flush(rf);
    }
    vfs_delete(VFS_SD, part);
    vfs_delete(VFS_SD, nocompat_part);
out:
    if (rf) vfs_close(rf);
    for (int i = 0; i < nbuilt; i++) free(built[i].image);
    romfs_plan_free(&plan);
    for (int k = 0; np && k < npaths; k++) {
        dlcpkg_free(&np[k].pkg);
        nup_close(np[k].nup);
    }
    free(np);
    if (keys) {
        memset(keys, 0, strlen(keys));
        free(keys);
    }
    free(ini);
    if (!ok) app_log("DLC: not built in: %s", err);
    return ok;
}

bool dlc_add(const char *nsp_path, const char *keys_path, const char *folder, const char *game_dir, uint64_t program_id,
             int64_t version_code, const char *const *siblings, int nsiblings, ProgressFn cb, DlcResult *out, char *err,
             size_t errn) {
    return dlc_add_set(&nsp_path, 1, true, keys_path, folder, game_dir, program_id, version_code, siblings, nsiblings, cb,
                       out, err, errn);
}

bool dlc_add_many(const char *const *nsp_paths, int npaths, const char *keys_path, const char *folder,
                  const char *game_dir, uint64_t program_id, int64_t version_code, const char *const *siblings,
                  int nsiblings, ProgressFn cb, DlcResult *out, char *err, size_t errn) {
    return dlc_add_set(nsp_paths, npaths, false, keys_path, folder, game_dir, program_id, version_code, siblings,
                       nsiblings, cb, out, err, errn);
}

bool dlc_remove(const char *folder, const char *game_dir, char *err, size_t errn) {
    char exefs[300], kept[300], aside[300], ini_path[300], romfs[300];
    snprintf(exefs, sizeof(exefs), "%s/exefs.nsp", folder);
    snprintf(kept, sizeof(kept), "%s/" DLC_KEPT_IMAGE, game_dir);
    snprintf(aside, sizeof(aside), "%s/exefs.nsp.undo", folder);
    snprintf(ini_path, sizeof(ini_path), "%s/game.ini", game_dir);
    snprintf(romfs, sizeof(romfs), "%s/romfs.bin", folder);
    int64_t ks = 0, cs = 0;
    if (!exists(kept, &ks) || !exists(exefs, &cs) || ks != cs) {
        snprintf(err, errn, "The game image without add-on content (%s) is not on the SD card, so there is nothing to "
                 "go back to.", kept);
        return false;
    }
    char *ini = read_text(VFS_SD, ini_path, 16384);
    char base_hex[200] = "";
    uint8_t base[0x50];
    bool have_header = ini && ini_get(ini, "romfs_base_header", base_hex, sizeof(base_hex)) && unhex(base_hex, base, 0x50);
    vfs_delete(VFS_SD, aside);
    if (vfs_rename(VFS_SD, exefs, aside) != 0 || vfs_rename(VFS_SD, kept, exefs) != 0) {
        vfs_rename(VFS_SD, aside, exefs);
        free(ini);
        snprintf(err, errn, "The files could not be moved.");
        return false;
    }
    vfs_delete(VFS_SD, aside);
    static const char *BACK[][2] = {{"compat-nodlc.ini", "compat.ini"}, {"compat-nodlc.json", "compat.json"},
                                    {"exefs-nocompat-nodlc.nsp", COMPAT_ORIGINAL}};
    for (int i = 0; i < 3; i++) {
        char from[300], to[300];
        snprintf(from, sizeof(from), "%s/%s", game_dir, BACK[i][0]);
        snprintf(to, sizeof(to), "%s/%s", game_dir, BACK[i][1]);
        if (!exists(from, NULL)) continue;
        vfs_delete(VFS_SD, to);
        vfs_rename(VFS_SD, from, to);
    }
    if (have_header) {  // romfs.bin: its old header back; the tail stays, unused
        VfsFile *rf = vfs_open(VFS_SD, romfs, true);
        uint8_t head[0x50];
        bool w = rf && vfs_write(rf, 8, base + 8, 0x48) == 0 && vfs_flush(rf) == 0 && read_at(rf, 0, head, 0x50) &&
                 !memcmp(head, base, 0x50);
        if (rf) vfs_close(rf);
        if (!w) app_log("DLC removed, but romfs.bin's old header could not be written back (the game still works)");
    }
    if (ini) {
        ini_set(&ini, "dlc", NULL);
        ini_set(&ini, "dlc_names", NULL);
        ini_set(&ini, "dlc_signed", NULL);
        ini_set(&ini, "romfs_sha256", NULL);
        ini_set(&ini, "exefs_sha256", NULL);
        write_text(VFS_SD, ini_path, ini);
        free(ini);
    }
    app_log("DLC removed: %s is the image without add-on content again", exefs);
    return true;
}
