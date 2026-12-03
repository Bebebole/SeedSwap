// SPDX-License-Identifier: GPL-2.0-only
#include "nup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zstd.h>

#include "crypto.h"
#include "pkg.h"
#include "platform.h"
#include "wb.h"

#define NONE 0xFFFFFFFFu
#define CHUNK (4u * 1024 * 1024)
#define ZIN (1u * 1024 * 1024)
#define META_MAX (32u * 1024 * 1024)
#define CODEC_RAW 0
#define CODEC_ZSTD 1
#define TABLE_MAX (512ull * 1024 * 1024)
#define MAX_TITLES 8
#define MAX_ENTRIES (1u << 26)
#define DATA_START 0x200u
#define DIR_FIXED 0x18
#define FILE_FIXED 0x20
#define SMALL (256u * 1024)

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void wr64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static uint64_t align_up(uint64_t v, uint64_t to) { return (v + to - 1) & ~(to - 1); }

static bool fail(char *err, size_t errn, const char *text) {
    snprintf(err, errn, "%s", text);
    return false;
}

struct Nup {
    NupReadFn read;
    void *user;
    uint64_t size;
    uint8_t *toc;
    uint64_t toc_size;
    uint32_t ndirs;
    uint64_t nfiles, nchildren, names_size;
    const uint8_t *dirs, *files, *children, *names;
    NupTitle titles[MAX_TITLES];
    uint64_t blob_off[MAX_TITLES], blob_size[MAX_TITLES];
    int count, base, newest;
    // a read cache for the many small files
    uint8_t *cache;
    uint64_t cache_at, cache_len;
    ZSTD_DCtx *dctx;   // files stored as zstd frames
    uint8_t *zin;
};

bool nup_is_name(const char *path) {
    size_t n = strlen(path);
    return n >= 4 && !strcasecmp(path + n - 4, ".nup");
}

bool nup_is_header(const uint8_t *h, size_t n) { return n >= 4 && !memcmp(h, "NUP\x01", 4); }

static const uint8_t *dir_at(const Nup *n, uint32_t i) { return n->dirs + 0x18 * (size_t)i; }
static const uint8_t *file_at(const Nup *n, uint64_t i) { return n->files + 0x50 * (size_t)i; }
static uint32_t child_at(const Nup *n, uint64_t i) { return rd32(n->children + 4 * (size_t)i); }

static bool name_ok(const Nup *n, const uint8_t *e) {
    uint64_t off = rd32(e), len = rd32(e + 4);
    if (!len || len > 0x300 || off + len > n->names_size) return false;
    const uint8_t *s = n->names + off;
    for (uint64_t i = 0; i < len; i++)
        if (!s[i] || s[i] == '/' || s[i] == '\\') return false;
    return !(len == 1 && s[0] == '.') && !(len == 2 && s[0] == '.' && s[1] == '.');
}

static void name_of(const Nup *n, const uint8_t *e, char *out, size_t outn) {
    size_t len = rd32(e + 4) < outn ? rd32(e + 4) : outn - 1;
    memcpy(out, n->names + rd32(e), len);
    out[len] = 0;
}

static bool name_is(const Nup *n, const uint8_t *e, const char *s) {
    return rd32(e + 4) == strlen(s) && !memcmp(n->names + rd32(e), s, strlen(s));
}

static bool rd(Nup *n, uint64_t off, void *buf, size_t len) {
    if (!len) return true;
    if (off + len > n->size || off + len < off) return false;
    if (len >= SMALL || !n->cache) return n->read(n->user, off, buf, len) == 0;
    if (off < n->cache_at || off + len > n->cache_at + n->cache_len) {
        uint64_t want = n->size - off < CHUNK ? n->size - off : CHUNK;
        if (n->read(n->user, off, n->cache, (size_t)want)) {
            n->cache_len = 0;
            return false;
        }
        n->cache_at = off;
        n->cache_len = want;
    }
    memcpy(buf, n->cache + (off - n->cache_at), len);
    return true;
}

void nup_close(Nup *n) {
    if (!n) return;
    free(n->toc);
    free(n->cache);
    ZSTD_freeDCtx(n->dctx);
    free(n->zin);
    free(n);
}

