// SPDX-License-Identifier: GPL-2.0-only
#include "home.h"
#include "wb.h"
#include "sigcmd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compat/nsofile.h"
#include "crypto.h"
#include "hosts.h"
#include "nsp.h"
#include "nup.h"
#include "nupkg.h"
#include "pkg.h"
#include "stage.h"

#define MAX_ITEMS 96
#define MAX_METAS 2
#define MAX_CODEINFO 8
#define CHUNK (4u << 20)
#define CODEINFO_ENTRY (0x20 + 0x1a4)

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }
static void wr64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> 8 * i); }

static void hex(const uint8_t *b, size_t n, char *out) {
    static const char D[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = D[b[i] >> 4]; out[2 * i + 1] = D[b[i] & 15]; }
    out[2 * n] = 0;
}

static int nib(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static bool unhex(const char *s, uint8_t *out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int a = nib(s[2 * i]), b = a < 0 ? -1 : nib(s[2 * i + 1]);
        if (b < 0) return false;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
}

static bool ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

static int generation(const uint8_t *h) {
    int g = h[0x206] > h[0x220] ? h[0x206] : h[0x220];
    return g > 0 ? g - 1 : 0;
}

typedef struct {
    Pkg *pkg;
    int entry;
    uint8_t id[16];
    uint64_t size;
    bool convert;      // title key into the key area
    bool cartridge;    // the cartridge mark is cleared
    bool plain;
    bool program;      // a Program NCA
    uint64_t program_id;
} Item;

typedef struct {
    uint8_t key[16];   // ncm's content meta key: id, version, type, install type 0
    uint32_t version;
    uint8_t *cnmt;     // the packaged content list, as in the dump
    size_t cnmt_size;
    int item;          // the Meta NCA's item
} Meta;

typedef struct {
    uint64_t program;
    uint8_t entry[CODEINFO_ENTRY];
} CodeInfo;

// A Switch 2 host whose own signed NPDM and code data SeedSwap keeps (SD:/seedswap/hosts/<id>/).
typedef struct {
    uint64_t id;
    char name[64];
    uint8_t *npdm;
    size_t n;
    uint8_t info[0x1a4];
} Donor;

typedef struct {
    VfsFile *f[2];
    Pkg *pkg[2];
    Meta metas[MAX_METAS];
    int meta_count;
    Item items[MAX_ITEMS];
    int item_count;
    uint64_t programs[MAX_CODEINFO];   // programs that get a code info file
    int program_count;
    CodeInfo infos[MAX_CODEINFO];
    int info_count;
    HomeInstall info;
    Donor donor;       // a Switch 2 game stored in clear: whose signature it starts with (npdm NULL: none needed)
    const uint8_t *icon;
    size_t icon_n;
    bool icon_used, icon_kept;
} Job;

static bool exefs_npdm(Nca *n, uint8_t **out, size_t *size, uint64_t *room);
static bool find_donor(const uint8_t *game, size_t gn, uint64_t room, Donor *d, char *why, size_t whyn);

// Games on HOME need signature patches: FS then opens an NCA whose header fails its signature check, and a
// Switch 2 game dumped in the Switch 1 format with the content attributes Switch 2 content has. They come from
// the HEN of ouncebrew/kaihen#34, or from SeedSwap's plugin (plat_signature_source). SeedSwap hands the plugin
// FS's process from HEN when it starts (kaiHEN 20261201.1 and newer); on 20261201 the Seedsow launcher does.
// SeedSwap puts the plugin on the SD card here when it isn't there or is another build; kaiHEN starts it at its
// next start.
static bool patches_ready(char *err, size_t errn) {
    if (klfs_level() < 1) {
        snprintf(err, errn, "Games on HOME need kaiHEN's LayeredFS, which isn't on now.");
        return false;
    }
    SigSource src = plat_signature_source();
    if (src == SIGSRC_HEN || src == SIGSRC_PLUGIN) return true;
    if (klfs_level() < 3) {
        snprintf(err, errn, "Games on HOME need kaiHEN 20261201.1 or newer.");
        return false;
    }
    int put = plat_signature_plugin_install();   // also replaces an older build of the plugin
    if (put >= 0) app_log("HOME: signature patch plugin %s SD:" SIGCMD_PLUGIN_FILE, put ? "put on" : "already on");
    else app_log("ERROR HOME: SD:" SIGCMD_PLUGIN_FILE " could not be written: %s", vfs_last_error());
    bool old_hen = src == SIGSRC_PLUGIN_OLD_HEN || plat_hen_protocol() < 14;
    if (put < 0)
        snprintf(err, errn, "Games on HOME need SeedSwap's signature patch plugin, which couldn't be put on the "
                 "SD card (SD:" SIGCMD_PLUGIN_FILE ").");
    else if (old_hen)
        snprintf(err, errn, "Games on HOME need kaiHEN 20261201.1 or newer. Update kaiHEN, then restart the "
                 "console.");
    else if (src == SIGSRC_PLUGIN_OUTDATED)
        snprintf(err, errn, "A new build of SeedSwap's signature patch plugin is on the SD card. Restart the "
                 "console to start it.");
    else if (src == SIGSRC_PLUGIN_NO_FS && !put)
        snprintf(err, errn, "SeedSwap couldn't hand FS's process to its signature patch plugin. Restart the "
                 "console. If it happens again, see SD:" SIGCMD_STATUS_FILE ".");
    else
        snprintf(err, errn, "Games on HOME need SeedSwap's signature patch plugin. It's on the SD card now: "
                 "restart the console.");
    return false;
}

static int vfs_cb(void *user, uint64_t off, void *buf, size_t n) {
    size_t got = 0;
    return vfs_read((VfsFile *)user, (int64_t)off, buf, n, &got) == 0 && got == n ? 0 : -1;
}

static const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static void job_close(Job *j) {
    free(j->donor.npdm);
    for (int i = 0; i < j->meta_count; i++) free(j->metas[i].cnmt);
    if (j->pkg[1] && j->pkg[1] != j->pkg[0]) pkg_close(j->pkg[1]);
    pkg_close(j->pkg[0]);
    for (int i = 0; i < 2; i++)
        if (j->f[i]) vfs_close(j->f[i]);
    memset(j, 0, sizeof(*j));
}

// The packaged content list (.cnmt) inside a Meta NCA, malloc'd.
static uint8_t *cnmt_read(Pkg *p, int entry, size_t *size) {
    Nca n;
    char err[240];
    if (!nca_open(p, entry, &n, err, sizeof(err))) return NULL;
    NcaSection s;
    uint8_t *pfs = NULL, *out = NULL;
    uint64_t pfs_off = 0, pfs_size = 0;
    if (nca_section(&n, 1, 0, &s)) {
        pfs_off = rd64(s.fs + 0x40);
        pfs_size = rd64(s.fs + 0x48);
    }
    if (pfs_size >= 0x10 && pfs_size <= 1024 * 1024 && (pfs = malloc((size_t)pfs_size)) &&
        nca_section_read(&n, &s, pfs_off, pfs, (size_t)pfs_size) && !memcmp(pfs, "PFS0", 4)) {
        Pfs0Entry inner[8];
        int count = pfs0_list(pfs, (size_t)pfs_size, inner, 8);
        for (int k = 0; k < count && !out; k++)
            if (ends_with(inner[k].name, ".cnmt") && inner[k].size >= 0x20 && inner[k].offset + inner[k].size <= pfs_size &&
                (out = malloc((size_t)inner[k].size))) {
                memcpy(out, pfs + inner[k].offset, (size_t)inner[k].size);
                *size = (size_t)inner[k].size;
            }
    }
    free(pfs);
    nca_close(&n);
    return out;
}

static int add_item(Job *j, Pkg *p, int entry, const uint8_t id[16], char *err, size_t errn) {
    for (int i = 0; i < j->item_count; i++)
        if (!memcmp(j->items[i].id, id, 16)) return i;
    if (j->item_count >= MAX_ITEMS) {
        snprintf(err, errn, "The game has more than %d files; that is more than SeedSwap handles.", MAX_ITEMS);
        return -1;
    }
    Nca n;
    char e2[240];
    if (!nca_open(p, entry, &n, e2, sizeof(e2))) {
        snprintf(err, errn, "%s", e2);
        return -1;
    }
    Item *it = &j->items[j->item_count];
    memset(it, 0, sizeof(*it));
    it->pkg = p;
    it->entry = entry;
    memcpy(it->id, id, 16);
    it->size = n.size;
    static const uint8_t zero[16];
    it->convert = memcmp(n.header + 0x230, zero, 16) != 0;
    it->cartridge = n.header[0x204] == 1;
    it->plain = n.e->plain;
    it->program = n.header[0x205] == NCA_PROGRAM;
    it->program_id = rd64(n.header + 0x210);
    nca_close(&n);
    return j->item_count++;
}

// A content list of the dump (by title and type) with its NCAs added to the job.
static bool add_meta(Job *j, Pkg *p, const PkgMeta *want, char *err, size_t errn) {
    for (int e = 0; e < p->count; e++) {
        const PkgEntry *pe = &p->entries[e];
        if (!pe->nca || pe->content_type != NCA_META) continue;
        size_t size = 0;
        uint8_t *c = cnmt_read(p, e, &size);
        if (!c) continue;
        if (rd64(c) != want->title_id || c[0xc] != want->type || rd32(c + 8) != want->version) {
            free(c);
            continue;
        }
        uint8_t id[16];
        if (strlen(pe->name) < 32 || !unhex(pe->name, id, 16)) {
            free(c);
            snprintf(err, errn, "The content list file %s is not named by its ID.", pe->name);
            return false;
        }
        Meta *m = &j->metas[j->meta_count++];
        m->cnmt = c;
        m->cnmt_size = size;
        m->version = want->version;
        memset(m->key, 0, 16);
        wr64(m->key, want->title_id);
        wr32(m->key + 8, want->version);
        m->key[12] = want->type;
        uint16_t ext = rd16(c + 0xe), records = rd16(c + 0x10);
        if (0x20u + ext + 0x38u * records > size) {
            snprintf(err, errn, "The content list in %s is cut short.", pe->name);
            return false;
        }
        if ((m->item = add_item(j, p, e, id, err, errn)) < 0) return false;
        for (unsigned r = 0; r < records; r++) {
            const uint8_t *rec = c + 0x20 + ext + 0x38 * r;
            if (rec[0x36] == 6) continue;   // delta fragments: only for updating an older install
            PkgContent pc = {0};
            memcpy(pc.id, rec + 0x20, 16);
            int entry = pkg_content_entry(p, &pc);
            if (entry < 0) {
                char name[33];
                hex(pc.id, 16, name);
                snprintf(err, errn, "The dump lacks %s.nca, which its content list names; the dump is incomplete.", name);
                return false;
            }
            if (add_item(j, p, entry, pc.id, err, errn) < 0) return false;
        }
        return true;
    }
    snprintf(err, errn, "The content list of %016llx cannot be read from the dump.", (unsigned long long)want->title_id);
    return false;
}

static bool job_open(const char *base_path, const char *update_path, const char *keys_path, Job *j, char *err,
                     size_t errn) {
    memset(j, 0, sizeof(*j));
    if (nup_is_name(base_path) || (update_path && nup_is_name(update_path))) {
        snprintf(err, errn, "A .nup holds the game's files, not the packages HOME needs. Add it to the library instead.");
        return false;
    }
    char *keys = keys_read(keys_path);
    const char *paths[2] = {base_path, update_path && update_path[0] && strcmp(update_path, base_path) ? update_path : NULL};
    char e2[300];
    bool ok = true;
    for (int i = 0; ok && i < 2; i++) {
        if (!paths[i]) continue;
        j->f[i] = vfs_open(VFS_SD, paths[i], false);
        if (!j->f[i]) {
            snprintf(err, errn, "%s cannot be opened (%s).", base_name(paths[i]), vfs_last_error());
            ok = false;
        } else if (!(j->pkg[i] = pkg_open(vfs_cb, j->f[i], (uint64_t)vfs_size(j->f[i]), keys, e2, sizeof(e2)))) {
            snprintf(err, errn, "%s: %s", base_name(paths[i]), e2);
            ok = false;
        }
    }
    if (keys) memset(keys, 0, strlen(keys));
    free(keys);
    if (!ok) {
        job_close(j);
        return false;
    }
    Pkg *base = j->pkg[0], *upd = j->pkg[1] ? j->pkg[1] : base;
    const PkgMeta *app = pkg_meta(base, META_APPLICATION, 0), *patch = NULL;
    if (!app) {
        snprintf(err, errn, "%s holds no base game.", base_name(base_path));
        job_close(j);
        return false;
    }
    for (int k = 0; pkg_meta(upd, META_PATCH, k); k++)
        if (pkg_meta(upd, META_PATCH, k)->other_id == app->title_id) patch = pkg_meta(upd, META_PATCH, k);
    if (j->pkg[1] && !patch) {
        snprintf(err, errn, "%s is not an update for %016llx.", base_name(update_path), (unsigned long long)app->title_id);
        job_close(j);
        return false;
    }
    if (!add_meta(j, base, app, err, errn) || (patch && !add_meta(j, upd, patch, err, errn))) {
        job_close(j);
        return false;
    }
    HomeInstall *in = &j->info;
    in->app_id = app->title_id;
    in->version = patch ? patch->version : app->version;
    PkgControl ctl;
    if (pkg_control(base, patch ? upd : NULL, 0, &ctl)) {
        snprintf(in->name, sizeof(in->name), "%s", ctl.name);
        snprintf(in->display_version, sizeof(in->display_version), "%s", ctl.display_version);
        pkg_control_free(&ctl);
    }
    if (!in->name[0]) nsp_name_from_file(base_path, in->name, sizeof(in->name));
    if (!in->name[0]) snprintf(in->name, sizeof(in->name), "%016llx", (unsigned long long)app->title_id);
    for (int i = 0; i < j->item_count; i++) {
        const Item *it = &j->items[i];
        in->contents++;
        in->bytes += (int64_t)it->size;
        in->converted += it->convert;
        if (it->plain && !it->pkg->have_header_key) {
            snprintf(err, errn, "This game's files are not encrypted. prod.keys is needed to put them on HOME "
                                "(SD:/switch/prod.keys).");
            job_close(j);
            return false;
        }
        if (!it->program || !(it->convert || it->cartridge || it->plain)) continue;
        // Loader checks every program's header signature with the key in main.npdm (retail Loader always does):
        // a Switch 2 game in clear has none that holds, so it starts with a host's signature and ACID
        if (it->plain && (it->program_id >> 56) == 0x04 && !j->donor.npdm) {
            Nca n;
            memset(&n, 0, sizeof(n));
            uint8_t *npdm = NULL;
            size_t nn = 0;
            uint64_t room = 0;
            char why[300];
            bool opened = nca_open(it->pkg, it->entry, &n, e2, sizeof(e2));
            bool read = opened && exefs_npdm(&n, &npdm, &nn, &room);
            if (opened) nca_close(&n);
            if (!read) {
                snprintf(err, errn, "The game's main.npdm can't be read.");
                job_close(j);
                return false;
            }
            bool found = find_donor(npdm, nn, room, &j->donor, why, sizeof(why));
            free(npdm);
            if (!found) {
                snprintf(err, errn, "%s", why);
                job_close(j);
                return false;
            }
            snprintf(in->signer, sizeof(in->signer), "%s", j->donor.name);
            app_log("HOME: %016llx starts with the signature of host %016llx (%s)", (unsigned long long)it->program_id,
                    (unsigned long long)j->donor.id, j->donor.name);
        }
        in->code_infos++;
        bool known = false;
        for (int k = 0; k < j->program_count; k++) known |= j->programs[k] == it->program_id;
        if (!known && j->program_count < MAX_CODEINFO) j->programs[j->program_count++] = it->program_id;
    }
    return true;
}

// ---- SeedSwap's list of its installs

static void ini_path(uint64_t app, char *out, size_t n) {
    snprintf(out, n, "%s/%016llx.ini", HOME_DIR, (unsigned long long)app);
}

static void old_codeinfo_path(uint64_t program, char *out, size_t n) {
    snprintf(out, n, HOME_OLD_CODEINFO_DIR "/%016llx.bin", (unsigned long long)program);
}

static bool write_whole(const char *path, const void *data, size_t n) {
    if (vfs_stat(VFS_SD, path, NULL, NULL) == 0) vfs_delete(VFS_SD, path);
    VfsFile *f = vfs_create(VFS_SD, path, (int64_t)n) == 0 ? vfs_open(VFS_SD, path, true) : NULL;
    bool ok = f && vfs_write(f, 0, data, n) == 0 && vfs_flush(f) == 0;
    if (f) vfs_close(f);
    return ok;
}

static bool write_ini(const Job *j, bool complete) {
    size_t cap = 1024 + (size_t)(j->item_count + j->meta_count + j->program_count) * 48;
    char *t = malloc(cap), line[64];
    if (!t) return false;
    const HomeInstall *in = &j->info;
    snprintf(t, cap,
             "app=%016llx\nversion=%u\ndisplay_version=%s\nname=%s\nsigner=%s\ncomplete=%d\ncontents=%d\nbytes=%lld\n"
             "converted=%d\ncode_infos=%d\n",
             (unsigned long long)in->app_id, in->version, in->display_version, in->name, in->signer, complete ? 1 : 0,
             in->contents, (long long)in->bytes, in->converted, in->code_infos);
    for (int i = 0; i < j->meta_count; i++) {
        char h[33];
        hex(j->metas[i].key, 16, h);
        snprintf(line, sizeof(line), "key=%s\n", h);
        strcat(t, line);
    }
    for (int i = 0; i < j->item_count; i++) {
        char h[33];
        hex(j->items[i].id, 16, h);
        snprintf(line, sizeof(line), "content=%s\n", h);
        strcat(t, line);
    }
    for (int i = 0; i < j->program_count; i++) {
        snprintf(line, sizeof(line), "codeinfo=%016llx\n", (unsigned long long)j->programs[i]);
        strcat(t, line);
    }
    char path[96];
    ini_path(in->app_id, path, sizeof(path));
    bool ok = mkdirs(VFS_SD, HOME_DIR) && write_text(VFS_SD, path, t);
    free(t);
    return ok;
}

static bool parse_install(const char *text, HomeInstall *out) {
    memset(out, 0, sizeof(*out));
    char v[160];
    if (!ini_get(text, "app", v, sizeof(v))) return false;
    out->app_id = strtoull(v, NULL, 16);
    out->version = (uint32_t)ini_get_i64(text, "version", 0);
    if (ini_get(text, "display_version", v, sizeof(v)))
        snprintf(out->display_version, sizeof(out->display_version), "%s", v);
    if (ini_get(text, "name", v, sizeof(v))) snprintf(out->name, sizeof(out->name), "%s", v);
    if (ini_get(text, "signer", v, sizeof(v))) snprintf(out->signer, sizeof(out->signer), "%s", v);
    out->complete = ini_get_i64(text, "complete", 0) == 1;
    out->contents = (int)ini_get_i64(text, "contents", 0);
    out->bytes = ini_get_i64(text, "bytes", 0);
    out->converted = (int)ini_get_i64(text, "converted", 0);
    out->code_infos = (int)ini_get_i64(text, "code_infos", 0);
    return out->app_id != 0;
}

bool home_is_ours(uint64_t app) {
    char path[96];
    ini_path(app, path, sizeof(path));
    return vfs_stat(VFS_SD, path, NULL, NULL) == 0;
}

int home_list(HomeInstall *out, int max) {
    VfsEntry *e = NULL;
    int count = 0, n = 0;
    if (vfs_list(VFS_SD, HOME_DIR, &e, &count)) return 0;
    for (int i = 0; i < count && n < max; i++) {
        if (e[i].is_dir || !ends_with(e[i].name, ".ini")) continue;
        char path[300];
        snprintf(path, sizeof(path), "%s/%s", HOME_DIR, e[i].name);
        char *t = read_text(VFS_SD, path, 64 * 1024);
        if (t && parse_install(t, &out[n])) n++;
        free(t);
    }
    free(e);
    return n;
}

// Undoes an install as listed in its ini text (each line "key=", "content=", "codeinfo="). Goes on past
// failures; false (first failure in err) if any step failed.
static bool undo(uint64_t app, const char *text, bool record, char *err, size_t errn) {
    bool ok = true;
    err[0] = 0;
#define FAIL(...) do { if (ok) snprintf(err, errn, __VA_ARGS__); ok = false; } while (0)
    if (record && home_record_exists(app) == 1 && home_record_delete(app))
        FAIL("The HOME entry could not be removed (%s).", home_last_error());
    for (const char *l = text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        uint8_t id[16];
        if (!strncmp(l, "key=", 4) && unhex(l + 4, id, 16)) {
            // not there when the install stopped before it, or the console's Data Management deleted the game
            if (home_meta_remove(id)) app_log("HOME: content list %.32s not removed (%s)", l + 4, home_last_error());
        } else if (!strncmp(l, "content=", 8) && unhex(l + 8, id, 16)) {
            if (home_content_has(id) && home_content_delete(id)) FAIL("Game data could not be removed (%s).", home_last_error());
        } else if (!strncmp(l, "codeinfo=", 9)) {
            char path[128];
            uint64_t program = strtoull(l + 9, NULL, 16);
            klfs_code_verification_path(program, path, sizeof(path));
            if (vfs_stat(VFS_SD, path, NULL, NULL) == 0 && vfs_delete(VFS_SD, path))
                FAIL("%s could not be deleted (%s).", path, vfs_last_error());
            old_codeinfo_path(program, path, sizeof(path));
            if (vfs_stat(VFS_SD, path, NULL, NULL) == 0) vfs_delete(VFS_SD, path);
        }
    }
#undef FAIL
    return ok;
}

bool home_remove(uint64_t app, char *err, size_t errn) {
    char path[96];
    ini_path(app, path, sizeof(path));
    char *t = read_text(VFS_SD, path, 64 * 1024);
    if (!t) {
        snprintf(err, errn, "SeedSwap did not install %016llx, so it does not remove it.", (unsigned long long)app);
        return false;
    }
    if (home_sd_open()) {
        snprintf(err, errn, "The console's title storage cannot be opened (%s).", home_last_error());
        free(t);
        return false;
    }
    bool ok = undo(app, t, true, err, errn);
    if (ok && home_control_invalidate(app)) {}   // the entry is gone; a stale name cache does no harm
    home_sd_close();
    free(t);
    if (ok && vfs_delete(VFS_SD, path)) {
        snprintf(err, errn, "%s could not be deleted (%s).", path, vfs_last_error());
        return false;
    }
    if (ok) app_log("HOME: removed %016llx", (unsigned long long)app);
    return ok;
}

// ---- installing

// The header as it goes on the SD card: a title key moves into the key area (standard crypto), the
// cartridge mark is cleared. 1 = changed, 0 = as in the dump, -1 = error.
static int fix_header(const Nca *n, uint8_t h[0xc00], char *err, size_t errn) {
    int changed = 0;
    static const uint8_t zero[16];
    if (memcmp(h + 0x230, zero, 16)) {
        char name[48];
        snprintf(name, sizeof(name), "key_area_key_application_%02x", generation(h));
        uint8_t kak[16], area[0x40] = {0};
        if (!keys_get(n->pkg->keys, name, kak, 16)) {
            snprintf(err, errn, "prod.keys has no %s, which this game needs.", name);
            return -1;
        }
        memcpy(area + 0x20, n->key, 16);
        aes128_ecb_encrypt(kak, area, h + 0x300, sizeof(area));
        memset(kak, 0, sizeof(kak));
        memset(area, 0, sizeof(area));
        h[0x207] = 0;
        memset(h + 0x230, 0, 16);
        changed = 1;
    }
    if (h[0x204] == 1) {
        h[0x204] = 0;
        changed = 1;
    }
    return changed;
}

// ---- the control data of games on HOME
// Started from HOME, a game syncs its BCAT data (Nintendo's data delivery) before it loads; where the service
// can't be reached that waits for a time-out (Odyssey: 74 s on the logo). A hosted game runs as its host, which
// has no BCAT, and never waits. So the installed control data says the game has none: control.nacp's delivery
// cache storage size (0x30a0) and passphrase (0x3100, 0x41 bytes) are zeroed.
// Some dumps carry control data their repacker made up (NSP Box: "original control not preserved"), with every
// save size 0. From HOME such a game asks for its save (EnsureSaveData), none is made, and its save mount fails
// with 2002-1002 (Bananza: "closed because an error occurred" 2 s in). A hosted game uses its host's save, so the
// host route never shows it. So control data with no save of any kind gets an account save of 256 MiB with a
// 128 MiB journal (more than Pokopia's 198 + 99 MiB, in which hosted Bananza runs), and temporary storage of
// 128 MiB when it has none: Ocarina of Time (.nup, control data made up by nupkg.c) mounts temporary storage
// (nn::fs::MountTemporaryStorage) 2 s in and closed with 2002-1002 while its size was 0 (erptdump, 2026-11-30).
// Temporary storage exists only while the game runs, so a game that never mounts it loses nothing.
// Such control data also names the game after its folder in every language, with no publisher; HOME then shows
// "DonkeyKongBananza". Those names get spaces between their words (pkg_name_words): "Donkey Kong Bananza".
// It also leaves video capture (0x3035) at 0, "off": holding the capture button then saves no clip (Switch 1 games
// clip fine, user 2026-11-30; the console's error reports of 2026-11-28 say AcpVideoCapture 0 for Bananza from HOME,
// 2 for Pokopia). Made-up control data with 0 there gets 2, "on", as most games have it.
// The RomFS hash tree, the section's master hash and the header's section hash follow. The changed blocks go into
// the copied bytes as XOR deltas: the section is AES-CTR (or plain), so stored ^ old ^ new is the new stored data.
#define MAX_DELTAS 16
#define NACP_VIDEO_CAPTURE 0x3035  // 0 off, 1 the game turns it on, 2 on
#define NACP_SAVE_USER 0x3080      // account save size, then its journal size
#define NACP_SAVE_DEVICE 0x3090    // device save size, then its journal size
#define NACP_BCAT_SIZE 0x30a0
#define NACP_BCAT_PASS 0x3100
#define NACP_BCAT_PASS_LEN 0x41
#define NACP_SAVE_USER_MAX 0x3148
#define NACP_TEMP_SIZE 0x3168      // temporary storage size
#define NACP_CACHE_SIZE 0x3170
#define MADE_UP_SAVE (256ull << 20)
#define MADE_UP_JOURNAL (128ull << 20)
#define MADE_UP_TEMP (128ull << 20)
#define CONTROL_NO_BCAT 1
#define CONTROL_SAVE 2
#define CONTROL_NAME 4
#define CONTROL_CLIPS 8

typedef struct {
    uint64_t off;   // in the NCA
    size_t len;
    uint8_t *x;     // old ^ new
} Delta;

typedef struct {
    Delta d[MAX_DELTAS];
    int count;
} Deltas;

static void deltas_free(Deltas *ds) {
    for (int i = 0; i < ds->count; i++) free(ds->d[i].x);
    ds->count = 0;
}

static bool delta_add(Deltas *ds, uint64_t off, const uint8_t *old, const uint8_t *new_, size_t len) {
    if (ds->count >= MAX_DELTAS) return false;
    uint8_t *x = malloc(len);
    if (!x) return false;
    for (size_t i = 0; i < len; i++) x[i] = old[i] ^ new_[i];
    ds->d[ds->count].off = off;
    ds->d[ds->count].len = len;
    ds->d[ds->count].x = x;
    ds->count++;
    return true;
}

static void deltas_apply(const Deltas *ds, uint64_t off, uint8_t *buf, size_t len) {
    for (int i = 0; i < ds->count; i++) {
        const Delta *d = &ds->d[i];
        uint64_t a = d->off > off ? d->off : off;
        uint64_t b = d->off + d->len < off + len ? d->off + d->len : off + len;
        for (uint64_t p = a; p < b; p++) buf[p - off] ^= d->x[p - d->off];
    }
}

// The hash of one block as the tree stores it: a short last block hashed zero-padded or as it is, whichever
// the stored hash of the old block says (-1: the old block matches neither).
static int block_mode(const uint8_t *piece, size_t len, size_t bs, const uint8_t want[32]) {
    uint8_t got[32];
    fsha256(piece, len, got);
    if (!memcmp(got, want, 32)) return 0;
    if (len == bs) return -1;
    FastSha256 c;
    static const uint8_t zero[256];
    fsha256_init(&c);
    fsha256_update(&c, piece, len);
    for (size_t left = bs - len; left;) {
        size_t k = left < sizeof(zero) ? left : sizeof(zero);
        fsha256_update(&c, zero, k);
        left -= k;
    }
    fsha256_final(&c, got);
    return memcmp(got, want, 32) ? -1 : 1;
}

static void block_hash(const uint8_t *piece, size_t len, size_t bs, int mode, uint8_t out[32]) {
    if (!mode) {
        fsha256(piece, len, out);
        return;
    }
    FastSha256 c;
    static const uint8_t zero[256];
    fsha256_init(&c);
    fsha256_update(&c, piece, len);
    for (size_t left = bs - len; left;) {
        size_t k = left < sizeof(zero) ? left : sizeof(zero);
        fsha256_update(&c, zero, k);
        left -= k;
    }
    fsha256_final(&c, out);
}

// Control data's section 0: a RomFS under a hash tree, with its levels (the data level last). False for a layout
// this does not handle.
typedef struct {
    NcaSection s;
    int levels;
    uint64_t off[6], size[6], bs[6];
} Tree;

static bool tree_open(Nca *n, Tree *t) {
    NcaSection *s = &t->s;
    if (!nca_section(n, 0, 0, s) || s->sparse || (s->encryption != 1 && s->encryption != 3) || memcmp(s->fs + 8, "IVFC", 4))
        return false;
    uint32_t layers = rd32(s->fs + 0x14);
    if (rd32(s->fs + 0x10) != 0x20 || layers < 2 || layers > 7) return false;
    t->levels = (int)layers - 1;
    for (int i = 0; i < t->levels; i++) {
        const uint8_t *l = s->fs + 0x18 + 0x18 * i;
        uint32_t log2 = rd32(l + 0x10);
        t->off[i] = rd64(l);
        t->size[i] = rd64(l + 8);
        if (log2 < 9 || log2 > 24 || !t->size[i] || t->off[i] + t->size[i] > s->end - s->start) return false;
        t->bs[i] = (uint64_t)1 << log2;
    }
    return t->size[t->levels - 1] <= 64u * 1024 * 1024;
}

// The RomFS image (the data level), malloc'd; NULL when it can't be read.
static uint8_t *tree_data(Nca *n, const Tree *t) {
    int d = t->levels - 1;
    uint8_t *img = malloc((size_t)t->size[d]);
    if (img && !nca_section_read(n, &t->s, t->off[d], img, (size_t)t->size[d])) {
        free(img);
        return NULL;
    }
    return img;
}

// What a control.nacp (at least 0x4000 bytes) needs: CONTROL_NO_BCAT | CONTROL_SAVE | CONTROL_NAME | CONTROL_CLIPS
// (BCAT taken out, an account save given, made-up names spaced, clips allowed). name gets the new name when it
// has none yet (at least 0x200 bytes).
static int nacp_what(const uint8_t *nacp, char *name) {
    static const uint8_t zero[NACP_BCAT_PASS_LEN];
    int what = 0;
    if (rd64(nacp + NACP_BCAT_SIZE) || memcmp(nacp + NACP_BCAT_PASS, zero, NACP_BCAT_PASS_LEN)) what |= CONTROL_NO_BCAT;
    if (!rd64(nacp + NACP_SAVE_USER) && !rd64(nacp + NACP_SAVE_USER + 8) && !rd64(nacp + NACP_SAVE_DEVICE) &&
        !rd64(nacp + NACP_SAVE_USER_MAX) && !rd64(nacp + NACP_CACHE_SIZE))
        what |= CONTROL_SAVE;
    bool named = pkg_name_made_up(nacp);
    if ((what & CONTROL_SAVE || named) && !nacp[NACP_VIDEO_CAPTURE]) what |= CONTROL_CLIPS;
    if (named) {
        for (int i = 0; i < 16; i++) {
            char words[0x200];
            const char *e = (const char *)nacp + i * 0x300;
            pkg_name_words(e, 0x200, words, sizeof(words));
            if (words[0] && strncmp(words, e, 0x200)) {
                what |= CONTROL_NAME;
                if (!name[0]) memcpy(name, words, sizeof(words));
            }
        }
    }
    return what;
}

// Makes those changes in c, the NACP (only the bytes they touch need be there).
static void nacp_apply(uint8_t *c, int what) {
    if (what & CONTROL_NO_BCAT) {
        wr64(c + NACP_BCAT_SIZE, 0);
        memset(c + NACP_BCAT_PASS, 0, NACP_BCAT_PASS_LEN);
    }
    if (what & CONTROL_SAVE) {
        wr64(c + NACP_SAVE_USER, MADE_UP_SAVE);
        wr64(c + NACP_SAVE_USER + 8, MADE_UP_JOURNAL);
        if (!rd64(c + NACP_TEMP_SIZE)) wr64(c + NACP_TEMP_SIZE, MADE_UP_TEMP);
    }
    if (what & CONTROL_CLIPS) c[NACP_VIDEO_CAPTURE] = 2;
    if (what & CONTROL_NAME) {
        for (int i = 0; i < 16; i++) {
            char words[0x200];
            pkg_name_words((const char *)c + i * 0x300, 0x200, words, sizeof(words));
            if (!words[0]) continue;
            memset(c + i * 0x300, 0, 0x200);
            memcpy(c + i * 0x300, words, strlen(words));
        }
    }
}

// nacp_what's changes made in place, as deltas and the section's new master hash in h. Returns what they change;
// 0: nothing to change, or a layout this does not handle (the NCA is then copied as it is).
static int control_fix(Nca *n, uint8_t h[0xc00], Deltas *ds, char *name) {
    Tree t;
    if (!tree_open(n, &t)) return 0;
    NcaSection s = t.s;
    int data = t.levels - 1;
    const uint64_t *off = t.off, *size = t.size, *bs = t.bs;
    uint8_t *img = tree_data(n, &t);
    if (!img) return 0;
    size_t nacp_len = 0;
    const uint8_t *nacp = pkg_romfs_file(img, (size_t)size[data], "control.nacp", &nacp_len);
    int what = nacp && nacp_len >= 0x4000 ? nacp_what(nacp, name) : 0;
    if (!what) {
        free(img);
        return 0;
    }
    uint64_t at = (uint64_t)(nacp - img);
    uint64_t lo = at + (what & CONTROL_NAME ? 0 : what & CONTROL_CLIPS ? NACP_VIDEO_CAPTURE : NACP_SAVE_USER);
    uint64_t hi = at + (what & CONTROL_SAVE ? NACP_TEMP_SIZE + 8 : NACP_BCAT_PASS + NACP_BCAT_PASS_LEN);
    // level by level from the data up: the changed block range [b0, b1] of level i, old and new
    uint64_t b0 = lo / bs[data], b1 = (hi - 1) / bs[data];
    uint64_t start = b0 * bs[data], end = (b1 + 1) * bs[data] < size[data] ? (b1 + 1) * bs[data] : size[data];
    uint8_t *old = malloc((size_t)(end - start)), *cur = malloc((size_t)(end - start));
    bool ok = old && cur;
    if (ok) {
        memcpy(old, img + start, (size_t)(end - start));
        memcpy(cur, old, (size_t)(end - start));
        nacp_apply(cur + (at - start), what);   // control.nacp in cur (only [lo, hi) of it is inside)
    }
    free(img);
    uint8_t *fs = h + 0x400 + 0x200 * s.index;
    for (int i = data; ok; i--) {
        ok = delta_add(ds, s.start + off[i] + start, old, cur, (size_t)(end - start));
        if (!ok) break;
        // the parent's bytes that hold this range's hashes
        uint64_t hs = b0 * 32, he = (b1 + 1) * 32;
        uint8_t *pold = NULL, *pcur = NULL;
        uint64_t pstart = 0, pend = 0;
        if (i == 0) {
            if (b0 != 0 || b1 != 0) { ok = false; break; }
            pold = malloc(32);
            pcur = malloc(32);
            ok = pold && pcur;
            if (ok) memcpy(pold, fs + 0xc8, 32);
        } else {
            uint64_t pb0 = hs / bs[i - 1], pb1 = (he - 1) / bs[i - 1];
            pstart = pb0 * bs[i - 1];
            pend = (pb1 + 1) * bs[i - 1] < size[i - 1] ? (pb1 + 1) * bs[i - 1] : size[i - 1];
            ok = he <= size[i - 1] && (pold = malloc((size_t)(pend - pstart))) && (pcur = malloc((size_t)(pend - pstart))) &&
                 nca_section_read(n, &s, off[i - 1] + pstart, pold, (size_t)(pend - pstart));
        }
        if (ok) memcpy(pcur, pold, i == 0 ? 32 : (size_t)(pend - pstart));
        for (uint64_t b = b0; ok && b <= b1; b++) {
            uint64_t ps = b * bs[i] - start, pl = (b + 1) * bs[i] < size[i] ? bs[i] : size[i] - b * bs[i];
            uint8_t *slot_old = pold + (i == 0 ? 0 : b * 32 - pstart), *slot_new = pcur + (i == 0 ? 0 : b * 32 - pstart);
            int mode = block_mode(old + ps, (size_t)pl, (size_t)bs[i], slot_old);
            ok = mode >= 0;
            if (ok) block_hash(cur + ps, (size_t)pl, (size_t)bs[i], mode, slot_new);
        }
        free(old);
        free(cur);
        old = pold;
        cur = pcur;
        if (!ok) break;
        if (i == 0) {
            memcpy(fs + 0xc8, cur, 32);
            fsha256(fs, 0x200, h + 0x280 + 0x20 * s.index);
            break;
        }
        b0 = hs / bs[i - 1];
        b1 = (he - 1) / bs[i - 1];
        start = pstart;
        end = pend;
    }
    free(old);
    free(cur);
    if (!ok) {
        deltas_free(ds);
        app_log("HOME: %s: control data left as dumped (its hash tree is not as expected)", n->e->name);
        return 0;
    }
    return what;
}

#define CONTROL_FILES 32

// The control data made again in clear (nupkg_control_nca) with icon as each of its icon_<language>.dat, and its
// control.nacp changed as control_fix changes it (*what, name). NULL with why when it can't be: the dump's control
// data is used then.
static uint8_t *control_icon(Nca *n, const uint8_t *icon, size_t icon_n, size_t *size, int *what, char *name, char *why,
                             size_t whyn) {
    *what = 0;
    Tree t;
    if (!tree_open(n, &t)) {
        snprintf(why, whyn, "its control data is laid out in a way SeedSwap doesn't rebuild");
        return NULL;
    }
    size_t img_n = (size_t)t.size[t.levels - 1];
    uint8_t *img = tree_data(n, &t), *nacp = NULL, *out = NULL;
    StagePfsFile f[CONTROL_FILES];
    char names[CONTROL_FILES][64];
    int count = 0, icons = 0;
    uint64_t fmo = 0, fms = 0, fdo = 0;
    snprintf(why, whyn, "its control data can't be read");
    if (!img || img_n < 0x50 || rd64(img) != 0x50) goto done;
    fmo = rd64(img + 0x38);
    fms = rd64(img + 0x40);
    fdo = rd64(img + 0x48);
    if (fmo > img_n || fms > img_n - fmo || fdo > img_n) goto done;
    for (uint64_t pos = 0; pos + 0x20 <= fms;) {
        const uint8_t *m = img + fmo + pos;
        uint64_t at = rd64(m + 8), sz = rd64(m + 16);
        uint32_t nlen = rd32(m + 0x1c);
        if (nlen > fms - pos - 0x20 || at > img_n - fdo || sz > img_n - fdo - at) goto done;
        if (rd32(m) != 0 || nlen >= sizeof(names[0]) || count == CONTROL_FILES) {
            snprintf(why, whyn, "its control data holds files SeedSwap doesn't rebuild");
            goto done;
        }
        memcpy(names[count], m + 0x20, nlen);
        names[count][nlen] = 0;
        const char *fn = names[count];
        const uint8_t *data = img + fdo + at;
        size_t len = (size_t)sz;
        if (!strcmp(fn, "control.nacp") && !nacp) {
            if (len < 0x4000 || !(nacp = malloc(len))) goto done;
            memcpy(nacp, data, len);
            *what = nacp_what(nacp, name);
            nacp_apply(nacp, *what);
            data = nacp;
        } else if (nlen > 9 && !strncmp(fn, "icon_", 5) && !strcmp(fn + nlen - 4, ".dat")) {
            data = icon;
            len = icon_n;
            icons++;
        }
        f[count++] = (StagePfsFile){fn, data, len};
        pos += 0x20 + ((nlen + 3) & ~3u);
    }
    if (!nacp || !icons) {
        snprintf(why, whyn, "its control data has no %s", nacp ? "icon" : "control.nacp");
        goto done;
    }
    if (!nupkg_control_nca(f, count, rd64(n->header + 0x210), &out, size)) snprintf(why, whyn, "not enough memory");
done:
    free(nacp);
    free(img);
    if (!out) *what = 0;
    return out;
}

// ---- Switch 2 games stored in clear: a Switch 2 host's signature
// Loader starts a program only when the code data FS gives it (a PSS signature from 0, the header's hash at
// 0x180, flag 1 at 0x1a0) verifies under the key in the ACID of the program's main.npdm, and that ACID must be
// Nintendo's. A Switch 2 game dumped in clear has neither for this console: its header was never signed with
// the key its NPDM names. A Switch 2 host SeedSwap knows has both (its NPDM and code data, captured when it
// started; hosts.c), and a Switch 2 game ACID allows the whole 0x04 application range. So the installed game's
// main.npdm gets the host's ACID, keeping its own process fields (META, ACI0: program ID, saves, services),
// and the loader hands Loader the host's code data for it (codeinfo/<id>.bin). The game's ACI0 must lie inside
// the host's ACID (stage_policy). When the host's ACID is larger, donor_npdm rebuilds the NPDM with the host's
// ACID and the game's ACI0 packed after it; stage_image leaves STAGE_NPDM_PAD bytes after main.npdm for that.

static bool hex_id(const char *s, uint64_t *id) {
    uint64_t v = 0;
    for (int i = 0; i < 16; i++) {
        int d = nib(s[i]);
        if (d < 0) return false;
        v = v << 4 | (uint64_t)d;
    }
    if (s[16]) return false;
    *id = v;
    return true;
}

// A file in a Program NCA's ExeFS: its section, where its bytes are in that section and its size.
// room (optional): the bytes from `at` to the next file, or to the section's data end.
// size_at (optional): where the PFS0 entry's size field is.
static bool exefs_file(Nca *n, NcaSection *s, const char *name, uint64_t *at, uint64_t *size,
                       uint64_t *room, uint64_t *size_at) {
    if (!nca_section(n, 1, 0, s) || s->sparse || (s->encryption != 1 && s->encryption != 3) || s->hash_type != 2)
        return false;
    uint64_t pfs_off = rd64(s->fs + 0x40), pfs_size = rd64(s->fs + 0x48);
    uint8_t h[16];
    if (pfs_size < 16 || pfs_off + pfs_size > s->end - s->start || !nca_section_read(n, s, pfs_off, h, 16) ||
        memcmp(h, "PFS0", 4))
        return false;
    uint32_t count = rd32(h + 4), strs = rd32(h + 8);
    size_t tab = 24 * (size_t)count + strs;
    if (!count || count > 64 || tab > 0x10000 || 16 + tab > pfs_size) return false;
    uint8_t *t = malloc(tab);
    bool ok = t && nca_section_read(n, s, pfs_off + 16, t, tab), found = false;
    uint32_t target = 0;
    uint64_t data_off = pfs_off + 16 + tab, data_end = pfs_off + pfs_size;
    for (uint32_t i = 0; ok && i < count; i++) {
        const uint8_t *e = t + 24 * i;
        uint32_t no = rd32(e + 16);
        const char *nm = (const char *)t + 24 * (size_t)count + no;
        uint64_t off = rd64(e), sz = rd64(e + 8);
        if (no >= strs || !memchr(nm, 0, strs - no) || off > pfs_size - 16 - tab ||
            sz > pfs_size - 16 - tab - off) {
            ok = false;
            break;
        }
        if (strcmp(nm, name)) continue;
        *at = data_off + off;
        *size = sz;
        target = i;
        found = true;
    }
    if (ok && found && room) {
        uint64_t next = data_end;
        for (uint32_t i = 0; i < count; i++) {
            uint64_t abs = data_off + rd64(t + 24 * i);
            if (abs > *at && abs < next) next = abs;
        }
        *room = next > *at ? next - *at : 0;
    }
    if (ok && found && size_at) *size_at = pfs_off + 16 + 24 * (uint64_t)target + 8;
    free(t);
    return ok && found;
}

// room (optional): the bytes main.npdm may grow to.
static bool exefs_npdm(Nca *n, uint8_t **out, size_t *size, uint64_t *room) {
    NcaSection s;
    uint64_t at, sz;
    if (!exefs_file(n, &s, "main.npdm", &at, &sz, room, NULL) || sz < 0x80 || sz > 0x4000) return false;
    uint8_t *b = malloc((size_t)sz);
    if (!b || !nca_section_read(n, &s, at, b, (size_t)sz) || memcmp(b, "META", 4)) {
        free(b);
        return false;
    }
    *out = b;
    *size = (size_t)sz;
    return true;
}

// The ACID's place in an NPDM (META 0x78/0x7c), when it lies inside.
static bool acid_range(const uint8_t *npdm, size_t n, uint32_t *off, uint32_t *size) {
    if (n < 0x80) return false;
    *off = rd32(npdm + 0x78);
    *size = rd32(npdm + 0x7c);
    return *off >= 0x80 && *size && (uint64_t)*off + *size <= n;
}

// The ACI0's three sections packed tightly (4-byte aligned), so a larger host ACID still fits in the NPDM.
static uint32_t aci_pack(const uint8_t *aci, uint32_t n, uint8_t *out, uint32_t outn) {
    if (n < 0x40 || outn < 0x40 || memcmp(aci, "ACI0", 4)) return 0;
    uint32_t fo = rd32(aci + 0x20), fs = rd32(aci + 0x24);
    uint32_t so = rd32(aci + 0x28), ss = rd32(aci + 0x2c);
    uint32_t ko = rd32(aci + 0x30), ks = rd32(aci + 0x34);
    if ((uint64_t)fo + fs > n || (uint64_t)so + ss > n || (uint64_t)ko + ks > n) return 0;
    uint32_t o = 0x40;
    uint32_t nf = o;
    o = (o + fs + 3) & ~3u;
    uint32_t ns = o;
    o = (o + ss + 3) & ~3u;
    uint32_t nk = o;
    o = (o + ks + 3) & ~3u;
    if (o > outn) return 0;
    memset(out, 0, o);
    memcpy(out, aci, 0x40);
    if (fs) memcpy(out + nf, aci + fo, fs);
    if (ss) memcpy(out + ns, aci + so, ss);
    if (ks) memcpy(out + nk, aci + ko, ks);
    wr32(out + 0x20, nf);
    wr32(out + 0x24, fs);
    wr32(out + 0x28, ns);
    wr32(out + 0x2c, ss);
    wr32(out + 0x30, nk);
    wr32(out + 0x34, ks);
    return o;
}

// A Switch 2 host SeedSwap knows whose signed ACID covers the game's NPDM: one with an ACID of the same size first,
// else a larger one when main.npdm has room to grow (room: donor_npdm moves the game's ACI0 after it). False with
// a sentence in why.
static bool find_donor(const uint8_t *game, size_t gn, uint64_t room, Donor *d, char *why, size_t whyn) {
    memset(d, 0, sizeof(*d));
    VfsEntry *ents = NULL;
    int count = 0, seen = 0;
    uint32_t goff, gsize;
    if (!acid_range(game, gn, &goff, &gsize)) {
        snprintf(why, whyn, "The game's main.npdm is damaged.");
        return false;
    }
    if (vfs_list(VFS_SD, HOSTS_DIR, &ents, &count) != 0) count = 0;
    uint64_t aci_size = rd32(game + 0x74);
    for (int k = 0; k < 2 * count && !d->npdm; k++) {
        int i = k % count;
        bool same = k < count;
        uint64_t id;
        if (!ents[i].is_dir || !hex_id(ents[i].name, &id) || (id >> 56) != 0x04) continue;
        char p[160], w[200] = "";
        uint8_t *npdm = NULL, *info = NULL;
        size_t n = 0, in = 0;
        uint32_t off, size;
        snprintf(p, sizeof(p), "%s/%s/main.npdm", HOSTS_DIR, ents[i].name);
        bool ok = read_blob(VFS_SD, p, 0x4000, (void **)&npdm, &n);
        snprintf(p, sizeof(p), "%s/%s/codeinfo.bin", HOSTS_DIR, ents[i].name);
        ok = ok && read_blob(VFS_SD, p, 0x1000, (void **)&info, &in) && in == 0x1a4;
        if (ok && same) seen++;
        ok = ok && npdm_acid_key_bits(npdm, n) == 3072 && npdm_host_ok(npdm, n, id, info, in, w, sizeof(w)) &&
             acid_range(npdm, n, &off, &size) && off == goff &&
             (same ? size == gsize
                   : size > gsize && (((uint64_t)off + size + 3) & ~3ull) + aci_size <= room &&
                         (((uint64_t)off + size + 3) & ~3ull) + aci_size <= 0x4000u + STAGE_NPDM_PAD);
        if (ok) {
            PolicyLine pol[12];
            int np = stage_policy(game, gn, npdm, n, 0, ents[i].name, pol, 12);
            for (int k = 0; k < np; k++)
                if (pol[k].level == POLICY_BLOCKER || strstr(pol[k].text, "could not be read")) ok = false;
        }
        if (ok) {
            d->id = id;
            d->npdm = npdm;
            d->n = n;
            memcpy(d->info, info, sizeof(d->info));
            npdm = NULL;
            snprintf(d->name, sizeof(d->name), "%s", ents[i].name);
            snprintf(p, sizeof(p), "%s/%s/host.ini", HOSTS_DIR, ents[i].name);
            char *ini = read_text(VFS_SD, p, 4096), *nm = ini ? strstr(ini, "name=") : NULL;
            if (nm && (nm == ini || nm[-1] == '\n')) {
                nm += 5;
                size_t k = strcspn(nm, "\r\n");
                if (k >= sizeof(d->name)) k = sizeof(d->name) - 1;
                if (k) snprintf(d->name, sizeof(d->name), "%.*s", (int)k, nm);
            }
            free(ini);
        }
        free(npdm);
        free(info);
    }
    free(ents);
    if (d->npdm) return true;
    snprintf(why, whyn, seen ? "None of the Switch 2 hosts SeedSwap knows can sign for this game."
                             : "A Switch 2 game from a dump needs a Switch 2 host to start from HOME. Add one in Hosts (-). "
                               "If SeedSwap still can't read it, turn on signature patches by adding a Switch 1 game to "
                               "HOME, start the host once and try again.");
    return false;
}

// The game's main.npdm with the donor's ACID, in the installed NCA: the changed bytes go in as a delta, then
// the ExeFS hash table entries of their blocks, the section's master hash and the header's hash of the section
// header. When the donor ACID is larger, the NPDM grows into the room stage_image left after main.npdm: the
// game's ACI0 is packed tightly after the ACID and the PFS0 entry's size is updated.
// 1 = done, 0 = it is the donor's already, -1 = error (err).
static int donor_npdm(Nca *n, uint8_t h[0xc00], Deltas *ds, const Donor *d, char *err, size_t errn) {
    NcaSection s;
    uint64_t at, size, room = 0, size_at = 0;
    uint32_t off, len, doff, dlen;
    const char *layout = "The game's code section is laid out in a way SeedSwap can't change.";
    if (!exefs_file(n, &s, "main.npdm", &at, &size, &room, &size_at) || size < 0x80 || size > 0x4000) {
        snprintf(err, errn, "%s", layout);
        return -1;
    }
    uint8_t *old = malloc((size_t)size), *cur = NULL, *old_slot = NULL, *ht = NULL, *nt = NULL, *piece = NULL;
    int r = -1;
    if (!old || !nca_section_read(n, &s, at, old, (size_t)size) || memcmp(old, "META", 4) ||
        !acid_range(old, (size_t)size, &off, &len) || !acid_range(d->npdm, d->n, &doff, &dlen) ||
        off != doff || dlen < len) {
        snprintf(err, errn, "%s", layout);
        goto done;
    }
    uint32_t new_size = (uint32_t)size;
    if (dlen == len) {
        cur = malloc((size_t)size);
        if (!cur) {
            snprintf(err, errn, "Not enough memory.");
            goto done;
        }
        memcpy(cur, old, (size_t)size);
        memcpy(cur + off, d->npdm + off, len);
        // The META header goes with the ACID: the host's, with the game's process fields (as the host route starts
        // games) and the game's own ACI0 and ACID places. Switch 2 games set META 0x13 (Bananza 3, Pokopia 4; 0 in
        // every system module), which an ACID from another game may need to match.
        uint8_t *meta = NULL;
        if (!npdm_for_game(d->npdm, d->n, old, (size_t)size, &meta)) {
            snprintf(err, errn, "Not enough memory.");
            goto done;
        }
        memcpy(cur, meta, 0x70);
        free(meta);
        // The game's own ACI0 stays, but its kernel version and the like must match the new ACID (npdm_fit_acid)
        char fit[200];
        int fitted = npdm_fit_acid(cur, (size_t)size, fit, sizeof(fit));
        if (fitted < 0) {
            snprintf(err, errn, "%s", layout);
            goto done;
        }
        if (fitted) app_log("HOME: main.npdm made to fit %s's signature: %s", d->name, fit);
        if (!memcmp(cur, old, (size_t)size)) {
            r = 0;
            goto done;
        }
        old_slot = old;
    } else {
        // The host's ACID is larger: pack the game's ACI0 after it. The META header is the host's, with the game's
        // process fields and the new ACI0 and ACID places.
        uint32_t aci = rd32(old + 0x70), aci_size = rd32(old + 0x74);
        if (aci < 0x40 || (uint64_t)aci + aci_size > size || memcmp(old + aci, "ACI0", 4)) {
            snprintf(err, errn, "%s", layout);
            goto done;
        }
        uint8_t *aci_packed = malloc(aci_size ? (size_t)aci_size : 1);
        if (!aci_packed) {
            snprintf(err, errn, "Not enough memory.");
            goto done;
        }
        uint32_t aci_new = aci_pack(old + aci, aci_size, aci_packed, aci_size);
        if (!aci_new) {
            free(aci_packed);
            snprintf(err, errn, "%s", layout);
            goto done;
        }
        uint32_t aci_off = (off + dlen + 0xfu) & ~0xfu;
        new_size = aci_off + aci_new;
        if ((uint64_t)new_size > room) {
            aci_off = (off + dlen + 3u) & ~3u;
            new_size = aci_off + aci_new;
        }
        if ((uint64_t)new_size > room || new_size > 0x4000u + STAGE_NPDM_PAD) {
            free(aci_packed);
            snprintf(err, errn, "The game's main.npdm has no room for %s's larger signature (%u bytes needed, %llu "
                     "available).", d->name, (unsigned)new_size, (unsigned long long)room);
            goto done;
        }
        cur = calloc(1, new_size);
        if (!cur) {
            free(aci_packed);
            snprintf(err, errn, "Not enough memory.");
            goto done;
        }
        uint8_t *meta = NULL;
        if (!npdm_for_game(d->npdm, d->n, old, (size_t)size, &meta)) {
            free(aci_packed);
            snprintf(err, errn, "Not enough memory.");
            goto done;
        }
        memcpy(cur, meta, 0x70);
        free(meta);
        wr32(cur + 0x70, aci_off);
        wr32(cur + 0x74, aci_new);
        wr32(cur + 0x78, off);
        wr32(cur + 0x7c, dlen);
        memcpy(cur + off, d->npdm + doff, dlen);
        memcpy(cur + aci_off, aci_packed, aci_new);
        free(aci_packed);
        char fit[200];
        int fitted = npdm_fit_acid(cur, (size_t)new_size, fit, sizeof(fit));
        if (fitted < 0) {
            snprintf(err, errn, "%s", layout);
            goto done;
        }
        if (fitted) app_log("HOME: main.npdm made to fit %s's signature: %s", d->name, fit);
        old_slot = malloc((size_t)new_size);
        if (!old_slot || !nca_section_read(n, &s, at, old_slot, (size_t)new_size)) {
            snprintf(err, errn, "The game's code section can't be read.");
            goto done;
        }
    }
    uint8_t *fs = h + 0x400 + 0x200 * s.index;
    uint32_t bs = rd32(fs + 0x28), layers = rd32(fs + 0x2c);
    uint64_t ht_off = rd64(fs + 0x30), ht_size = rd64(fs + 0x38), pfs_off = rd64(fs + 0x40), pfs_size = rd64(fs + 0x48);
    uint64_t blocks = bs ? (pfs_size + bs - 1) / bs : 0;
    if (layers != 2 || bs < 0x200 || bs > (1u << 24) || (bs & (bs - 1)) || ht_size > (1u << 20) || ht_size < blocks * 32 ||
        ht_off + ht_size > s.end - s.start || at < pfs_off || at + new_size > pfs_off + pfs_size ||
        size_at < pfs_off || size_at + 8 > pfs_off + pfs_size) {
        snprintf(err, errn, "%s", layout);
        goto done;
    }
    ht = malloc((size_t)ht_size);
    nt = malloc((size_t)ht_size);
    piece = malloc(bs);
    uint8_t digest[32];
    if (!ht || !nt || !piece || !nca_section_read(n, &s, ht_off, ht, (size_t)ht_size)) {
        snprintf(err, errn, "The game's code section can't be read.");
        goto done;
    }
    fsha256(ht, (size_t)ht_size, digest);
    if (memcmp(digest, fs + 0x08, 32)) {
        snprintf(err, errn, "%s", layout);
        goto done;
    }
    memcpy(nt, ht, (size_t)ht_size);
    uint64_t b0 = (at - pfs_off) / bs, b1 = (at + new_size - 1 - pfs_off) / bs;
    bool size_changed = new_size != size;
    uint64_t pb = size_changed ? (size_at - pfs_off) / bs : 0;
    bool pb_in = size_changed && pb >= b0 && pb <= b1;
    for (uint64_t b = b0; b <= b1; b++) {
        size_t pl = (b + 1) * bs <= pfs_size ? bs : (size_t)(pfs_size - b * bs);
        if (!nca_section_read(n, &s, pfs_off + b * bs, piece, pl)) {
            snprintf(err, errn, "The game's code section can't be read.");
            goto done;
        }
        int mode = block_mode(piece, pl, bs, ht + 32 * b);
        if (mode < 0) {
            snprintf(err, errn, "The game's code section fails its own checksums.");
            goto done;
        }
        // this block's bytes of the new NPDM
        uint64_t bstart = pfs_off + b * bs, lo = at > bstart ? at : bstart;
        uint64_t hi = at + new_size < bstart + pl ? at + new_size : bstart + pl;
        if (lo < hi) memcpy(piece + (lo - bstart), cur + (lo - at), (size_t)(hi - lo));
        if (pb_in && b == pb) {
            if (size_at + 8 > bstart + pl) {
                snprintf(err, errn, "%s", layout);
                goto done;
            }
            wr64(piece + (size_at - bstart), new_size);
        }
        block_hash(piece, pl, bs, mode, nt + 32 * b);
    }
    if (size_changed && !pb_in) {
        size_t pl = (pb + 1) * bs <= pfs_size ? bs : (size_t)(pfs_size - pb * bs);
        if (!nca_section_read(n, &s, pfs_off + pb * bs, piece, pl)) {
            snprintf(err, errn, "The game's code section can't be read.");
            goto done;
        }
        int mode = block_mode(piece, pl, bs, ht + 32 * pb);
        if (mode < 0) {
            snprintf(err, errn, "The game's code section fails its own checksums.");
            goto done;
        }
        if (size_at + 8 > pfs_off + pb * bs + pl) {
            snprintf(err, errn, "%s", layout);
            goto done;
        }
        wr64(piece + (size_at - (pfs_off + pb * bs)), new_size);
        block_hash(piece, pl, bs, mode, nt + 32 * pb);
    }
    if (!delta_add(ds, s.start + at, old_slot, cur, (size_t)new_size) ||
        !delta_add(ds, s.start + ht_off + 32 * b0, ht + 32 * b0, nt + 32 * b0, (size_t)(32 * (b1 - b0 + 1))) ||
        (size_changed && !pb_in &&
         !delta_add(ds, s.start + ht_off + 32 * pb, ht + 32 * pb, nt + 32 * pb, 32))) {
        snprintf(err, errn, "Not enough memory.");
        goto done;
    }
    if (size_changed) {
        uint8_t o8[8], n8[8];
        wr64(o8, size);
        wr64(n8, new_size);
        if (!delta_add(ds, s.start + size_at, o8, n8, 8)) {
            snprintf(err, errn, "Not enough memory.");
            goto done;
        }
    }
    fsha256(nt, (size_t)ht_size, fs + 0x08);
    fsha256(fs, 0x200, h + 0x280 + 0x20 * s.index);
    r = 1;
done:
    if (old_slot && old_slot != old) free(old_slot);
    free(old);
    free(cur);
    free(ht);
    free(nt);
    free(piece);
    return r;
}

// Marks a program NCA's header for SeedSwap's plugin (sigcmd.h SIGCMD_CV_*): FS then hands Loader sig (0x100 or
// 0x180 bytes) and hash in place of the header's own second signature and hash. The signature goes where FS
// reads it: a 0x100-byte one in the second signature's place, a 0x180-byte one ending where that ends. The
// first signature, which FS's patched check no longer needs, makes room for the mark.
static void mark_header(uint8_t h[0xc00], const uint8_t *sig, uint32_t size, const uint8_t hash[32]) {
    uint32_t at = 0x200 - size;
    memmove(h + at, sig, size);
    memset(h, 0, at);
    memcpy(h, SIGCMD_CV_MAGIC, 8);
    wr32(h + SIGCMD_CV_PLACE, at);
    wr32(h + SIGCMD_CV_PLACE + 4, size);
    fsha256(h + 0x200, 0x200, h + SIGCMD_CV_BOUND);
    memcpy(h + SIGCMD_CV_HASH, hash, 32);
}

static int ph_write(void *placeholder, uint64_t off, const void *buf, size_t n) {
    return home_placeholder_write(placeholder, (int64_t)off, buf, n);
}

static bool install_item(Job *j, int index, ProgressFn cb, int64_t *done, bool *stopped, char *err, size_t errn) {
    Item *it = &j->items[index];
    Nca n;
    if (!nca_open(it->pkg, it->entry, &n, err, errn)) return false;
    uint8_t h[0xc00], enc[0xc00];
    memcpy(h, n.header, sizeof(h));
    int changed = fix_header(&n, h, err, errn);
    if (changed < 0) { nca_close(&n); return false; }
    Deltas ds = {0};
    char made_up_name[0x200] = "";
    int control = 0;
    uint8_t *built = NULL;
    size_t built_n = 0;
    if (h[0x205] == NCA_CONTROL && j->icon) {
        char why[160];
        if (!it->pkg->have_header_key) snprintf(why, sizeof(why), "prod.keys is needed for a new icon");
        else built = control_icon(&n, j->icon, j->icon_n, &built_n, &control, made_up_name, why, sizeof(why));
        if (built) {
            app_log("HOME: %s: control data made again with the chosen icon (%zu bytes)", n.e->name, j->icon_n);
            memcpy(h, built, sizeof(h));
            j->icon_used = true;
        } else {
            app_log("HOME: %s: the dump's icon kept: %s", n.e->name, why);
            j->icon_kept = true;
        }
    }
    if (h[0x205] == NCA_CONTROL && !built) control = control_fix(&n, h, &ds, made_up_name);
    if (control || built) changed = 1;
    if (control & CONTROL_NO_BCAT) app_log("HOME: %s: control data says the game has no BCAT", n.e->name);
    if (control & CONTROL_SAVE)
        app_log("HOME: %s: control data had no save sizes; account save 256 MiB, journal 128 MiB, temporary storage "
                "128 MiB", n.e->name);
    if (control & CONTROL_NAME) app_log("HOME: %s: made-up game name spaced: \"%s\"", n.e->name, made_up_name);
    if (control & CONTROL_CLIPS) app_log("HOME: %s: control data had video clips off; now on", n.e->name);
    bool signed_by_donor = false;
    if (it->plain && h[0x205] == NCA_PROGRAM && j->donor.npdm && (rd64(h + 0x210) >> 56) == 0x04) {
        int r = donor_npdm(&n, h, &ds, &j->donor, err, errn);
        if (r < 0) {
            deltas_free(&ds);
            nca_close(&n);
            return false;
        }
        signed_by_donor = true;
        if (r) app_log("HOME: %s: main.npdm carries %s's signed ACID", n.e->name, j->donor.name);
    }
    if (it->plain && h[0x205] == NCA_PROGRAM && j->info_count < MAX_CODEINFO) {
        CodeInfo *ci = &j->infos[j->info_count++];
        ci->program = rd64(h + 0x210);
        memset(ci->entry, 0, sizeof(ci->entry));
        fsha256(h + 0x200, 0x200, ci->entry);   // the hash FS computes for the header as installed
        if (signed_by_donor)
            memcpy(ci->entry + 0x20, j->donor.info, 0x1a4);   // the host's own code data, flag 1
        else
            fsha256(h + 0x200, 0x200, ci->entry + 0x20 + 0x180);
    }
    // What Loader checks the program with: the host's signature and header hash, or the dump's own header's
    // when SeedSwap changed the header. FS hands Loader the installed header's own, so the header is marked
    // when those differ (SeedSwap's plugin; the HEN of ouncebrew/kaihen#34 reads the code info file instead).
    if (h[0x205] == NCA_PROGRAM && (signed_by_donor || it->plain || changed)) {
        const uint8_t *sig = n.header + 0x100;
        uint32_t size = 0x100;
        uint8_t hash[32], now[32];
        if (signed_by_donor) {
            sig = j->donor.info;
            for (int k = 0x100; k < 0x180; k++)   // a 3072-bit key's signature fills 0x180 bytes
                if (j->donor.info[k]) size = 0x180;
            memcpy(hash, j->donor.info + 0x180, 32);
        } else {
            fsha256(n.header + 0x200, 0x200, hash);
        }
        fsha256(h + 0x200, 0x200, now);
        if (size != 0x100 || memcmp(hash, now, 32) || memcmp(sig, h + 0x100, 0x100)) {
            mark_header(h, sig, size, hash);
            app_log("HOME: %s: header marked for the plugin (%s signature, 0x%x bytes)", n.e->name,
                    signed_by_donor ? j->donor.name : "the dump's", size);
        }
    }
    if (it->plain) {
        changed = 1;
        aes128_xts_encrypt(it->pkg->header_key, 0, h, enc, sizeof(h));
    } else if (changed) {
        aes128_xts_encrypt(it->pkg->header_key, 0, h, enc, sizeof(h));
        if (h[0x205] == NCA_PROGRAM && j->info_count < MAX_CODEINFO) {
            // Loader checks the original header's second signature against the game's NPDM key, using the hash
            // FS gives it. FS now hashes the changed header; the loader swaps in the original block.
            CodeInfo *ci = &j->infos[j->info_count++];
            ci->program = rd64(h + 0x210);
            uint8_t *e = ci->entry;
            memset(e, 0, sizeof(ci->entry));
            fsha256(h + 0x200, 0x200, e);
            memcpy(e + 0x20, n.header + 0x100, 0x100);
            fsha256(n.header + 0x200, 0x200, e + 0x20 + 0x180);
            e[0x20 + 0x1a0] = 1;
        }
    }
    uint64_t total = built ? built_n : n.size;
    it->size = total;
    uint8_t ph[16];
    if (home_placeholder_create(it->id, ph, (int64_t)total)) {
        snprintf(err, errn, "No room for the game data could be made (%s).", home_last_error());
        free(built);
        deltas_free(&ds);
        nca_close(&n);
        return false;
    }
    // read (and changed) here, written into the placeholder by the writer thread meanwhile
    Wb *w = wb_start(ph_write, ph, home_last_error, CHUNK);
    bool ok = w != NULL;
    if (!ok) snprintf(err, errn, "Not enough memory.");
    char text[80];
    snprintf(text, sizeof(text), "Copying game data (%d of %d)", index + 1, j->item_count);
    uint64_t t0 = plat_ms();
    for (uint64_t off = 0; ok && off < total;) {
        size_t k = total - off < CHUNK ? (size_t)(total - off) : CHUNK;
        uint8_t *buf = wb_buf(w);
        if (built) {
            memcpy(buf, built + off, k);
        } else if (!nca_read_raw(&n, off, buf, k)) {
            snprintf(err, errn, "The dump could not be read (%s).", vfs_last_error());
            ok = false;
            break;
        }
        deltas_apply(&ds, off, buf, k);
        if (!off && changed) memcpy(buf, enc, k < sizeof(enc) ? k : sizeof(enc));
        if (!wb_put(w, off, k)) {
            snprintf(err, errn, "Writing the game data failed (%s).", wb_error(w));
            ok = false;
            break;
        }
        off += k;
        *done += (int64_t)k;
        if (cb && !cb(j->info.bytes ? (float)((double)*done / (double)j->info.bytes) : -1.0f, text)) {
            *stopped = true;
            snprintf(err, errn, "Stopped.");
            ok = false;
        }
    }
    if (ok && !wb_finish(w)) {
        snprintf(err, errn, "Writing the game data failed (%s).", wb_error(w));
        ok = false;
    }
    if (ok) {
        uint64_t ms = plat_ms() - t0;
        app_log("HOME: %s copied in %.1f s (%.0f MB/s), %s, waited %.1f s for the card", n.e->name, (double)ms / 1000,
                ms ? (double)total / 1e3 / (double)ms : 0.0, wb_threaded(w) ? "written behind" : "written in one thread",
                (double)wb_wait_ms(w) / 1000);
    }
    wb_free(w);   // the writer is done with the placeholder after this
    free(built);
    deltas_free(&ds);
    nca_close(&n);
    if (ok && home_content_register(it->id, ph)) {
        snprintf(err, errn, "The game data could not be registered (%s).", home_last_error());
        ok = false;
    }
    if (!ok) home_placeholder_delete(ph);
    return ok;
}

// Bytes of extended data a packaged content list carries after its content (meta) infos: an update's patch
// history, sized by its extended header (u32 at +0xc). 0 for other types.
static size_t extended_data_size(const uint8_t *c) {
    uint16_t ext = rd16(c + 0xe);
    return c[0xc] == META_PATCH && ext >= 0x10 ? rd32(c + 0x20 + 0xc) : 0;
}

// ncm's content meta, laid out as ncm's own converter does: header, the extended header as packaged, the Meta
// NCA's own info, the content infos (delta fragments left out: they are not installed), the content meta infos,
// then the extended data. The extended data must be there: the extended header gives its size, and the database
// entry is read by that size (an update without it failed with 2808-1226 "Unable to load data").
static uint8_t *meta_blob(const Job *j, const Meta *m, size_t *size) {
    const uint8_t *c = m->cnmt;
    uint16_t ext = rd16(c + 0xe), records = rd16(c + 0x10), metas = rd16(c + 0x12);
    size_t data_at = 0x20 + ext + 0x38 * (size_t)records + 0x10 * (size_t)metas, data = extended_data_size(c);
    if (data_at + data > m->cnmt_size) return NULL;
    int kept = 0;
    for (unsigned r = 0; r < records; r++) kept += c[0x20 + ext + 0x38 * r + 0x36] != 6;
    size_t n = 8 + ext + 0x18 * (size_t)(kept + 1) + 0x10 * (size_t)metas + data;
    uint8_t *b = calloc(1, n);
    if (!b) return NULL;
    wr16(b, ext);
    wr16(b + 2, (uint16_t)(kept + 1));
    wr16(b + 4, metas);
    b[6] = c[0x14];   // attributes
    // [17.0.0+] the platform: 0 Nx, 1 Ounce (Switch 2). Switch 2 dumps rebuilt from snapshots say 0 here too; a
    // Switch 2 title gets 1. Content attributes stay as dumped (Switch 2 containers 1, the meta NCA's own entry
    // then too). A Switch 2 game dumped in the Switch 1 format keeps 0: ns compares the platform with what FS
    // reports for the program (0 for attributes 0) and, as they differ, hands Loader the launch form that starts
    // it (console 2026-11-28; with attributes 1 on every content Loader refused it, 2009-0004). Loader then opens
    // the code with attributes 1, which the loader's NCA.Reader hook serves.
    bool s2 = (rd64(c) >> 56) == 0x04, s2_container = false;
    for (unsigned r = 0; r < records; r++) s2_container |= c[0x20 + ext + 0x38 * r + 0x20 + 0x15] != 0;
    b[7] = c[0xd] ? c[0xd] : s2 ? 1 : 0;
    memcpy(b + 8, c + 0x20, ext);
    uint8_t *info = b + 8 + ext;
    const Item *mi = &j->items[m->item];
    memcpy(info, mi->id, 16);
    wr32(info + 0x10, (uint32_t)mi->size);
    info[0x14] = (uint8_t)(mi->size >> 32);
    if (s2_container) info[0x15] = 1;
    info += 0x18;   // type (meta) and id offset stay 0
    for (unsigned r = 0; r < records; r++) {
        const uint8_t *rec = c + 0x20 + ext + 0x38 * r;
        if (rec[0x36] == 6) continue;
        memcpy(info, rec + 0x20, 0x18);
        for (int k = 0; k < j->item_count; k++)   // as installed: control data made again has another size
            if (!memcmp(j->items[k].id, rec + 0x20, 16)) {
                wr32(info + 0x10, (uint32_t)j->items[k].size);
                info[0x14] = (uint8_t)(j->items[k].size >> 32);
            }
        info += 0x18;
    }
    memcpy(info, c + 0x20 + ext + 0x38 * (size_t)records, 0x10 * (size_t)metas + data);
    *size = n;
    return b;
}

// kaiHEN's code_verification.bin (klfs.h) for each folder the programs run from: the records of every program
// in it, one after another.
static bool write_codeinfos(const Job *j, char *err, size_t errn) {
    for (int p = 0; p < j->program_count; p++) {
        const uint64_t folder = j->programs[p] & ~0xfffull;
        bool before = false;
        for (int k = 0; k < p; k++) before |= (j->programs[k] & ~0xfffull) == folder;
        if (before) continue;
        uint8_t data[MAX_CODEINFO * CODEINFO_ENTRY];
        int count = 0;
        for (int i = 0; i < j->info_count; i++)
            if ((j->infos[i].program & ~0xfffull) == folder)
                memcpy(data + CODEINFO_ENTRY * count++, j->infos[i].entry, CODEINFO_ENTRY);
        if (!count) continue;
        char path[128], dir[64];
        klfs_dir(folder, dir, sizeof(dir));
        klfs_code_verification_path(folder, path, sizeof(path));
        if (!mkdirs(VFS_SD, dir) || !write_whole(path, data, (size_t)count * CODEINFO_ENTRY)) {
            snprintf(err, errn, "%s cannot be written (%s).", path, vfs_last_error());
            return false;
        }
    }
    return true;
}

static bool g_adopted;   // every HOME entry of the old loader has its code_verification.bin

bool home_old_codeinfo_needed(void) { return !g_adopted; }

void home_adopt(void) {
    static bool done;
    if (done || klfs_level() < 3) return;
    done = true;
    bool failed = false;
    VfsEntry *e = NULL;
    int count = 0, installs = 0;
    if (vfs_list(VFS_SD, HOME_DIR, &e, &count)) {
        g_adopted = vfs_stat(VFS_SD, HOME_DIR, NULL, NULL) != 0;   // no HOME entries at all
        return;
    }
    for (int i = 0; i < count; i++) {
        if (e[i].is_dir || !ends_with(e[i].name, ".ini")) continue;
        char path[300];
        snprintf(path, sizeof(path), "%s/%s", HOME_DIR, e[i].name);
        char *t = read_text(VFS_SD, path, 64 * 1024);
        if (!t) continue;
        installs++;
        // the old loader's files: "SSCI", u8 2, u8 count, 2 zero bytes, then the same records
        uint8_t data[KLFS_VERIFICATION_MAX * CODEINFO_ENTRY];
        int records = 0;
        uint64_t first = 0;
        for (const char *l = t; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
            if (strncmp(l, "codeinfo=", 9)) continue;
            uint64_t program = strtoull(l + 9, NULL, 16);
            void *old = NULL;
            size_t on = 0;
            old_codeinfo_path(program, path, sizeof(path));
            if (!read_blob(VFS_SD, path, 8 + 4 * CODEINFO_ENTRY, &old, &on)) continue;
            const uint8_t *o = old;
            if (on >= 8 && !memcmp(o, "SSCI", 4) && o[4] == 2 && 8 + (size_t)o[5] * CODEINFO_ENTRY <= on) {
                if (!first) first = program;
                for (int k = 0; k < o[5] && records < KLFS_VERIFICATION_MAX; k++)
                    memcpy(data + CODEINFO_ENTRY * records++, o + 8 + CODEINFO_ENTRY * k, CODEINFO_ENTRY);
            }
            free(old);
        }
        free(t);
        if (!records) continue;
        char dir[64];
        klfs_dir(first, dir, sizeof(dir));
        klfs_code_verification_path(first, path, sizeof(path));
        if (vfs_stat(VFS_SD, path, NULL, NULL) == 0) continue;
        if (mkdirs(VFS_SD, dir) && write_whole(path, data, (size_t)records * CODEINFO_ENTRY))
            app_log("HOME: %s made from the old loader's files (%d record%s)", path, records, records == 1 ? "" : "s");
        else {
            app_log("ERROR HOME: %s could not be written: %s", path, vfs_last_error());
            failed = true;
        }
    }
    free(e);
    g_adopted = !failed;
    if (installs && plat_signature_patches() == 0) {
        int rc = plat_signature_patches_set(true);
        if (rc) app_log("ERROR HOME: signature patches could not be turned on (0x%x)", (unsigned)rc);
        else app_log("HOME: signature patches turned on for the games SeedSwap put on HOME");
    }
}

// Opens the console's title storage and checks the title is free (or SeedSwap's own). 1 = SeedSwap's own install
// is there, 0 = free, -1 = refused (err).
static int check_free(const Job *j, char *err, size_t errn) {
    uint64_t app = j->info.app_id;
    int exists = home_record_exists(app);
    if (exists < 0) {
        snprintf(err, errn, "The console's title list cannot be read (%s).", home_last_error());
        return -1;
    }
    bool ours = home_is_ours(app);
    if (exists && !ours) {
        snprintf(err, errn, "This game (%016llx) is already installed on the console. SeedSwap leaves it alone.",
                 (unsigned long long)app);
        return -1;
    }
    if (!ours)
        for (int i = 0; i < j->item_count; i++)
            if (home_content_has(j->items[i].id)) {
                snprintf(err, errn, "Some of this game's data is already on the SD card from another install. "
                         "SeedSwap leaves it alone.");
                return -1;
            }
    return ours ? 1 : 0;
}

bool home_check(const char *base_path, const char *update_path, const char *keys_path, HomeInstall *out, char *err,
                size_t errn) {
    if (!patches_ready(err, errn)) return false;
    Job *j = calloc(1, sizeof(Job));
    if (!j) { snprintf(err, errn, "Not enough memory."); return false; }
    bool ok = job_open(base_path, update_path, keys_path, j, err, errn);
    if (ok && home_sd_open()) {
        snprintf(err, errn, "The console's title storage cannot be opened (%s).", home_last_error());
        ok = false;
    } else if (ok) {
        ok = check_free(j, err, errn) >= 0;
        home_sd_close();
    }
    if (ok && vfs_free_space(VFS_SD) >= 0 && vfs_free_space(VFS_SD) < j->info.bytes + (64 << 20)) {
        char need[32], have[32];
        fmt_bytes(j->info.bytes, need, sizeof(need));
        fmt_bytes(vfs_free_space(VFS_SD), have, sizeof(have));
        snprintf(err, errn, "The game needs %s on the SD card; %s is free.", need, have);
        ok = false;
    }
    if (ok && out) *out = j->info;
    job_close(j);
    free(j);
    return ok;
}

bool home_install(const char *base_path, const char *update_path, const char *keys_path, const uint8_t *icon,
                  size_t icon_n, ProgressFn cb, HomeInstall *out, char *err, size_t errn) {
    if (!home_check(base_path, update_path, keys_path, NULL, err, errn)) return false;
    if (plat_signature_patches() != 1) {
        int rc = plat_signature_patches_set(true);
        if (plat_signature_patches() != 1) {
            snprintf(err, errn, "Signature patches could not be turned on (0x%x). %s may say why.", (unsigned)rc,
                     plat_signature_source() == SIGSRC_HEN ? "SD:/kaihen/layeredfs/status.txt" : "SD:" SIGCMD_STATUS_FILE);
            return false;
        }
        app_log("HOME: signature patches turned on%s", rc ? ", but the choice could not be kept" : "");
    }
    Job *j = calloc(1, sizeof(Job));
    if (!j) { snprintf(err, errn, "Not enough memory."); return false; }
    if (!job_open(base_path, update_path, keys_path, j, err, errn)) { free(j); return false; }
    j->icon = icon && icon_n && icon_n <= HOME_ICON_MAX ? icon : NULL;
    j->icon_n = j->icon ? icon_n : 0;
    if (icon && !j->icon) app_log("HOME: the dump's icon kept: the chosen one is over %u KB", HOME_ICON_MAX / 1024);
    uint64_t app = j->info.app_id;
    bool ok = false, stopped = false, wrote = false;
    char path[96], e2[300];
    ini_path(app, path, sizeof(path));
    if (home_sd_open()) {
        snprintf(err, errn, "The console's title storage cannot be opened (%s).", home_last_error());
        goto done;
    }
    int state = check_free(j, err, errn);
    if (state < 0) goto close;
    if (state == 1) {   // SeedSwap's own earlier install: replaced
        char *old = read_text(VFS_SD, path, 64 * 1024);
        bool gone = old && undo(app, old, true, e2, sizeof(e2));
        free(old);
        if (!gone) {
            snprintf(err, errn, "The earlier install could not be removed: %s", old ? e2 : "its list cannot be read.");
            goto close;
        }
    }
    // the list first, so an install that stops part way (power, crash) can still be removed
    if (!write_ini(j, false)) {
        snprintf(err, errn, "%s cannot be written (%s).", path, vfs_last_error());
        goto close;
    }
    wrote = true;
    app_log("HOME: installing %016llx v%u: %d files, %lld bytes, %d with a title key", (unsigned long long)app,
            j->info.version, j->info.contents, (long long)j->info.bytes, j->info.converted);
    int64_t done = 0;
    for (int i = 0; i < j->item_count; i++)
        if (!install_item(j, i, cb, &done, &stopped, err, errn)) goto close;
    if (cb && !cb(1.0f, "Adding the game to HOME")) { stopped = true; snprintf(err, errn, "Stopped."); goto close; }
    if (!write_codeinfos(j, err, errn)) goto close;
    uint8_t keys[MAX_METAS][16];
    for (int i = 0; i < j->meta_count; i++) {
        size_t n = 0;
        uint8_t *blob = meta_blob(j, &j->metas[i], &n);
        int r = blob ? home_meta_set(j->metas[i].key, blob, n) : -1;
        free(blob);
        if (r) {
            snprintf(err, errn, "The content list could not be saved (%s).", blob ? home_last_error() : "it is cut short in the dump, or no memory");
            goto close;
        }
        memcpy(keys[i], j->metas[i].key, 16);
    }
    if (home_record_push(app, (const uint8_t (*)[16])keys, j->meta_count)) {
        snprintf(err, errn, "The HOME entry could not be added (%s).", home_last_error());
        goto close;
    }
    if (home_launch_version(app, j->info.version)) app_log("HOME: launch version not set (%s)", home_last_error());
    if (home_control_invalidate(app)) app_log("HOME: name cache not cleared (%s)", home_last_error());
    if (!write_ini(j, true)) app_log("HOME: %s not marked complete (%s)", path, vfs_last_error());
    j->info.complete = true;
    j->info.icon = !icon ? 0 : j->icon_used && !j->icon_kept ? 1 : -1;
    if (out) *out = j->info;
    app_log("HOME: installed %016llx", (unsigned long long)app);
    ok = true;
close:
    if (!ok && wrote) {
        char *t = read_text(VFS_SD, path, 64 * 1024);
        if (t && undo(app, t, true, e2, sizeof(e2))) vfs_delete(VFS_SD, path);
        else app_log("HOME: undo of %016llx incomplete: %s", (unsigned long long)app, t ? e2 : "list unreadable");
        free(t);
        app_log("HOME: install of %016llx %s: %s", (unsigned long long)app, stopped ? "stopped" : "failed", err);
    }
    home_sd_close();
done:
    job_close(j);
    free(j);
    return ok;
}

// ---- the console's version list

#define VL_MAX 0x10000u
#define VL_MAGIC 0x31454c56u   // "VLE1", the backup format of version-list-editor.nro

static void vl_path(char *out, size_t n, const char *name) { snprintf(out, n, "%s/version-list/%s", SS_CONFIG, name); }

static bool vl_backup(const char *name, const VersionEntry *e, uint32_t count) {
    char p[SS_PATH_MAX + 64];
    vl_path(p, sizeof(p), "");
    mkdirs(VFS_SD, p);
    vl_path(p, sizeof(p), name);
    size_t n = 8 + (size_t)count * sizeof(*e);
    uint8_t *b = malloc(n);
    if (!b) return false;
    wr32(b, VL_MAGIC);
    wr32(b + 4, count);
    memcpy(b + 8, e, (size_t)count * sizeof(*e));
    bool ok = false;
    if (vfs_stat(VFS_SD, p, NULL, NULL) == 0) vfs_delete(VFS_SD, p);
    VfsFile *f = vfs_create(VFS_SD, p, (int64_t)n) == 0 ? vfs_open(VFS_SD, p, true) : NULL;
    if (f) {
        ok = vfs_write(f, 0, b, n) == 0 && vfs_flush(f) == 0;
        vfs_close(f);
    }
    free(b);
    return ok;
}

static VersionEntry *vl_read(uint32_t *count, char *err, size_t errn) {
    VersionEntry *list = malloc((size_t)VL_MAX * sizeof(*list));
    if (!list) {
        snprintf(err, errn, "Not enough memory.");
        return NULL;
    }
    if (home_version_list_read(list, VL_MAX, count) != 0) {
        snprintf(err, errn, "The console's version list can't be read: %s", home_last_error());
    } else if (*count >= VL_MAX) {
        snprintf(err, errn, "The console's version list is too long to change.");
    } else {
        char stamp[64];
        plat_now(stamp, sizeof(stamp), true);
        strcat(stamp, ".bin");
        char p[SS_PATH_MAX + 64];
        vl_path(p, sizeof(p), "original.bin");
        if ((vfs_stat(VFS_SD, p, NULL, NULL) == 0 || vl_backup("original.bin", list, *count)) &&
            vl_backup(stamp, list, *count))
            return list;
        snprintf(err, errn, "The version list couldn't be backed up. Nothing was changed.");
    }
    free(list);
    return NULL;
}

bool home_hide_update(uint64_t app, uint32_t version, char *err, size_t errn) {
    uint32_t count = 0;
    VersionEntry *list = vl_read(&count, err, errn);
    if (!list) return false;
    VersionEntry *hit = NULL;
    for (uint32_t i = 0; i < count && !hit; i++)
        if (list[i].app == app || list[i].app == (app | 0x800)) hit = &list[i];
    bool ok = true;
    if (hit && (hit->version > version || hit->required > version)) {
        char p[SS_PATH_MAX + 64], key[17], value[48];
        vl_path(p, sizeof(p), "changes.ini");
        char *rec = read_text(VFS_SD, p, 1 << 20);
        snprintf(key, sizeof(key), "%016llx", (unsigned long long)hit->app);
        snprintf(value, sizeof(value), "%u %u %u", hit->version, hit->required, version);
        ini_text_set(&rec, key, value);
        if (!rec || !write_text(VFS_SD, p, rec)) {
            snprintf(err, errn, "%s couldn't be written. Nothing was changed.", p);
            ok = false;
        } else {
            uint32_t was = hit->version, was_required = hit->required;
            hit->version = version;
            if (hit->required > version) hit->required = version;
            ok = home_version_list_write(list, count) == 0;
            if (!ok) snprintf(err, errn, "The console's version list can't be written: %s", home_last_error());
            else app_log("HOME: version list: %016llx newest %u (was %u, required %u)", (unsigned long long)hit->app,
                         version, was, was_required);
        }
        free(rec);
    }
    free(list);
    return ok;
}

int home_show_updates(char *err, size_t errn) {
    char p[SS_PATH_MAX + 64];
    vl_path(p, sizeof(p), "changes.ini");
    char *rec = read_text(VFS_SD, p, 1 << 20);
    if (!rec) return 0;
    uint32_t count = 0;
    VersionEntry *list = vl_read(&count, err, errn);
    if (!list) {
        free(rec);
        return -1;
    }
    int undone = 0;
    for (uint32_t i = 0; i < count; i++) {
        char key[17], v[48];
        unsigned was, was_required, set;
        snprintf(key, sizeof(key), "%016llx", (unsigned long long)list[i].app);
        if (!ini_get(rec, key, v, sizeof(v)) || sscanf(v, "%u %u %u", &was, &was_required, &set) != 3 ||
            list[i].version != set)
            continue;
        list[i].version = was;
        list[i].required = was_required;
        undone++;
    }
    free(rec);
    if (undone && home_version_list_write(list, count) != 0) {
        snprintf(err, errn, "The console's version list can't be written: %s", home_last_error());
        free(list);
        return -1;
    }
    free(list);
    vfs_delete(VFS_SD, p);
    app_log("HOME: version list: %d change%s undone", undone, undone == 1 ? "" : "s");
    return undone;
}

bool home_updates_hidden(void) {
    char p[SS_PATH_MAX + 64];
    vl_path(p, sizeof(p), "changes.ini");
    return vfs_stat(VFS_SD, p, NULL, NULL) == 0;
}