Nup *nup_open(NupReadFn read, void *user, uint64_t size, char *err, size_t errn) {
    uint8_t h[0x80];
    if (size < sizeof(h) || read(user, 0, h, sizeof(h)) || !nup_is_header(h, sizeof(h))) {
        fail(err, errn, "This is not a .nup dump.");
        return NULL;
    }
    uint64_t toc_off = rd32(h + 8), toc_size = rd64(h + 0x10);
    if (toc_off < sizeof(h) || toc_size < 0x30 || toc_size > TABLE_MAX || toc_off + toc_size > size) {
        fail(err, errn, "The .nup's file table lies outside the file: it is cut short or damaged.");
        return NULL;
    }
    Nup *n = calloc(1, sizeof(Nup));
    if (!n || !(n->toc = malloc((size_t)toc_size))) {
        free(n);
        fail(err, errn, "Not enough memory for the .nup's file table.");
        return NULL;
    }
    n->read = read;
    n->user = user;
    n->size = size;
    n->toc_size = toc_size;
    uint8_t digest[32];
    const uint8_t *t = n->toc;
    if (read(user, toc_off, n->toc, (size_t)toc_size)) {
        fail(err, errn, "The .nup's file table could not be read.");
        goto bad;
    }
    fsha256(n->toc, (size_t)toc_size, digest);
    if (memcmp(digest, h + 0x18, 32)) {
        fail(err, errn, "The .nup's file table fails its checksum: the dump is damaged.");
        goto bad;
    }
    uint32_t ntitles = rd32(t + 4);
    n->ndirs = rd32(t + 8);
    n->nfiles = rd64(t + 0x10);
    uint64_t names_off = rd64(t + 0x18);
    n->names_size = rd64(t + 0x20);
    if (memcmp(t, "TOC\x01", 4) || !ntitles || ntitles > MAX_TITLES || ntitles != rd64(h + 0x48) ||
        n->ndirs < 2 * ntitles || n->ndirs > MAX_ENTRIES || n->nfiles > MAX_ENTRIES) {
        fail(err, errn, "The .nup's file table has a layout SeedSwap does not know.");
        goto bad;
    }
    n->nchildren = (uint64_t)n->ndirs + n->nfiles - ntitles;
    uint64_t at = 0x30 + 0x40ull * ntitles;
    n->dirs = t + at;
    at += 0x18ull * n->ndirs;
    n->files = t + at;
    at += 0x50ull * n->nfiles;
    n->children = t + at;
    at += 4 * n->nchildren;
    if (at > names_off || names_off > toc_size || n->names_size > toc_size - names_off) {
        fail(err, errn, "The .nup's file table is inconsistent: the dump is damaged.");
        goto bad;
    }
    n->names = t + names_off;
    // every entry in bounds
    for (uint32_t i = 0; i < n->ndirs; i++) {
        const uint8_t *e = dir_at(n, i);
        if ((rd32(e + 4) && !name_ok(n, e)) || (uint64_t)rd32(e + 8) + rd32(e + 12) > n->nchildren) {
            fail(err, errn, "A folder entry in the .nup is damaged.");
            goto bad;
        }
    }
    for (uint64_t i = 0; i < n->nfiles; i++) {
        const uint8_t *e = file_at(n, i);
        uint64_t fsize = rd64(e + 8), off = rd64(e + 16), stored = rd64(e + 24);
        uint8_t codec = e[0x40];
        if (codec > CODEC_ZSTD) {
            snprintf(err, errn, "The .nup packs files in a way SeedSwap does not read (codec %u).", codec);
            goto bad;
        }
        if (!name_ok(n, e) || (codec == CODEC_RAW ? stored != fsize : !stored || !fsize) || off > size ||
            stored > size - off) {
            fail(err, errn, "A file entry in the .nup is damaged or points outside the file.");
            goto bad;
        }
    }
    // a folder has one parent at most and a tree's root none: walking down from a root always ends
    uint8_t *parents = calloc(n->ndirs, 1);
    if (!parents) {
        fail(err, errn, "Not enough memory.");
        goto bad;
    }
    bool tree = true;
    for (uint64_t i = 0; tree && i < n->nchildren; i++) {
        uint32_t v = child_at(n, i);
        if ((uint64_t)v >= (uint64_t)n->ndirs + n->nfiles) tree = false;
        else if (v < n->ndirs && parents[v]++) tree = false;
    }
    n->base = n->newest = -1;
    for (uint32_t i = 0; tree && i < ntitles; i++) {
        const uint8_t *r = t + 0x30 + 0x40 * i;
        NupTitle *x = &n->titles[i];
        x->title_id = rd64(r);
        x->root = rd32(r + 8);
        x->exefs = rd32(r + 12);
        x->romfs = rd32(r + 16);
        x->version = rd32(r + 20);
        uint8_t kind = r[24];   // then a byte of flags: 1 = an update without its game
        x->update = kind == 1;
        x->addon = kind == 2;
        if (kind > 2) {
            free(parents);
            fail(err, errn, "The .nup holds a kind of content SeedSwap does not know.");
            goto bad;
        }
        n->blob_off[i] = rd64(r + 32);
        n->blob_size[i] = rd32(r + 40);
        bool no_code = x->addon && x->exefs == NUP_NONE;   // add-on content has no code
        if (x->root >= n->ndirs || (!no_code && x->exefs >= n->ndirs) || x->romfs >= n->ndirs || parents[x->root] ||
            n->blob_off[i] > size || n->blob_size[i] > size - n->blob_off[i] || n->blob_size[i] > META_MAX) {
            tree = false;
            break;
        }
        // exefs and romfs are folders of the root
        const uint8_t *root = dir_at(n, x->root);
        bool ex = no_code, ro = false;
        for (uint32_t k = 0; k < rd32(root + 12); k++) {
            uint32_t v = child_at(n, (uint64_t)rd32(root + 8) + k);
            ex |= v == x->exefs;
            ro |= v == x->romfs;
        }
        if (!ex || !ro || (!no_code && !name_is(n, dir_at(n, x->exefs), "exefs")) ||
            !name_is(n, dir_at(n, x->romfs), "romfs")) {
            tree = false;
            break;
        }
        n->count++;
    }
    free(parents);
    if (!tree) {
        fail(err, errn, "The .nup's folders do not form a proper tree: the dump is damaged.");
        goto bad;
    }
    for (int i = 0; i < n->count; i++)
        if (!n->titles[i].update && !n->titles[i].addon && (n->titles[i].title_id & 0xfff) == 0 && n->base < 0) n->base = i;
    if (n->base < 0 && !nup_addon_count(n)) {
        fail(err, errn, n->titles[0].update ? "The .nup holds an update without its game. Use a .nup with the game in it."
                                            : "The .nup holds no base game.");
        goto bad;
    }
    n->newest = n->base;
    for (int i = 0; n->base >= 0 && i < n->count; i++) {
        const NupTitle *x = &n->titles[i];
        // Some dumps give the update the base game's own ID (the kind says it is the update), others the
        // usual base | 0x800. Accept both.
        if (x->update && (x->title_id == n->titles[n->base].title_id ||
                          x->title_id == (n->titles[n->base].title_id | 0x800)) &&
            (n->newest == n->base || x->version > n->titles[n->newest].version))
            n->newest = i;
    }
    n->cache = malloc(CHUNK);   // without it every read goes to the file
    return n;
bad:
    nup_close(n);
    return NULL;
}

const NupTitle *nup_base(const Nup *n) { return n->base >= 0 ? &n->titles[n->base] : NULL; }
const NupTitle *nup_newest(const Nup *n) { return n->newest >= 0 ? &n->titles[n->newest] : NULL; }

int nup_addon_count(const Nup *n) {
    int k = 0;
    for (int i = 0; i < n->count; i++) k += n->titles[i].addon;
    return k;
}

const NupTitle *nup_addon(const Nup *n, int i) {
    for (int k = 0; k < n->count; k++)
        if (n->titles[k].addon && !i--) return &n->titles[k];
    return NULL;
}

void nup_set_reader(Nup *n, NupReadFn read, void *user) {
    n->read = read;
    n->user = user;
    n->cache_len = 0;
}

// A field of a record: u16 type, u16 0, u32 length, the value.
static const uint8_t *field(const uint8_t *b, uint64_t size, uint16_t type, uint32_t *len) {
    for (uint64_t at = 0; at + 8 <= size;) {
        uint32_t l = rd32(b + at + 4);
        if (l > size - at - 8) break;
        if ((b[at] | b[at + 1] << 8) == type && l) {
            *len = l;
            return b + at + 8;
        }
        at += 8 + (uint64_t)l;
    }
    return NULL;
}

static void text_of(const uint8_t *s, size_t len, char *out, size_t outn) {
    size_t k = 0;
    for (size_t i = 0; i < len && s[i] && k + 1 < outn; i++) out[k++] = s[i] < 0x20 || s[i] == 0x7f ? ' ' : (char)s[i];
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
}

// The name in localized names (u8 tag length, the tag, u32 length, the name): American, then British, then any
// English, then the first.
static void localized(const uint8_t *v, uint32_t len, char *out, size_t outn) {
    static const char *const want[] = {"en-us", "en-gb", "en"};
    const uint8_t *best = NULL;
    uint32_t best_len = 0;
    int rank = 4;
    for (uint32_t at = 0; at < len;) {
        uint32_t tl = v[at];
        if (at + 1 + tl + 4 > len) break;
        const char *tag = (const char *)v + at + 1;
        uint32_t nl = rd32(v + at + 1 + tl);
        const uint8_t *s = v + at + 1 + tl + 4;
        if (nl > len - (at + 1 + tl + 4)) break;
        int r = 3;
        for (int k = 0; k < 3; k++)
            if ((tl == strlen(want[k]) || (k == 2 && tl > 2 && tag[2] == '-')) && !strncasecmp(tag, want[k], strlen(want[k]))) {
                r = k;
                break;
            }
        if (nl && r < rank) {
            rank = r;
            best = s;
            best_len = nl;
        }
        at += 1 + tl + 4 + nl;
    }
    if (best) text_of(best, best_len, out, outn);
}

void nup_record_name(const uint8_t *b, uint64_t size, char *out, size_t outn) {
    uint32_t len = 0;
    const uint8_t *v;
    out[0] = 0;
    if ((v = field(b, size, 5, &len))) text_of(v, len, out, outn);
    if (!out[0] && (v = field(b, size, 9, &len))) localized(v, len, out, outn);
    if (!out[0] && (v = field(b, size, 2, &len))) pkg_nacp_names(v, len, out, outn, NULL, 0);
}

static uint8_t *record_read(const Nup *n, int i, uint64_t *size) {
    *size = 0;
    if (i < 0 || i >= n->count) return NULL;
    uint64_t sz = n->blob_size[i];
    uint8_t *b = sz >= 8 ? malloc((size_t)sz) : NULL;
    if (b && n->read(n->user, n->blob_off[i], b, (size_t)sz)) {
        free(b);
        return NULL;
    }
    *size = sz;
    return b;
}

void nup_display_version(const Nup *n, char *out, size_t outn) {
    out[0] = 0;
    int i = n->newest >= 0 ? n->newest : n->base;
    uint64_t size = 0;
    uint8_t *b = record_read(n, i, &size);
    if (b) {
        uint32_t len = 0;
        const uint8_t *v = field(b, size, 4, &len);
        if (v) text_of(v, len, out, outn);
        free(b);
    }
    if (!out[0] && i >= 0) {
        uint32_t v = n->titles[i].version;
        snprintf(out, outn, "%u.%u.%u", (v >> 16) & 0xffff, (v >> 8) & 0xff, v & 0xff);
    }
    if (!out[0]) snprintf(out, outn, "0.0.0");
}

void nup_publisher(const Nup *n, char *out, size_t outn) {
    out[0] = 0;
    int order[2] = {n->base, n->newest};
    for (int k = 0; k < 2 && !out[0]; k++) {
        int i = order[k];
        if (i < 0 || (k && i == order[0])) continue;
        uint64_t size = 0;
        uint8_t *b = record_read(n, i, &size);
        if (!b) continue;
        uint32_t len = 0;
        const uint8_t *v = field(b, size, 2, &len);
        if (v && len >= 0x300) text_of(v + 0x200, len - 0x200, out, outn);
        free(b);
    }
}

static void name_in(const Nup *n, int i, char *out, size_t outn) {
    uint64_t size = 0;
    uint8_t *b = record_read(n, i, &size);
    if (b) nup_record_name(b, size, out, outn);
    free(b);
}

void nup_name(const Nup *n, char *out, size_t outn) {
    out[0] = 0;
    if (n->base >= 0) name_in(n, n->base, out, outn);
    if (n->newest >= 0 && !out[0]) name_in(n, n->newest, out, outn);
    for (int i = 0; i < n->count && !out[0]; i++) name_in(n, i, out, outn);
}

// ---- the code

static bool dctx_ready(Nup *n) { return n->dctx || (n->dctx = ZSTD_createDCtx()); }

// A frame that needs more memory than there is (or a window over zstd's default limit, 128 MiB).
static bool zstd_memory(size_t r) {
    return ZSTD_getErrorCode(r) == ZSTD_error_memory_allocation || ZSTD_getErrorCode(r) == ZSTD_error_frameParameter_windowTooLarge;
}

enum { GOT_OK, GOT_READ, GOT_DAMAGED, GOT_NOMEM };

// A whole file into out (its size), a zstd frame unpacked; not checked against its SHA-256 here.
static int file_read(Nup *n, const uint8_t *e, uint8_t *out) {
    uint64_t size = rd64(e + 8), stored = rd64(e + 24);
    if (e[0x40] == CODEC_RAW) return n->read(n->user, rd64(e + 16), out, (size_t)size) ? GOT_READ : GOT_OK;
    uint8_t *z = malloc((size_t)stored);
    if (!z || !dctx_ready(n)) {
        free(z);
        return GOT_NOMEM;
    }
    int r = GOT_READ;
    if (!n->read(n->user, rd64(e + 16), z, (size_t)stored)) {
        size_t got = ZSTD_decompressDCtx(n->dctx, out, (size_t)size, z, (size_t)stored);
        r = ZSTD_isError(got) ? (zstd_memory(got) ? GOT_NOMEM : GOT_DAMAGED) : got == size ? GOT_OK : GOT_DAMAGED;
    }
    free(z);
    return r;
}

bool nup_exefs(Nup *n, const NupTitle *t, uint64_t program_id, StageExefs *out, char *err, size_t errn) {
    memset(out, 0, sizeof(*out));
    if (t->exefs == NUP_NONE) return fail(err, errn, "This part of the .nup has no code.");
    const uint8_t *d = dir_at(n, t->exefs);
    bool ok = true, have[4] = {0};
    char why[160] = "The game's code folder (exefs) in the .nup has an unexpected file.";
    for (uint32_t k = 0; ok && k < rd32(d + 12); k++) {
        uint32_t v = child_at(n, (uint64_t)rd32(d + 8) + k);
        if (v < n->ndirs) {
            ok = false;
            break;
        }
        const uint8_t *e = file_at(n, v - n->ndirs);
        char name[40];
        uint64_t size = rd64(e + 8);
        if (rd32(e + 4) >= 32 || size > 96u * 1024 * 1024 || out->count >= STAGE_MAX_FILES) {
            ok = false;
            break;
        }
        name_of(n, e, name, sizeof(name));
        uint8_t *data = malloc(size ? (size_t)size : 1), digest[32];
        int got = data ? file_read(n, e, data) : GOT_NOMEM;
        if (got != GOT_OK) {
            free(data);
            snprintf(why, sizeof(why),
                     got == GOT_NOMEM   ? "Not enough memory to read the game's %s from the .nup."
                     : got == GOT_READ ? "The game's %s could not be read from the .nup."
                                       : "The game's %s in the .nup does not unpack: the dump is damaged.",
                     name);
            ok = false;
            break;
        }
        fsha256(data, (size_t)size, digest);
        if (memcmp(digest, e + 0x20, 32)) {
            free(data);
            snprintf(why, sizeof(why), "The game's %s in the .nup fails its checksum: the dump is damaged.", name);
            ok = false;
            break;
        }
        if (!strcmp(name, "main.npdm")) {
            free(out->game_npdm);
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
    if (ok && (!have[0] || !have[1] || !have[2] || !have[3])) {
        snprintf(why, sizeof(why), "The game's code folder in the .nup lacks main.npdm, main, rtld or sdk.");
        ok = false;
    }
    if (ok) {
        const uint8_t *p = out->game_npdm;
        size_t pn = out->game_npdm_size;
        uint32_t aci = pn >= 0x80 ? rd32(p + 0x70) : 0, aci_size = pn >= 0x80 ? rd32(p + 0x74) : 0;
        if (pn < 0x80 || memcmp(p, "META", 4) || (uint64_t)aci + aci_size > pn || aci_size < 0x40 ||
            memcmp(p + aci, "ACI0", 4) || rd64(p + aci + 0x10) != program_id) {
            snprintf(why, sizeof(why), "The game's main.npdm in the .nup does not name this program; the dump is damaged.");
            ok = false;
        }
    }
    if (!ok) {
        stage_exefs_free(out);
        return fail(err, errn, why);
    }
    return true;
}

// ---- the RomFS image
// Laid out as Nintendo's: the header, the file data from 0x200 (each file 16-byte aligned), then the folder hash
// table, the folder records, the file hash table and the file records. The data is placed in the order it lies in
// the .nup, so both files are read and written front to back; files that share their data share it here too.

typedef struct {
    uint32_t *dir, *dir_parent, *dir_meta;   // per folder of the image (BFS order, dir[0] = the romfs folder)
    uint32_t nd;
    uint32_t *file, *file_parent, *file_meta;  // per file
    uint64_t *file_off;                          // in the data
    uint32_t nf;
    uint32_t *order;   // files whose data is copied (one per distinct piece), in the order of the .nup
    uint32_t nu;
    uint64_t data_size, tables_at, total;
    uint8_t header[DATA_START];
    uint8_t *tail;     // from the end of the data to the end: padding and the four tables
    size_t tail_size;
} Build;

static void build_free(Build *b) {
    free(b->dir);
    free(b->dir_parent);
    free(b->dir_meta);
    free(b->file);
    free(b->file_parent);
    free(b->file_meta);
    free(b->file_off);
    free(b->order);
    free(b->tail);
    memset(b, 0, sizeof(*b));
}

uint32_t nup_name_hash(uint32_t parent, const uint8_t *name, size_t len) {
    uint32_t v = parent ^ 123456789u;
    for (size_t i = 0; i < len; i++) {
        v = v >> 5 | v << 27;
        v ^= name[i];
    }
    return v;
}

uint32_t nup_hash_count(uint32_t entries) {
    if (entries < 3) return 3;
    if (entries < 19) return entries | 1;
    uint32_t c = entries;
    while (c % 2 == 0 || c % 3 == 0 || c % 5 == 0 || c % 7 == 0 || c % 11 == 0 || c % 13 == 0 || c % 17 == 0) c++;
    return c;
}

static const Nup *g_sort;
static uint32_t *g_files;
static int cmp_data(const void *a, const void *b) {
    const uint8_t *x = file_at(g_sort, g_files[*(const uint32_t *)a]), *y = file_at(g_sort, g_files[*(const uint32_t *)b]);
    uint64_t xo = rd64(x + 16), yo = rd64(y + 16), xs = rd64(x + 8), ys = rd64(y + 8);
    if (xo != yo) return xo < yo ? -1 : 1;
    if (xs != ys) return xs < ys ? -1 : 1;
    return *(const uint32_t *)a < *(const uint32_t *)b ? -1 : 1;
}

static bool build_plan(Nup *n, const NupTitle *t, Build *b, char *err, size_t errn) {
    memset(b, 0, sizeof(*b));
    uint64_t cap_f = n->nchildren + 1;
    b->dir = malloc(4 * (size_t)n->ndirs);
    b->dir_parent = malloc(4 * (size_t)n->ndirs);
    b->dir_meta = malloc(4 * (size_t)n->ndirs);
    b->file = malloc(4 * (size_t)cap_f);
    b->file_parent = malloc(4 * (size_t)cap_f);
    if (!b->dir || !b->dir_parent || !b->dir_meta || !b->file || !b->file_parent) goto nomem;
    // folders breadth first, each folder's files together, in the .nup's order
    b->dir[0] = t->romfs;
    b->dir_parent[0] = 0;
    b->nd = 1;
    for (uint32_t i = 0; i < b->nd; i++) {
        const uint8_t *d = dir_at(n, b->dir[i]);
        for (uint32_t k = 0; k < rd32(d + 12); k++) {
            uint32_t v = child_at(n, (uint64_t)rd32(d + 8) + k);
            if (v < n->ndirs) {
                if (b->nd >= n->ndirs || !rd32(dir_at(n, v) + 4)) return fail(err, errn, "The .nup's game data folders are damaged.");
                b->dir_parent[b->nd] = i;
                b->dir[b->nd++] = v;
            } else {
                if (b->nf >= cap_f) return fail(err, errn, "The .nup's game data folders are damaged.");
                b->file_parent[b->nf] = i;
                b->file[b->nf++] = v - n->ndirs;
            }
        }
    }
    b->file_meta = malloc(4 * (size_t)(b->nf + 1));
    b->file_off = malloc(8 * (size_t)(b->nf + 1));
    b->order = malloc(4 * (size_t)(b->nf + 1));
    if (!b->file_meta || !b->file_off || !b->order) goto nomem;
    // the data: distinct pieces in the .nup's order
    for (uint32_t i = 0; i < b->nf; i++) b->order[i] = i;
    g_sort = n;
    g_files = b->file;
    qsort(b->order, b->nf, 4, cmp_data);
    uint64_t at = 0;
    uint32_t nu = 0;
    for (uint32_t k = 0; k < b->nf; k++) {
        uint32_t i = b->order[k];
        const uint8_t *e = file_at(n, b->file[i]);
        if (nu) {
            uint32_t p = b->order[nu - 1];
            const uint8_t *q = file_at(n, b->file[p]);
            if (rd64(q + 16) == rd64(e + 16) && rd64(q + 8) == rd64(e + 8)) {   // the same piece of the .nup
                if (memcmp(q + 0x20, e + 0x20, 32)) return fail(err, errn, "The .nup's file table is inconsistent: the dump is damaged.");
                b->file_off[i] = b->file_off[p];
                continue;
            }
        }
        at = align_up(at, 16);
        b->file_off[i] = at;
        at += rd64(e + 8);
        b->order[nu++] = i;
    }
    b->nu = nu;
    b->data_size = align_up(at, 16);
    // records
    uint64_t dmeta = 0, fmeta = 0;
    for (uint32_t i = 0; i < b->nd; i++) {
        b->dir_meta[i] = (uint32_t)dmeta;
        dmeta += align_up(DIR_FIXED + (i ? rd32(dir_at(n, b->dir[i]) + 4) : 0), 4);
        if (dmeta > 0xffffffffu) return fail(err, errn, "The game data has too many folders for a RomFS image.");
    }
    for (uint32_t i = 0; i < b->nf; i++) {
        b->file_meta[i] = (uint32_t)fmeta;
        fmeta += align_up(FILE_FIXED + rd32(file_at(n, b->file[i]) + 4), 4);
        if (fmeta > 0xffffffffu) return fail(err, errn, "The game data has too many files for a RomFS image.");
    }
    uint32_t hd = nup_hash_count(b->nd), hf = nup_hash_count(b->nf);
    uint64_t data_end = DATA_START + b->data_size;
    b->tables_at = align_up(data_end, 4);
    uint64_t dh_at = b->tables_at, dm_at = dh_at + 4ull * hd, fh_at = dm_at + dmeta, fm_at = fh_at + 4ull * hf;
    b->total = fm_at + fmeta;
    uint64_t tail = b->total - data_end;
    if (tail > 256ull * 1024 * 1024) return fail(err, errn, "The game data's RomFS tables would be too large.");
    b->tail_size = (size_t)tail;
    b->tail = calloc(1, b->tail_size);
    if (!b->tail) goto nomem;
    uint8_t *dh = b->tail + (dh_at - data_end), *dm = b->tail + (dm_at - data_end), *fh = b->tail + (fh_at - data_end),
            *fm = b->tail + (fm_at - data_end);
    memset(dh, 0xff, 4ull * hd);
    memset(fh, 0xff, 4ull * hf);
    // folders: parent, next sibling, first child folder, first file, next in its hash bucket, name length, name
    for (uint32_t i = 0; i < b->nd; i++) {
        uint8_t *r = dm + b->dir_meta[i];
        wr32(r, b->dir_meta[b->dir_parent[i]]);
        wr32(r + 4, NONE);
        wr32(r + 8, NONE);
        wr32(r + 12, NONE);
    }
    for (uint32_t i = 1; i < b->nd; i++) {   // children of one folder are next to each other
        uint8_t *parent = dm + b->dir_meta[b->dir_parent[i]];
        if (i == 1 || b->dir_parent[i - 1] != b->dir_parent[i]) wr32(parent + 8, b->dir_meta[i]);
        else wr32(dm + b->dir_meta[i - 1] + 4, b->dir_meta[i]);
    }
    for (uint32_t i = 0; i < b->nd; i++) {
        uint8_t *r = dm + b->dir_meta[i];
        uint32_t len = i ? rd32(dir_at(n, b->dir[i]) + 4) : 0;
        const uint8_t *name = n->names + rd32(dir_at(n, b->dir[i]));
        uint32_t bucket = nup_name_hash(b->dir_meta[b->dir_parent[i]], name, len) % hd;
        wr32(r + 16, rd32(dh + 4 * bucket));
        wr32(dh + 4 * bucket, b->dir_meta[i]);
        wr32(r + 20, len);
        if (len) memcpy(r + DIR_FIXED, name, len);
    }
    // files: parent, next sibling, data offset, size, next in its hash bucket, name length, name
    for (uint32_t i = 0; i < b->nf; i++) {
        uint8_t *r = fm + b->file_meta[i];
        const uint8_t *e = file_at(n, b->file[i]);
        uint32_t parent = b->dir_meta[b->file_parent[i]], len = rd32(e + 4);
        const uint8_t *name = n->names + rd32(e);
        if (i == 0 || b->file_parent[i - 1] != b->file_parent[i]) wr32(dm + parent + 12, b->file_meta[i]);
        wr32(r, parent);
        wr32(r + 4, i + 1 < b->nf && b->file_parent[i + 1] == b->file_parent[i] ? b->file_meta[i + 1] : NONE);
        wr64(r + 8, b->file_off[i]);
        wr64(r + 16, rd64(e + 8));
        uint32_t bucket = nup_name_hash(parent, name, len) % hf;
        wr32(r + 24, rd32(fh + 4 * bucket));
        wr32(fh + 4 * bucket, b->file_meta[i]);
        wr32(r + 28, len);
        memcpy(r + FILE_FIXED, name, len);
    }
    memset(b->header, 0, sizeof(b->header));
    uint64_t hdr[10] = {0x50, dh_at, 4ull * hd, dm_at, dmeta, fh_at, 4ull * hf, fm_at, fmeta, DATA_START};
    for (int i = 0; i < 10; i++) wr64(b->header + 8 * i, hdr[i]);
    return true;
nomem:
    build_free(b);
    return fail(err, errn, "Not enough memory for the game data's RomFS tables.");
}

bool nup_romfs_size(Nup *n, const NupTitle *t, uint64_t *size, char *err, size_t errn) {
    Build b;
    bool ok = build_plan(n, t, &b, err, errn);
    if (ok) *size = b.total;
    build_free(&b);
    return ok;
}

typedef struct {
    ProgressFn cb;
    NupCopyFn copy;   // instead of cb: (done, total) of the phase
    void *puser;
    uint64_t done, total, last_ms;
} Progress;

static bool tick(Progress *p, uint64_t add, const char *phase, uint64_t of_done, uint64_t of_total) {
    p->done += add;
    uint64_t now = plat_ms();
    if ((!p->cb && !p->copy) || (now - p->last_ms < 250 && p->done < p->total)) return true;
    p->last_ms = now;
    if (p->copy) return p->copy(p->puser, of_done, of_total);
    char text[160];
    snprintf(text, sizeof(text), "%s: %.2f of %.2f GB", phase, (double)of_done / 1e9, (double)of_total / 1e9);
    return p->cb(p->total ? (float)((double)p->done / (double)p->total) : -1.0f, text);
}

static void damaged(const Nup *n, const uint8_t *e, const char *what, char *err, size_t errn) {
    char name[128];
    name_of(n, e, name, sizeof(name));
    snprintf(err, errn, "The game file %s %s.", name, what);
}

typedef struct {
    NupWriteFn write;
    void *user;
    uint64_t to, next;   // where the image starts in the output; the next byte of the image (written front to back)
    FastSha256 *sha;     // of the whole image, or NULL
} Writer;

static bool put(Writer *w, uint64_t off, const void *buf, size_t len) {
    if (off != w->next) return false;
    if (w->sha) fsha256_update(w->sha, buf, len);
    w->next += len;
    return w->write(w->user, w->to + off, buf, len) == 0;
}

enum { PUT_OK, PUT_READ, PUT_WRITE, PUT_DAMAGED, PUT_NOMEM, PUT_STOPPED };

static int unpack_error(size_t r) { return zstd_memory(r) ? PUT_NOMEM : PUT_DAMAGED; }

// A big file stored as a zstd frame, unpacked through obuf (CHUNK bytes) into the image at dst.
static int put_packed(Nup *n, const uint8_t *e, Writer *w, uint64_t dst, uint8_t *obuf, FastSha256 *h, Progress *pr,
                      uint64_t copied, uint64_t total) {
    uint64_t size = rd64(e + 8), src = rd64(e + 16), stored = rd64(e + 24), in_at = 0, out_at = 0;
    if (!n->zin && !(n->zin = malloc(ZIN))) return PUT_NOMEM;
    ZSTD_DCtx_reset(n->dctx, ZSTD_reset_session_only);
    ZSTD_inBuffer in = {n->zin, 0, 0};
    while (out_at < size) {
        if (in.pos == in.size) {
            if (in_at == stored) return PUT_DAMAGED;   // the frame ends before the file does
            size_t len = stored - in_at < ZIN ? (size_t)(stored - in_at) : ZIN;
            if (!rd(n, src + in_at, n->zin, len)) return PUT_READ;
            in_at += len;
            in.size = len;
            in.pos = 0;
        }
        ZSTD_outBuffer out = {obuf, size - out_at < CHUNK ? (size_t)(size - out_at) : CHUNK, 0};
        size_t r = ZSTD_decompressStream(n->dctx, &out, &in);
        if (ZSTD_isError(r)) return unpack_error(r);
        if (out.pos) {
            fsha256_update(h, obuf, out.pos);
            if (!put(w, dst + out_at, obuf, out.pos)) return PUT_WRITE;
            out_at += out.pos;
            if (!tick(pr, out.pos, "Copying the game data", copied + out_at, total)) return PUT_STOPPED;
        }
        if (!r && out_at < size) return PUT_DAMAGED;
    }
    return PUT_OK;
}

// The image through w, front to back: the header, the data (in the order it lies in the .nup; alignment gaps
// zero), then the tables. Every file is checked against its SHA-256 as it is read.
static bool write_image(Nup *n, const Build *b, uint8_t *wbuf, uint8_t *rbuf, Writer *w, Progress *pr, char *err,
                        size_t errn) {
    uint64_t data_end = DATA_START + b->data_size;
    memcpy(wbuf, b->header, DATA_START);
    uint64_t wat = 0, wlen = DATA_START, copied = 0;   // wbuf holds the image's bytes [wat, wat + wlen)
    const uint8_t *e = NULL;
    for (uint32_t k = 0; k < b->nu; k++) {
        uint32_t i = b->order[k];
        e = file_at(n, b->file[i]);
        uint64_t size = rd64(e + 8), src = rd64(e + 16), stored = rd64(e + 24), dst = DATA_START + b->file_off[i];
        uint64_t gap = dst - (wat + wlen);
        bool packed = e[0x40] == CODEC_ZSTD;
        bool big = size > CHUNK / 2 || (packed && stored > CHUNK);
        if (packed && !dctx_ready(n)) goto nomem;
        if (wlen + gap + (big ? 0 : size) > CHUNK) {
            if (!put(w, wat, wbuf, (size_t)wlen)) goto write_failed;
            wat += wlen;
            wlen = 0;
        }
        memset(wbuf + wlen, 0, (size_t)gap);
        wlen += gap;
        FastSha256 h;
        fsha256_init(&h);
        if (!big) {
            if (!rd(n, src, packed ? rbuf : wbuf + wlen, (size_t)(packed ? stored : size))) goto read_failed;
            if (packed) {
                size_t got = ZSTD_decompressDCtx(n->dctx, wbuf + wlen, (size_t)size, rbuf, (size_t)stored);
                if (ZSTD_isError(got) && unpack_error(got) == PUT_NOMEM) goto nomem;
                if (ZSTD_isError(got) || got != size) goto unpack_failed;
            }
            fsha256_update(&h, wbuf + wlen, (size_t)size);
            wlen += size;
        } else {
            if (wlen && !put(w, wat, wbuf, (size_t)wlen)) goto write_failed;
            for (uint64_t at = 0; !packed && at < size;) {
                size_t len = size - at < CHUNK ? (size_t)(size - at) : CHUNK;
                if (!rd(n, src + at, rbuf, len)) goto read_failed;
                fsha256_update(&h, rbuf, len);
                if (!put(w, dst + at, rbuf, len)) goto write_failed;
                at += len;
                if (!tick(pr, len, "Copying the game data", copied + at, b->data_size)) goto stopped;
            }
            switch (packed ? put_packed(n, e, w, dst, rbuf, &h, pr, copied, b->data_size) : PUT_OK) {
            case PUT_OK: break;
            case PUT_READ: goto read_failed;
            case PUT_WRITE: goto write_failed;
            case PUT_NOMEM: goto nomem;
            case PUT_STOPPED: goto stopped;
            default: goto unpack_failed;
            }
            wat = dst + size;
            wlen = 0;
        }
        uint8_t digest[32];
        fsha256_final(&h, digest);
        if (memcmp(digest, e + 0x20, 32)) {
            damaged(n, e, "in the .nup fails its checksum: the dump is damaged. Dump or download it again", err, errn);
            return false;
        }
        copied += size;
        if (!big && !tick(pr, size, "Copying the game data", copied, b->data_size)) goto stopped;
    }
    // the rest of the data area, then the tables
    if (wlen + (data_end - (wat + wlen)) > CHUNK) {
        if (!put(w, wat, wbuf, (size_t)wlen)) goto write_failed;
        wat += wlen;
        wlen = 0;
    }
    memset(wbuf + wlen, 0, (size_t)(data_end - (wat + wlen)));
    wlen = data_end - wat;
    if (wlen && !put(w, wat, wbuf, (size_t)wlen)) goto write_failed;
    if (!put(w, data_end, b->tail, b->tail_size)) goto write_failed;
    return true;
read_failed:
    return fail(err, errn, "The game data could not be read from the .nup; the file is cut short or damaged.");
write_failed:
    snprintf(err, errn, "Writing to the SD card failed (%s).", vfs_last_error());
    return false;
stopped:
    return fail(err, errn, "Stopped.");
nomem:
    return fail(err, errn, "Not enough memory to unpack the .nup's game data.");
unpack_failed:
    damaged(n, e, "in the .nup does not unpack: the dump is damaged. Dump or download it again", err, errn);
    return false;
}

bool nup_romfs_write(Nup *n, const NupTitle *t, NupWriteFn write, void *wuser, uint64_t to, uint8_t sha_out[32],
                     NupCopyFn progress, void *puser, char *err, size_t errn) {
    Build b;
    if (!build_plan(n, t, &b, err, errn)) return false;
    uint8_t *wbuf = malloc(CHUNK), *rbuf = malloc(CHUNK);
    FastSha256 whole;
    fsha256_init(&whole);
    Writer w = {write, wuser, to, 0, &whole};
    Progress pr = {.copy = progress, .puser = puser, .total = b.data_size};
    bool ok = wbuf && rbuf ? write_image(n, &b, wbuf, rbuf, &w, &pr, err, errn) : fail(err, errn, "Not enough memory.");
    if (ok && w.next != b.total) ok = fail(err, errn, "Internal error: the RomFS image came out at the wrong size.");
    if (ok) fsha256_final(&whole, sha_out);
    free(wbuf);
    free(rbuf);
    build_free(&b);
    return ok;
}

static int wb_sink(void *user, uint64_t off, const void *buf, size_t n) {
    return wb_write((Wb *)user, off, buf, n) ? 0 : -1;
}

bool nup_romfs(Nup *n, const NupTitle *t, const char *path, ProgressFn cb, RomfsResult *out, char *err, size_t errn) {
    memset(out, 0, sizeof(*out));
    Build b;
    if (!build_plan(n, t, &b, err, errn)) return false;
    VfsFile *f = NULL;
    Wb *wb = NULL;
    uint8_t *wbuf = malloc(CHUNK), *rbuf = malloc(CHUNK);
    bool ok = false, created = false;
    Progress pr = {.cb = cb, .total = b.data_size};
    if (!wbuf || !rbuf) {
        fail(err, errn, "Not enough memory.");
        goto done;
    }
    out->size = b.total;
    out->patched = t->update;
    vfs_delete(VFS_SD, path);
    if (vfs_create(VFS_SD, path, (int64_t)b.total) != 0) {
        snprintf(err, errn, "SeedSwap could not create a %.2f GB file on the SD card (%s).", (double)b.total / 1e9,
                 vfs_last_error());
        goto done;
    }
    created = true;
    if (!(f = vfs_open(VFS_SD, path, true))) {
        snprintf(err, errn, "SeedSwap could not open %s for writing (%s).", path, vfs_last_error());
        goto done;
    }
    if (!(wb = wb_start(wb_vfs_write, f, vfs_last_error, CHUNK))) {
        fail(err, errn, "Not enough memory.");
        goto done;
    }
    wb_sample(wb, WB_SPOT_EVERY, WB_SPOT_LEN);
    out->threaded = wb_threaded(wb);

    // 1. the image, front to back, written behind: every file checked against its SHA-256 as it is read, the
    // whole image's SHA-256 taken on the way
    FastSha256 whole;
    fsha256_init(&whole);
    Writer w = {wb_sink, wb, 0, 0, &whole};
    uint64_t t0 = plat_ms();
    if (!write_image(n, &b, wbuf, rbuf, &w, &pr, err, errn)) {
        if (wb_failed(wb)) snprintf(err, errn, "Writing to the SD card failed (%s).", wb_error(wb));
        goto done;
    }
    if (w.next != b.total) {
        fail(err, errn, "Internal error: the RomFS image came out at the wrong size.");
        goto done;
    }
    if (!wb_finish(wb) || vfs_flush(f) != 0) goto write_failed;
    vfs_close(f);
    f = NULL;
    fsha256_final(&whole, out->sha256);
    out->sha_known = true;
    out->ms = plat_ms() - t0;
    out->wait_ms = wb_wait_ms(wb);

    // 2. the card: the size, then the samples taken while writing read back
    f = vfs_open(VFS_SD, path, false);
    if (!f || vfs_size(f) != (int64_t)b.total) {
        fail(err, errn, "The game data file on the SD card does not have the size it was written with.");
        goto done;
    }
    uint64_t bad = 0;
    int c = wb_check(wb, wb_vfs_read, f, &bad);
    if (c < 0) {
        snprintf(err, errn, "Reading the game data back from the SD card failed (%s).", vfs_last_error());
        goto done;
    }
    if (c > 0) {
        snprintf(err, errn, "The game data read back from the SD card differs from what was written (near %.2f GB): the "
                 "SD card may be damaged.", (double)bad / 1e9);
        goto done;
    }
    out->card_checked = (uint64_t)wb_samples(wb) * WB_SPOT_LEN;
    out->levels = 0;
    out->from_patch = t->update ? b.data_size : 0;
    out->from_base = t->update ? 0 : b.data_size;
    ok = true;
    goto done;
write_failed:
    snprintf(err, errn, "Writing to the SD card failed (%s).", wb_failed(wb) ? wb_error(wb) : vfs_last_error());
done:
    wb_free(wb);   // before the file: the writer may still hold it
    if (f) vfs_close(f);
    if (!ok && created) vfs_delete(VFS_SD, path);
    free(wbuf);
    free(rbuf);
    build_free(&b);
    return ok;
}
