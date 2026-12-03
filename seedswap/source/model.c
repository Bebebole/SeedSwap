// SPDX-License-Identifier: GPL-2.0-only
#include "model.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "compat_words.h"
#include "home.h"
#include "nsp.h"
#include "sigcmd.h"
#include "stage.h"
#include "users.h"

static bool compat_paths(const Library *L, const Game *g, char *exefs, size_t en, char *gdir, size_t gn);

bool uid_protected(const Uid *u) { return users_protected(u); }

static void load_icon(Game *g, const char *dir) {
    char path[256];
    snprintf(path, sizeof(path), "%s/icon.jpg", dir);
    void *blob;
    size_t len;
    if (!read_blob(VFS_SD, path, 512 * 1024, &blob, &len)) return;
    Image full;
    if (img_decode_jpeg(blob, (int)len, &full)) {
        img_scale(&full, 72, 72, &g->icon_small);
        img_scale(&full, 176, 176, &g->icon_big);
        img_free(&full);
    }
    free(blob);
}

static void slot_path(const Library *L, const char *id, char *out, size_t n) {
    snprintf(out, n, "%s/%s/%s", SAVES_DIR, id, L->play_user_hex);
}

static void load_slot(Library *L, Game *g) {
    if (!L->play_user_set) return;
    char p[256];
    slot_path(L, g->id, p, sizeof(p));
    bool dir = false;
    if (vfs_stat(VFS_SD, p, &dir, NULL) == 0 && dir) {
        g->slot = true;
        tree_stats(VFS_SD, p, &g->slot_stats);
    }
}

static int cmp_games(const void *a, const void *b) {
    const Game *x = a, *y = b;
    if (x->builtin != y->builtin) return x->builtin ? 1 : -1;
    return strcmp(x->name, y->name);
}

int64_t version_code_from_text(const char *text) {
    const char *last = strrchr(text, ' ');  // "update v1507328": the number is the last word
    if (last) text = last + 1;
    if (*text == 'v' || *text == 'V') text++;
    if (!*text) return -1;
    int64_t value = 0;
    for (const char *p = text; *p; p++) {
        if (*p < '0' || *p > '9' || value > INT64_MAX / 16) return -1;  // "1.0.0" is a display version
        value = value * 10 + (*p - '0');
    }
    return value;
}

VersionRelation lib_version_relation(const Game *g, int64_t candidate) {
    if (g->version_code < 0 || candidate < 0) return VER_UNKNOWN;
    return candidate > g->version_code ? VER_NEWER : candidate == g->version_code ? VER_SAME : VER_OLDER;
}

static int cmp_backups(const void *a, const void *b) { return strcmp(((const Backup *)b)->dir, ((const Backup *)a)->dir); }

void lib_free(Library *L) {
    for (int i = 0; i < L->count; i++) {
        img_free(&L->games[i].icon_small);
        img_free(&L->games[i].icon_big);
    }
    memset(L, 0, sizeof(*L));
}

int lib_active(const Library *L) {
    for (int i = 0; i < L->count; i++)
        if (L->games[i].active) return i;
    return -1;
}

static void load_backups(Library *L) {
    L->backup_count = 0;
    VfsEntry *e;
    int n;
    if (vfs_list(VFS_SD, BACKUPS_DIR, &e, &n) != 0) return;
    for (int i = 0; i < n && L->backup_count < MAX_BACKUPS; i++) {
        if (!e[i].is_dir) continue;
        Backup *b = &L->backups[L->backup_count++];
        memset(b, 0, sizeof(*b));
        snprintf(b->dir, sizeof(b->dir), "%s", e[i].name);
        // <yyyymmddThhmmss>-<game id>-<uid 8>
        char stamp[24] = {0};
        sscanf(e[i].name, "%15[^-]-%23[^-]", stamp, b->game);
        if (strlen(stamp) == 15 && stamp[8] == 'T')
            snprintf(b->when, sizeof(b->when), "%.4s-%.2s-%.2s %.2s:%.2s", stamp, stamp + 4, stamp + 6, stamp + 9, stamp + 11);
        else snprintf(b->when, sizeof(b->when), "%s", stamp);
        char p[256];
        snprintf(p, sizeof(p), "%s/%s", BACKUPS_DIR, e[i].name);
        tree_stats(VFS_SD, p, &b->st);
    }
    free(e);
    qsort(L->backups, (size_t)L->backup_count, sizeof(Backup), cmp_backups);
}

static void builtin_id(const Host *h, char *out, size_t n) {
    if (h->id == SEEDSOW_TITLE) snprintf(out, n, SEEDSOW_ID);
    else snprintf(out, n, HOST_ID_PREFIX "%s", h->hex);
}

// state.ini: host=<the host shown>, active=<Seedsow's game>, active.<host>=<another host's game>
static void read_state(Library *L) {
    char *state = read_text(VFS_SD, STATE_INI, 8192);
    char v[24], key[32];
    L->host = 0;
    L->host_chosen = false;
    if (state && ini_get(state, "host", v, sizeof(v)) && strlen(v) == 16) {
        int i = hosts_find(&L->hs, strtoull(v, NULL, 16));
        if (i >= 0) { L->host = i; L->host_chosen = true; }
    }
    for (int i = 0; state && i < L->hs.count; i++) {
        Host *h = &L->hs.list[i];
        if (h->id == SEEDSOW_TITLE) snprintf(key, sizeof(key), "active");
        else snprintf(key, sizeof(key), "active.%s", h->hex);
        ini_get(state, key, h->active_id, sizeof(h->active_id));
    }
    free(state);
    // no host picked yet: one that holds a game counts as picked; an image without host slots has
    // only Seedsow; otherwise the user picks (Hosts, -)
    for (int i = 0; !L->host_chosen && i < L->hs.count; i++)
        if (L->hs.list[i].active_id[0]) { L->host = i; L->host_chosen = true; }
    if (!L->hs.ini && (!L->hs.klfs_on || L->hs.klfs_s1)) L->host_chosen = true;
}

// The game an older SeedSwap left in its loader's folder for the host comes along to kaiHEN's folder, once
// kaiHEN serves the host: until then the old loader may still be what runs it.
static void host_follow(const Host *h) {
    char other[64], id[24];
    if (!h->klfs || !h->active_id[0]) return;
    builtin_id(h, id, sizeof(id));
    if (!strcmp(h->active_id, id)) return;
    snprintf(other, sizeof(other), LEGACY_HOST_DIRS "/%s", h->hex);
    static const char *FILES[] = {"exefs.nsp", "romfs.bin"};
    bool d = false;
    for (int i = 0; i < 2; i++) {
        char a[128], b[128];
        snprintf(a, sizeof(a), "%s/%s", other, FILES[i]);
        snprintf(b, sizeof(b), "%s/%s", h->dir, FILES[i]);
        if (vfs_stat(VFS_SD, a, &d, NULL) != 0 || vfs_stat(VFS_SD, b, &d, NULL) == 0) continue;
        mkdirs(VFS_SD, h->dir);
        if (vfs_rename(VFS_SD, a, b) != 0) {
            app_log("ERROR host %s: %s could not be moved to %s: %s", h->hex, a, h->dir, vfs_last_error());
            continue;
        }
        app_log("host %s: %s moved to %s", h->hex, a, h->dir);
    }
}

// What kaiHEN needs beside a game's files in a host's folder: romfs.replace, so the game's image is the whole
// RomFS, and exefs/main.npdm, the host's NPDM with the game's process fields. Without the host's NPDM the
// game runs with the host's own fields. A kaiHEN before level 3 reads neither file.
static void host_dress(const Host *h) {
    char exefs[128], err[200];
    uint8_t *host = NULL, *game = NULL, *made = NULL;
    size_t hn = 0, gn = 0;
    if (!klfs_set_replace(h->dir, true)) app_log("ERROR host %s: romfs.replace could not be made", h->hex);
    snprintf(exefs, sizeof(exefs), "%s/exefs.nsp", h->dir);
    bool have = h->npdm && hosts_npdm(h, &host, &hn, err, sizeof(err)) && exefs_read_npdm(exefs, &game, &gn) &&
                npdm_for_game(host, hn, game, gn, &made);
    if (!klfs_set_npdm(h->dir, have ? made : NULL, have ? hn : 0))
        app_log("ERROR host %s: exefs/main.npdm could not be %s", h->hex, have ? "written" : "removed");
    free(host);
    free(game);
    free(made);
}

// A host back to itself: SeedSwap's two files go, the host's own loose mods come back.
static void host_undress(const Host *h) {
    char err[200];
    klfs_set_replace(h->dir, false);
    klfs_set_npdm(h->dir, NULL, 0);
    klfs_park_own(h->dir, false, err, sizeof(err));
}

// A host this start doesn't list keeps its line (state.ini is the only record of which game is in its folder):
// a card set up again without the old loader's hosts.ini once lost SmileBASIC 4's game that way. A host just
// taken off the list (forget) loses its line.
static bool write_state(const Library *L, uint64_t forget) {
    char st[1600], when[32], v[24] = "";
    char *old = read_text(VFS_SD, STATE_INI, 8192);
    plat_now(when, sizeof(when), false);
    int si = hosts_find(&L->hs, SEEDSOW_TITLE);
    if (si < 0 && old) ini_get(old, "active", v, sizeof(v));
    size_t k = (size_t)snprintf(st, sizeof(st), "active=%s\n", si >= 0 ? L->hs.list[si].active_id : v);
    for (int i = 0; i < L->hs.count && k < sizeof(st); i++)
        if (L->hs.list[i].id != SEEDSOW_TITLE && L->hs.list[i].active_id[0])
            k += (size_t)snprintf(st + k, sizeof(st) - k, "active.%s=%s\n", L->hs.list[i].hex, L->hs.list[i].active_id);
    for (const char *p = old; p && *p && k < sizeof(st);) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len && p[len - 1] == '\r') len--;
        char hex[17] = "";
        if (len > 24 && len < 64 && !strncmp(p, "active.", 7) && p[23] == '=') memcpy(hex, p + 7, 16);
        char *end = NULL;
        uint64_t id = hex[0] ? strtoull(hex, &end, 16) : 0;
        if (id && end == hex + 16 && id != forget && hosts_find(&L->hs, id) < 0)
            k += (size_t)snprintf(st + k, sizeof(st) - k, "%.*s\n", (int)len, p);
        p = eol ? eol + 1 : NULL;
    }
    free(old);
    if (k < sizeof(st) && L->host_chosen) k += (size_t)snprintf(st + k, sizeof(st) - k, "host=%s\n", L->hs.list[L->host].hex);
    if (k < sizeof(st)) snprintf(st + k, sizeof(st) - k, "changed=%s\nby=SeedSwap\n", when);
    return write_text(VFS_SD, STATE_INI, st);
}

// ---- the old loader's files (SeedSwap 1.1.0 and older), removed once nothing reads them any more
// The release put SD:/kaihen/s2_ml.lua (it starts the loader and keeps LayeredFS off) and SD:/kaihen/ml/
// (the loader, its install image and hosts.ini) on the card; the loader then kept its hosts' games, host files,
// HOME code data and logs in SD:/ns2jb-modloader/, and SeedSwap its install backups in SD:/seedswap/install-backups.
// SeedSwap 1.2.0 takes over what it needs first: hosts.ini's hosts into kaihen-hosts.ini, the hosts' games into
// kaiHEN's folders (host_follow), the HOME code data into code_verification.bin (home_adopt). Anything else in
// /ns2jb-modloader (another modloader's mods) stays, and so does a game that hasn't moved yet.

// What this start's cleanup deleted and kept, for the dialog (lib_cleanup_note). Only a start that deleted
// something says anything; what stays is said with it.
static char g_clean_deleted[700], g_clean_kept[700];

static void clean_note(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void clean_note(char *buf, size_t n, const char *fmt, ...) {
    size_t k = strlen(buf);
    if (k + 8 >= n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + k, n - k, fmt, ap);
    va_end(ap);
}

static void kaihen_text_update(void);

static bool rmtree_logged(const char *path) {
    bool d = false;
    if (vfs_stat(VFS_SD, path, &d, NULL) != 0) return true;
    if ((d ? vfs_rmtree(VFS_SD, path) : vfs_delete(VFS_SD, path)) != 0) {
        app_log("ERROR old loader: %s could not be deleted: %s", path, vfs_last_error());
        clean_note(g_clean_kept, sizeof(g_clean_kept), "SD:%s (could not be deleted)\n", path);
        return false;
    }
    app_log("old loader: %s deleted", path);
    clean_note(g_clean_deleted, sizeof(g_clean_deleted), "SD:%s\n", path);
    return true;
}

const char *lib_cleanup_note(void) {
    static char note[1400];
    note[0] = 0;
    if (!g_clean_deleted[0]) return note;
    snprintf(note, sizeof(note), "Deleted:\n%s%s%s", g_clean_deleted, g_clean_kept[0] ? "\nKept:\n" : "", g_clean_kept);
    size_t k = strlen(note);
    while (k && note[k - 1] == '\n') note[--k] = 0;
    return note;
}

void lib_cleanup_note_clear(void) { g_clean_deleted[0] = g_clean_kept[0] = 0; }

static void rmdir_if_empty(const char *path) {
    VfsEntry *e = NULL;
    int n = 0;
    if (vfs_list(VFS_SD, path, &e, &n) != 0) return;
    free(e);
    if (!n) rmtree_logged(path);
}

// hosts.ini's hosts into kaihen-hosts.ini: true when every one is there (or there was none)
static bool legacy_hosts_kept(void) {
    char *ini = read_text(VFS_SD, LEGACY_HOSTS_INI, 16384);
    bool ok = true;
    for (const char *p = ini; p && *p;) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len && p[len - 1] == '\r') len--;
        if (len == 21 && !strncmp(p, "host=", 5)) {
            char hex[17];
            memcpy(hex, p + 5, 16);
            hex[16] = 0;
            char *end = NULL;
            uint64_t id = strtoull(hex, &end, 16);
            if (end == hex + 16 && id && !klfs_hosts_add(id)) {
                app_log("old loader: host %s from hosts.ini could not be kept; SD:/kaihen/ml stays", hex);
                if (ok) clean_note(g_clean_kept, sizeof(g_clean_kept), "SD:/kaihen/ml (host %s isn't in SeedSwap's "
                                   "list yet)\n", hex);
                ok = false;
            }
        }
        p = eol ? eol + 1 : NULL;
    }
    free(ini);
    return ok;
}

static void old_loader_cleanup(Library *L) {
    // the loader's start file: SeedSwap 1.2.0 never uses the loader, and while it is there LayeredFS stays off.
    // Gone, it still holds LayeredFS off until the console restarts (the library is loaded again meanwhile).
    static bool removed;
    if (L->old_loader && rmtree_logged(OLD_LOADER)) removed = true;
    if (removed) L->old_loader = L->old_loader_gone = true;
    // the rest only once kaiHEN serves Switch 1 and Switch 2 hosts (level 2), so everything has moved over
    if (L->old_loader || klfs_level() < 2) {
        bool d = false;
        if (vfs_stat(VFS_SD, "/ns2jb-modloader", &d, NULL) == 0 || vfs_stat(VFS_SD, "/kaihen/ml", &d, NULL) == 0)
            clean_note(g_clean_kept, sizeof(g_clean_kept), "The loader's other files, until kaiHEN's LayeredFS "
                       "is on (kaiHEN 20261128.1 or newer)\n");
        return;
    }
    rmtree_logged(OLD_LOADER ".off");
    bool d = false;
    if (vfs_stat(VFS_SD, "/kaihen/ml", &d, NULL) == 0 && legacy_hosts_kept()) rmtree_logged("/kaihen/ml");
    for (int i = 0; i < L->hs.count; i++) {   // a host's old folder, once its game has moved (host_follow)
        char p[64];
        snprintf(p, sizeof(p), LEGACY_HOST_DIRS "/%s", L->hs.list[i].hex);
        rmdir_if_empty(p);
    }
    for (int s = 1; s <= 9; s++) {             // the old install image's spare host slots
        char p[64];
        snprintf(p, sizeof(p), LEGACY_HOST_DIRS "/01ffffffffff%d000", s);
        rmdir_if_empty(p);
    }
    rmtree_logged("/ns2jb-modloader/hosts");
    rmtree_logged("/ns2jb-modloader/logs");
    if (!home_old_codeinfo_needed()) rmtree_logged(HOME_OLD_CODEINFO_DIR);
    else if (vfs_stat(VFS_SD, HOME_OLD_CODEINFO_DIR, &d, NULL) == 0)
        clean_note(g_clean_kept, sizeof(g_clean_kept), "SD:" HOME_OLD_CODEINFO_DIR " (games on HOME still use it)\n");
    rmdir_if_empty(LEGACY_HOST_DIRS);
    rmdir_if_empty("/ns2jb-modloader");
    if (vfs_stat(VFS_SD, "/ns2jb-modloader", &d, NULL) == 0)
        clean_note(g_clean_kept, sizeof(g_clean_kept), "SD:/ns2jb-modloader (other files are in it: games not "
                   "moved yet, or another modloader's mods)\n");
    char old_backups[SS_PATH_MAX + 20];
    snprintf(old_backups, sizeof(old_backups), "%s/install-backups", SS_ROOT);
    rmtree_logged(old_backups);
}

// ---- which kaiHEN runs, for the Log tab: its HEN's size names the release; the level says the rest
static char g_kaihen_text[96];

static void kaihen_text_update(void) {
    static const struct { int64_t size; const char *name; } HENS[] = {
        {213444, "20261128"}, {213395, "20261128.1"}, {227537, "20261128.1 with PR 34"}, {224304, "20261201"},
        {224355, "20261201.1"},
    };
    int level = klfs_level();
    const char *name = NULL;
    int64_t size = -1;
    if (level >= 0 && vfs_stat(VFS_SD, "/kaihen/bin/hen/main", NULL, &size) == 0)
        for (size_t i = 0; i < sizeof(HENS) / sizeof(*HENS); i++)
            if (HENS[i].size == size) name = HENS[i].name;
    char kai[48];
    if (level < 0) snprintf(kai, sizeof(kai), "kaiHEN isn't running");
    else if (name) snprintf(kai, sizeof(kai), "kaiHEN %s", name);
    else snprintf(kai, sizeof(kai), "kaiHEN%s", level >= 3 ? " 20261201 or newer" : "");
    const char *sig = "";
    // a plugin already on the card becomes this build (before SIGCMD_VERSION 4 it could hang kaiHEN); kaiHEN
    // starts the new one at its next start
    static bool plugin_checked;
    if (level >= 0 && !plugin_checked && vfs_stat(VFS_SD, SIGCMD_PLUGIN_FILE, NULL, NULL) == 0) {
        plugin_checked = true;
        int put = plat_signature_plugin_install();
        if (put > 0) app_log("signature plugin: SD:" SIGCMD_PLUGIN_FILE " replaced with this build");
        else if (put < 0) app_log("ERROR signature plugin: SD:" SIGCMD_PLUGIN_FILE " not replaced: %s", vfs_last_error());
    }
    if (level >= 0) {
        SigSource src = plat_signature_source();
        int on = src == SIGSRC_HEN || src == SIGSRC_PLUGIN ? plat_signature_patches() : -1;
        sig = src == SIGSRC_HEN ? (on == 1 ? ", signature patches on" : ", signature patches off")
            : src == SIGSRC_PLUGIN ? (on == 1 ? ", signature patches on (plugin)" : ", signature patches off (plugin)")
            : src == SIGSRC_PLUGIN_OLD_HEN ? ", plugin needs kaiHEN 20261201.1"
            : src == SIGSRC_PLUGIN_NO_FS ? ", plugin not working"
            : src == SIGSRC_PLUGIN_OUTDATED ? ", old plugin running" : "";
    }
    snprintf(g_kaihen_text, sizeof(g_kaihen_text), "%s%s%s", kai, level == 0 ? ", LayeredFS off" : "", sig);
    static char logged[96];
    if (strcmp(logged, g_kaihen_text)) {
        app_log("%s", g_kaihen_text);
        snprintf(logged, sizeof(logged), "%s", g_kaihen_text);
    }
}

const char *lib_kaihen_text(void) { return g_kaihen_text; }

const char *lib_klfs_off(const Library *L) {
    if (L->old_loader_gone)
        return "SeedSwap removed its old loader (SD:" OLD_LOADER "). Restart the console to turn kaiHEN's "
               "LayeredFS on.";
    if (L->old_loader)
        return "SeedSwap's old loader is still on the SD card and keeps kaiHEN's LayeredFS off. Delete "
               "SD:" OLD_LOADER " and restart.";
    return "kaiHEN's LayeredFS isn't on. SeedSwap needs kaiHEN 20261128.1 or newer; "
           "SD:/kaihen/layeredfs/status.txt says why it's off.";
}

const Host *lib_host(const Library *L) { return &L->hs.list[L->host]; }

const Host *lib_game_host(const Library *L, const Game *g) {
    return g->host >= 0 && g->host < L->hs.count ? &L->hs.list[g->host] : NULL;
}

// The program in a folder's exefs.nsp (its main.npdm's ACI0), 0 when it can't be read.
static uint64_t folder_program(const char *dir) {
    char exefs[128];
    uint8_t *npdm = NULL;
    size_t n = 0;
    snprintf(exefs, sizeof(exefs), "%s/exefs.nsp", dir);
    uint64_t id = exefs_read_npdm(exefs, &npdm, &n) ? npdm_program(npdm, n) : 0;
    free(npdm);
    return id;
}

// game.ini's romfs_size and exefs_size follow the game's files: mods built in make them bigger, and SeedSwap
// knows the game in a host's folder by them.
static void record_sizes(Game *g, int64_t romfs, int64_t exefs) {
    if (romfs < 0 || exefs < 0 || (g->romfs_size == romfs && g->exefs_size == exefs)) return;
    char p[200], v[32];
    snprintf(p, sizeof(p), "%s/%s/game.ini", GAMES_DIR, g->id);
    char *ini = read_text(VFS_SD, p, 16384);
    if (!ini) {   // its game.ini was lost: a new one with what is known
        char head[100];
        snprintf(head, sizeof(head), "id=%s\n", g->id);
        if (g->title_id) snprintf(head + strlen(head), sizeof(head) - strlen(head), "title_id=%016llx\n",
                                  (unsigned long long)g->title_id);
        ini = strdup(head);
        app_log("%s: game.ini was missing, a new one written", g->id);
    }
    if (ini) {
        snprintf(v, sizeof(v), "%lld", (long long)romfs);
        ini_text_set(&ini, "romfs_size", v);
        snprintf(v, sizeof(v), "%lld", (long long)exefs);
        ini_text_set(&ini, "exefs_size", v);
        if (!ini || !write_text(VFS_SD, p, ini)) app_log("ERROR %s: game.ini could not be written", g->id);
        free(ini);
    }
    g->romfs_size = romfs;
    g->exefs_size = exefs;
}

static void record_folder_sizes(Game *g, const char *dir) {
    char p[160];
    int64_t rs = -1, es = -1;
    snprintf(p, sizeof(p), "%s/romfs.bin", dir);
    vfs_stat(VFS_SD, p, NULL, &rs);
    snprintf(p, sizeof(p), "%s/exefs.nsp", dir);
    vfs_stat(VFS_SD, p, NULL, &es);
    record_sizes(g, rs, es);
}

// Another host's state.ini line names the game: its files are there, not in host hi's folder.
static bool named_elsewhere(const Library *L, int hi, const char *id) {
    for (int k = 0; k < L->hs.count; k++)
        if (k != hi && !strcmp(L->hs.list[k].active_id, id)) return true;
    return false;
}

// What lib_load says about a host's folder goes in the log once, not at every reload.
static void host_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void host_note(const char *fmt, ...) {
    static char last[400];
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (strcmp(line, last)) app_log("%s", line);
    snprintf(last, sizeof(last), "%s", line);
}

void lib_load(Library *L) {
    lib_free(L);
    mkdirs(VFS_SD, GAMES_DIR);
    bool od = false;
    L->old_loader = vfs_stat(VFS_SD, OLD_LOADER, &od, NULL) == 0;
    // the hosts, and what the console and kaiHEN give of their NPDMs
    hosts_load(&L->hs);
    hosts_import(&L->hs);
    for (int i = 0; i < L->hs.count; i++) hosts_request(&L->hs.list[i]);
    read_state(L);
    for (int i = 0; i < L->hs.count; i++) host_follow(&L->hs.list[i]);
    save_set_title(L->hs.list[L->host].id);
    // the play user: config.ini; never the user SeedSwap runs on
    users_load(L);
    home_adopt();
    old_loader_cleanup(L);
    kaihen_text_update();

    // games parked or described under /seedswap/games/<id>/
    VfsEntry *e;
    int n;
    if (vfs_list(VFS_SD, GAMES_DIR, &e, &n) == 0) {
        for (int i = 0; i < n && L->count < MAX_GAMES - 1 - HOSTS_MAX; i++) {
            if (!e[i].is_dir) continue;
            Game *g = &L->games[L->count++];
            memset(g, 0, sizeof(*g));
            g->host = -1;
            char dir[256], p[300];
            snprintf(dir, sizeof(dir), "%s/%s", GAMES_DIR, e[i].name);
            snprintf(g->id, sizeof(g->id), "%s", e[i].name);
            snprintf(p, sizeof(p), "%s/game.ini", dir);
            char *ini = read_text(VFS_SD, p, 16384);
            if (ini) {
                ini_get(ini, "name", g->name, sizeof(g->name));
                ini_get(ini, "publisher", g->publisher, sizeof(g->publisher));
                ini_get(ini, "version", g->version, sizeof(g->version));
                ini_get(ini, "status", g->status, sizeof(g->status));
                ini_get(ini, "notes", g->notes, sizeof(g->notes));
                ini_get(ini, "source", g->source, sizeof(g->source));
                ini_get(ini, "added", g->added, sizeof(g->added));
                char tid[24];
                if (ini_get(ini, "title_id", tid, sizeof(tid)) && tid[0]) g->title_id = strtoull(tid, NULL, 16);
                g->romfs_size = ini_get_i64(ini, "romfs_size", -1);
                g->exefs_size = ini_get_i64(ini, "exefs_size", -1);
                // version_code is written by prepare_game.py; older entries only have "v<number>"
                g->version_code = ini_get_i64(ini, "version_code", version_code_from_text(g->version));
                ini_get(ini, "previous_version", g->prev_version, sizeof(g->prev_version));
                ini_get(ini, "dlc", g->dlc, sizeof(g->dlc));
                ini_get(ini, "dlc_names", g->dlc_names, sizeof(g->dlc_names));
                char words[96] = "";
                ini_get(ini, "compat_words", words, sizeof(words));
                g->has_compat_words = cw_ini_parse(words, g->compat_words);
                g->save_need = ini_get_i64(ini, "save_size", 0);
                g->journal_need = ini_get_i64(ini, "save_journal", 0);
                free(ini);
            } else {   // no game.ini: what its files are is unknown
                g->version_code = -1;
                g->romfs_size = g->exefs_size = -1;
            }
            if (!g->title_id && strlen(g->id) == 16) g->title_id = strtoull(g->id, NULL, 16);  // ids are program ids
            if (!lib_name_ok(g->name)) {   // a dump without one, or names packed as SeedSwap did not read them yet
                const char *console = g->title_id ? lib_console_name(g->title_id) : "";
                snprintf(g->name, sizeof(g->name), "%s", console[0] ? console : g->id);
            }
            int64_t rs = -1, es = -1;
            bool d = false;
            snprintf(p, sizeof(p), "%s/romfs.bin", dir);
            bool has_r = vfs_stat(VFS_SD, p, &d, &rs) == 0;
            snprintf(p, sizeof(p), "%s/exefs.nsp", dir);
            bool has_e = vfs_stat(VFS_SD, p, &d, &es) == 0;
            g->parked = has_r && has_e;
            if (g->parked) { g->romfs_size = rs; g->exefs_size = es; }
            snprintf(p, sizeof(p), "%s/" DLC_KEPT_IMAGE, dir);
            g->dlc_removable = g->dlc[0] && vfs_stat(VFS_SD, p, &d, NULL) == 0;
            load_icon(g, dir);
            load_slot(L, g);
        }
        free(e);
    }

    // the hosts' folders
    bool d = false, found = false;
    for (int hi = 0; hi < L->hs.count; hi++) {
        Host *h = &L->hs.list[hi];
        char pr[96], pe[96];
        snprintf(pr, sizeof(pr), "%s/romfs.bin", h->dir);
        snprintf(pe, sizeof(pe), "%s/exefs.nsp", h->dir);
        h->overlay_present = vfs_stat(VFS_SD, pr, &d, &h->overlay_romfs) == 0 && vfs_stat(VFS_SD, pe, &d, &h->overlay_exefs) == 0;
        if (!h->overlay_present) {
            char e2[200];
            klfs_set_npdm(h->dir, NULL, 0);
            klfs_park_own(h->dir, false, e2, sizeof(e2));
            continue;
        }
        Game *act = NULL;
        for (int i = 0; i < L->count; i++)
            if (!strcmp(L->games[i].id, h->active_id) && !L->games[i].parked && L->games[i].host < 0 && !L->games[i].unknown)
                act = &L->games[i];
        // the game state.ini names, when the folder's files are its: their sizes, or (mods built in change
        // them) the program in exefs.nsp
        uint64_t program = 0;
        if (act && act->romfs_size >= 0 && act->romfs_size != h->overlay_romfs) {
            program = folder_program(h->dir);
            // games converted before 1.2.0 carry the host's NPDM
            if (program && (program == act->title_id || program == h->id)) {
                host_note("host %s: %s's romfs.bin is %lld bytes, game.ini said %lld; exefs.nsp is program %016llx, "
                          "so it is that game", h->hex, act->id, (long long)h->overlay_romfs, (long long)act->romfs_size,
                          (unsigned long long)program);
            } else {
                host_note("host %s: state.ini names %s, but romfs.bin in %s is %lld bytes (game.ini says %lld) and "
                          "exefs.nsp is program %016llx", h->hex, act->id, h->dir, (long long)h->overlay_romfs,
                          (long long)act->romfs_size, (unsigned long long)program);
                act = NULL;
            }
        }
        // state.ini doesn't name it (its line was lost): the one library game without files that has the sizes of
        // the folder's two files, else the one whose program is in exefs.nsp
        for (int pass = 0; pass < 2 && !act; pass++) {
            if (pass == 1 && !program) program = folder_program(h->dir);
            Game *only = NULL;
            int matches = 0;
            for (int i = 0; i < L->count; i++) {
                Game *g = &L->games[i];
                if (g->builtin || g->unknown || g->parked || g->host >= 0 || named_elsewhere(L, hi, g->id)) continue;
                bool same = pass == 0 ? g->romfs_size > 0 && g->romfs_size == h->overlay_romfs &&
                                            (g->exefs_size < 0 || g->exefs_size == h->overlay_exefs)
                                      : program && g->title_id == program;
                if (!same) continue;
                only = g;
                matches++;
            }
            if (matches != 1) continue;
            app_log("host %s: state.ini %s; %s (%s) has the %s of the files in %s, so it is that game", h->hex,
                    h->active_id[0] ? "names a game that isn't there" : "doesn't say which game is in it", only->id,
                    only->name, pass == 0 ? "sizes" : "program", h->dir);
            snprintf(h->active_id, sizeof(h->active_id), "%s", only->id);
            act = only;
            found = true;
        }
        if (act) {
            act->host = hi;
            record_sizes(act, h->overlay_romfs, h->overlay_exefs);
            host_dress(h);
        } else if (L->count < MAX_GAMES - 1) {
            if (!program) program = folder_program(h->dir);
            host_note("host %s: SeedSwap doesn't know the game in %s (state.ini says \"%s\", romfs.bin %lld bytes, "
                      "program %016llx)", h->hex, h->dir, h->active_id, (long long)h->overlay_romfs,
                      (unsigned long long)program);
            Game *g = &L->games[L->count++];
            memset(g, 0, sizeof(*g));
            snprintf(g->id, sizeof(g->id), "unknown");
            g->version_code = -1;
            snprintf(g->name, sizeof(g->name), "Unrecognised game");
            snprintf(g->notes, sizeof(g->notes), "SeedSwap doesn't know the game in %s's folder.", h->name);
            g->romfs_size = h->overlay_romfs;
            g->exefs_size = h->overlay_exefs;
            g->unknown = true;
            g->host = hi;
        }
    }
    if (found) write_state(L, 0);
    Host *H = &L->hs.list[L->host];
    L->overlay_present = H->overlay_present;
    L->overlay_romfs = H->overlay_romfs;
    L->overlay_exefs = H->overlay_exefs;
    snprintf(L->active_id, sizeof(L->active_id), "%s", H->active_id);
    for (int i = 0; i < L->count; i++) L->games[i].active = L->games[i].host == L->host;

    // Nintendo's compatibility patches: what is recorded for each game that has its files here
    L->patcher_present = compat_patcher_present();
    for (int i = 0; i < L->count; i++) {
        Game *g = &L->games[i];
        char exefs[256], gdir[160];
        if (compat_paths(L, g, exefs, sizeof(exefs), gdir, sizeof(gdir))) compat_load(exefs, gdir, &g->compat);
    }

    // the host itself (none until a host is picked)
    if (L->host_chosen) {
        Game *s = &L->games[L->count++];
        Host self = *H;   // a copy: the compiler can't tell the host and the entry apart
        memset(s, 0, sizeof(*s));
        builtin_id(&self, s->id, sizeof(s->id));
        s->version_code = -1;
        snprintf(s->name, sizeof(s->name), "%s", self.name);
        snprintf(s->publisher, sizeof(s->publisher), "the host game");
        snprintf(s->notes, sizeof(s->notes), "The host game. Switch to it to play %s itself.",
                 self.id == SEEDSOW_TITLE ? "Seedsow" : self.name);
        s->builtin = true;
        s->host = L->host;
        s->active = !L->overlay_present;
        load_slot(L, s);
    }

    qsort(L->games, (size_t)L->count, sizeof(Game), cmp_games);

    L->journal_pending = vfs_stat(VFS_SD, JOURNAL_INI, &d, NULL) == 0;
    L->sd_free = vfs_free_space(VFS_SD);

    // which hosts the play user has a save for; the shown host's save
    Uid users[16];
    for (int hi = 0; hi < L->hs.count; hi++) {
        save_set_title(L->hs.list[hi].id);
        int nu = save_list_users(users, 16);
        for (int i = 0; L->play_user_set && i < nu; i++)
            if (!memcmp(users[i].b, L->play_user.b, 16)) L->hs.list[hi].user_save = true;
    }
    save_set_title(H->id);
    L->play_user_has_save = H->user_save;
    if (L->play_user_has_save && save_mount(&L->play_user, false) == 0) {
        L->current_save_ok = tree_stats(VFS_SAVE, "/", &L->current_save);
        save_unmount();
    }
    load_backups(L);
}

// Where a game's exefs.nsp is now (a host's folder or its own) and where SeedSwap keeps its records.
// False for entries that have no files or no program ID of their own.
static bool compat_paths(const Library *L, const Game *g, char *exefs, size_t en, char *gdir, size_t gn) {
    const Host *h = lib_game_host(L, g);
    if (g->builtin || g->unknown || !g->title_id || !(h || g->parked)) return false;
    snprintf(gdir, gn, "%s/%s", GAMES_DIR, g->id);
    if (h) snprintf(exefs, en, "%s/exefs.nsp", h->dir);
    else snprintf(exefs, en, "%s/exefs.nsp", gdir);
    return true;
}

bool lib_compat_wanted(const Library *L, int idx) {
    const Game *g = &L->games[idx];
    char exefs[256], gdir[160];
    return L->patcher_present && compat_paths(L, g, exefs, sizeof(exefs), gdir, sizeof(gdir)) &&
           (g->compat.state == COMPAT_ST_UNKNOWN || g->compat.state == COMPAT_ST_PENDING);
}

bool lib_compat(Library *L, int idx, bool apply, ProgressFn cb, char *err, size_t errn) {
    Game *g = &L->games[idx];
    char exefs[256], gdir[160];
    if (!compat_paths(L, g, exefs, sizeof(exefs), gdir, sizeof(gdir))) {
        snprintf(err, errn, "This entry has no game files of its own on the SD card.");
        return false;
    }
    if (!apply) return compat_run(exefs, gdir, g->title_id, false, &g->compat, cb, err, errn);
    char folder[200];
    snprintf(folder, sizeof(folder), "%.*s", (int)(strlen(exefs) - strlen("/exefs.nsp")), exefs);
    bool code_was_on = false;
    if (!mods_code_off(folder, gdir, &code_was_on, err, errn)) return false;
    bool ok = compat_run(exefs, gdir, g->title_id, true, &g->compat, cb, err, errn);
    char e2[300] = "";
    if (!mods_code_on(folder, gdir, g->title_id, e2, sizeof(e2))) {
        app_log("ERROR mods: the code mods could not be put back after Nintendo's patches: %s", e2);
        if (ok) snprintf(err, errn, "The code mods could not be put back: %s", e2);
        ok = false;
    }
    return ok;
}

bool lib_compat_revert(Library *L, int idx, char *err, size_t errn) {
    Game *g = &L->games[idx];
    char exefs[256], gdir[160];
    if (!compat_paths(L, g, exefs, sizeof(exefs), gdir, sizeof(gdir))) {
        snprintf(err, errn, "This entry has no game files of its own on the SD card.");
        return false;
    }
    char folder[200];
    snprintf(folder, sizeof(folder), "%.*s", (int)(strlen(exefs) - strlen("/exefs.nsp")), exefs);
    bool code_was_on = false;
    if (!mods_code_off(folder, gdir, &code_was_on, err, errn)) return false;
    bool ok = compat_revert(exefs, gdir, &g->compat, err, errn);
    char e2[300] = "";
    if (!mods_code_on(folder, gdir, g->title_id, e2, sizeof(e2))) {
        app_log("ERROR mods: the code mods could not be put back: %s", e2);
        if (ok) snprintf(err, errn, "The code mods could not be put back: %s", e2);
        ok = false;
    }
    return ok;
}

const char *lib_dlc_blocker(const Library *L, int idx) {
    const Game *g = &L->games[idx];
    char exefs[256], gdir[160];
    if (!compat_paths(L, g, exefs, sizeof(exefs), gdir, sizeof(gdir))) return "This entry has no game files of its own on the SD card.";
    if (L->journal_pending) return "The last switch didn't finish. Check the Log tab first.";
    return NULL;   // kaiHEN reads the files at every launch
}

// After other work on the files: the mods that were built in go back in. A failure leaves them off (the Mods
// page then shows them waiting), and the work itself still counts.
static void mods_back(const char *folder, const char *gdir, uint64_t title_id, const char *names, ProgressFn cb) {
    char e2[300] = "";
    if (names[0] && !mods_resume(folder, gdir, title_id, names, cb, e2, sizeof(e2)))
        app_log("ERROR mods: not put back after the add-on content: %s", e2);
}

bool lib_dlc_built_in(const Game *g, uint64_t dlc_title_id) {
    char want[20];
    snprintf(want, sizeof(want), "%016llx", (unsigned long long)dlc_title_id);
    for (const char *p = g->dlc; (p = strstr(p, want)); p += 16)
        if ((p == g->dlc || p[-1] == ',') && (p[16] == 0 || p[16] == ',')) return true;
    return false;
}

bool lib_dlc_add(Library *L, int idx, const char *nsp_path, const char *keys_path, const char *const *siblings,
                 int nsiblings, ProgressFn cb, DlcResult *res, char *err, size_t errn) {
    Game *g = &L->games[idx];
    const char *why = lib_dlc_blocker(L, idx);
    if (why) {
        snprintf(err, errn, "%s", why);
        return false;
    }
    char gdir[160], folder[160], names[2048];
    const Host *h = lib_game_host(L, g);
    snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, g->id);
    snprintf(folder, sizeof(folder), "%s", h ? h->dir : gdir);
    if (!mods_suspend(folder, gdir, names, sizeof(names), err, errn)) return false;
    bool ok = dlc_add(nsp_path, keys_path, folder, gdir, g->title_id, g->version_code, siblings, nsiblings, cb, res, err,
                      errn);
    mods_back(folder, gdir, g->title_id, names, cb);
    return ok;
}

bool lib_dlc_add_many(Library *L, int idx, const char *const *nsp_paths, int npaths, const char *keys_path,
                      const char *const *siblings, int nsiblings, ProgressFn cb, DlcResult *res, char *err, size_t errn) {
    Game *g = &L->games[idx];
    const char *why = lib_dlc_blocker(L, idx);
    if (why) {
        snprintf(err, errn, "%s", why);
        return false;
    }
    char gdir[160], folder[160], names[2048];
    const Host *h = lib_game_host(L, g);
    snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, g->id);
    snprintf(folder, sizeof(folder), "%s", h ? h->dir : gdir);
    if (!mods_suspend(folder, gdir, names, sizeof(names), err, errn)) return false;
    bool ok = dlc_add_many(nsp_paths, npaths, keys_path, folder, gdir, g->title_id, g->version_code, siblings,
                           nsiblings, cb, res, err, errn);
    mods_back(folder, gdir, g->title_id, names, cb);
    return ok;
}

bool lib_dlc_remove(Library *L, int idx, char *err, size_t errn) {
    Game *g = &L->games[idx];
    char exefs[256], gdir[160];
    if (!compat_paths(L, g, exefs, sizeof(exefs), gdir, sizeof(gdir))) {
        snprintf(err, errn, "This entry has no game files of its own on the SD card.");
        return false;
    }
    const Host *h = lib_game_host(L, g);
    char names[2048];
    if (!mods_suspend(h ? h->dir : gdir, gdir, names, sizeof(names), err, errn)) return false;
    bool ok = dlc_remove(h ? h->dir : gdir, gdir, err, errn);
    mods_back(h ? h->dir : gdir, gdir, g->title_id, names, NULL);
    return ok;
}

// ---- deleting a game from the library

// The host whose folder holds game g's files, or that state.ini says holds it (also when the sizes there
// don't match, which shows the files as an unknown game)
static const Host *holding_host(const Library *L, const Game *g) {
    const Host *h = lib_game_host(L, g);
    for (int i = 0; !h && i < L->hs.count; i++)
        if (!strcmp(L->hs.list[i].active_id, g->id)) h = &L->hs.list[i];
    return h;
}

// a library folder name: no path in it
static bool plain_id(const char *id) {
    return id[0] && id[0] != '.' && !strchr(id, '/') && !strchr(id, '\\');
}

const char *lib_delete_blocker(const Library *L, int idx) {
    static char why[320];
    const Game *g = &L->games[idx];
    if (g->builtin) return "This is the host game itself, not a game in SeedSwap's library.";
    if (g->unknown) return "SeedSwap doesn't know which game this is, so it won't delete it.";
    if (!plain_id(g->id)) return "This entry's folder has an odd name. Delete it by hand.";
    if (L->journal_pending) return "The last switch didn't finish. Check the Log tab first.";
    const Host *h = holding_host(L, g);
    if (h && g->title_id && g->title_id == h->id)
        snprintf(why, sizeof(why), "%s is on HOME. Remove it from HOME first.", g->name);
    else if (h)
        snprintf(why, sizeof(why), "%s is in %s now. Put another game in %s, or switch %s back to itself, first.",
                 g->name, h->name, h->name, h->name);
    else
        return NULL;
    return why;
}

void lib_delete_sizes(const Library *L, int idx, int64_t *game_bytes, int64_t *save_bytes) {
    const Game *g = &L->games[idx];
    char p[160];
    TreeStats st = {0};
    bool d = false;
    snprintf(p, sizeof(p), "%s/%s", GAMES_DIR, g->id);
    *game_bytes = tree_stats(VFS_SD, p, &st) ? st.bytes : 0;
    snprintf(p, sizeof(p), "%s/%s", SAVES_DIR, g->id);
    memset(&st, 0, sizeof(st));
    *save_bytes = vfs_stat(VFS_SD, p, &d, NULL) == 0 && d && tree_stats(VFS_SD, p, &st) ? st.bytes : -1;
}

bool lib_delete(Library *L, int idx, bool saves, char *err, size_t errn) {
    const Game *g = &L->games[idx];
    err[0] = 0;
    const char *why = lib_delete_blocker(L, idx);
    if (why) {
        snprintf(err, errn, "%s", why);
        return false;
    }
    char gdir[160], sdir[160];
    snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, g->id);
    snprintf(sdir, sizeof(sdir), "%s/%s", SAVES_DIR, g->id);
    TreeStats st = {0};
    tree_stats(VFS_SD, gdir, &st);
    bool d = false;
    if (vfs_stat(VFS_SD, gdir, &d, NULL) == 0 && vfs_rmtree(VFS_SD, gdir) != 0) {
        snprintf(err, errn, "SD:%s couldn't be deleted: %s", gdir, vfs_last_error());
        app_log("ERROR delete %s: %s", g->id, err);
        return false;
    }
    app_log("deleted %s (%s) from the library: SD:%s, %d files, %lld bytes", g->name, g->id, gdir, st.files,
            (long long)st.bytes);
    if (!saves || vfs_stat(VFS_SD, sdir, &d, NULL) != 0) return true;
    if (vfs_rmtree(VFS_SD, sdir) != 0) {
        snprintf(err, errn, "Its saves in SD:%s couldn't be deleted: %s", sdir, vfs_last_error());
        app_log("ERROR delete %s: %s", g->id, err);
    } else {
        app_log("deleted %s's saves: SD:%s", g->id, sdir);
    }
    return true;
}

int lib_mods_scan(const Library *L, int idx, ModSet *out) {
    const Game *g = &L->games[idx];
    char exefs[256], gdir[160];
    memset(out, 0, sizeof(*out));
    if (!compat_paths(L, g, exefs, sizeof(exefs), gdir, sizeof(gdir))) return -1;
    return mods_scan(g->title_id, gdir, out);
}

const char *lib_mods_blocker(const Library *L, int idx) { return lib_dlc_blocker(L, idx); }

bool lib_mods_set_on(Library *L, int idx, const char *name, bool on) {
    char gdir[160];
    snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, L->games[idx].id);
    return mods_set_on(gdir, name, on);
}

bool lib_mods_apply(Library *L, int idx, const ModSet *set, ProgressFn cb, ModResult *res, char *err, size_t errn) {
    Game *g = &L->games[idx];
    memset(res, 0, sizeof(*res));
    const char *why = lib_mods_blocker(L, idx);
    if (why) {
        snprintf(err, errn, "%s", why);
        return false;
    }
    char gdir[160], folder[160];
    const Host *h = lib_game_host(L, g);
    snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, g->id);
    snprintf(folder, sizeof(folder), "%s", h ? h->dir : gdir);
    bool ok = mods_apply(folder, gdir, g->title_id, set, cb, res, err, errn);
    record_folder_sizes(g, folder);
    return ok;
}

const char *lib_console_name(uint64_t id) {
    static AppEntry *apps;
    static int napps = -1;
    if ((id & 0xfff) > 0x800) return "";   // DLC
    if (napps < 0) {
        apps = malloc(256 * sizeof(AppEntry));
        napps = apps ? apps_list(apps, 256) : 0;
        if (napps < 0) napps = 0;
    }
    for (int i = 0; i < napps; i++)
        if (apps[i].id == (id & ~0xfffull) && apps[i].name[0]) return apps[i].name;
    return "";
}

bool lib_name_ok(const char *s) {
    if (!s[0] || nsp_name_is_id(s)) return false;
    for (const uint8_t *p = (const uint8_t *)s; *p;) {
        int more = *p < 0x80 ? 0 : (*p & 0xe0) == 0xc0 ? 1 : (*p & 0xf0) == 0xe0 ? 2 : (*p & 0xf8) == 0xf0 ? 3 : -1;
        if (more < 0 || *p < 0x20 || *p == 0x7f) return false;
        p++;
        for (int k = 0; k < more; k++, p++)
            if ((*p & 0xc0) != 0x80) return false;
    }
    return true;
}

int lib_kaihen_titles(const Library *L, KaihenTitle *out, int max) {
    VfsEntry *e = NULL;
    int n = 0, count = 0;
    if (vfs_list(VFS_SD, MODS_DIR, &e, &n) != 0) return 0;
    AppEntry *apps = malloc(256 * sizeof(AppEntry));
    int napps = apps ? apps_list(apps, 256) : 0;
    for (int i = 0; i < n && count < max; i++) {
        char *end = NULL;
        uint64_t id = strtoull(e[i].name, &end, 16);
        if (!e[i].is_dir || strlen(e[i].name) != 16 || (end && *end) || !klfs_covers(id)) continue;
        if (L->hs.klfs_on && !klfs_serves(id)) continue;   // a Switch 1 game under kaiHEN 20261128
        bool library = false;
        for (int k = 0; k < L->count; k++) {
            const Game *g = &L->games[k];
            library |= !g->builtin && !g->unknown && g->title_id == id && (g->host >= 0 || g->parked);
        }
        if (library) continue;
        KaihenTitle *t = &out[count++];
        memset(t, 0, sizeof(*t));
        t->id = id;
        klfs_dir(id, t->dir, sizeof(t->dir));
        snprintf(t->rec, sizeof(t->rec), "%s/kaihen-mods/%016llx", SS_ROOT, (unsigned long long)id);
        snprintf(t->name, sizeof(t->name), "Installed game %016llX", (unsigned long long)id);
        for (int a = 0; a < napps; a++)
            if ((apps[a].id & ~0xfffull) == (id & ~0xfffull) && apps[a].name[0])
                snprintf(t->name, sizeof(t->name), "%s", apps[a].name);
    }
    free(apps);
    free(e);
    return count;
}

const char *lib_kaihen_blocker(const Library *L, const KaihenTitle *t) {
    static char why[200];
    if (!L->hs.klfs_on) return lib_klfs_off(L);
    for (int i = 0; i < L->hs.count; i++) {
        const Host *h = &L->hs.list[i];
        if ((h->id & ~0xfffull) != (t->id & ~0xfffull) || !h->overlay_present) continue;
        snprintf(why, sizeof(why), "%s has a game in it. Switch it back to itself first.", h->name);
        return why;
    }
    return NULL;
}

bool lib_self_hosted(const Library *L, const Game *g) {
    const Host *H = lib_host(L);
    return H && !g->builtin && g->title_id && g->title_id == H->id;
}

// A switch within a game's own host (one added to HOME): the host entry and the game's library copy are the
// same title with the same save, which is never swapped.
static bool switch_own(const Library *L, int idx) {
    int ai = lib_active(L);
    const Game *to = &L->games[idx], *from = ai >= 0 ? &L->games[ai] : NULL;
    return (to->builtin || lib_self_hosted(L, to)) && (!from || from->builtin || lib_self_hosted(L, from));
}

// moving: game idx is in another host and would come here with lib_move (its files aren't parked)
static const char *switch_blocker(const Library *L, int idx, bool moving) {
    static char why[320];
    const Game *g = &L->games[idx];
    const Host *H = lib_host(L);
    if (!L->host_chosen) return "Choose a host first: press -.";
    if (g->active) return "This game is already active.";
    if (!moving && !g->builtin && g->host >= 0) {
        snprintf(why, sizeof(why), "It's in %s now. Choose that host (-) and switch it to another game first.",
                 L->hs.list[g->host].name);
        return why;
    }
    // A game runs under its host's identity, and only a 0x01 host gives it the Switch 1 compatibility
    // layer, so a game and its host have to be the same kind: Switch 2 games in a Switch 2 host,
    // Switch 1 games in a Switch 1 host. Said before the fixable blockers below, because this one isn't.
    if (!g->builtin) {
        unsigned hns = (unsigned)(H->id >> 56), gns = (unsigned)(g->title_id >> 56);
        if (!g->title_id && hns != 0x01)
            return "SeedSwap doesn't know this game's title ID, so it can't go in a Switch 2 host.";
        if (g->title_id && gns != hns) {
            snprintf(why, sizeof(why), "%s is a Switch %s title, so it only runs Switch %s games.", H->name,
                     hns == 0x01 ? "1" : "2", hns == 0x01 ? "1" : "2");
            return why;
        }
    }
    if (L->journal_pending) return "The last switch didn't finish. Check the Log tab first.";
    // kaiHEN's LayeredFS reads the host's folder at every launch; the host itself needs nothing of it
    if (!g->builtin && !H->klfs)
        return L->hs.klfs_on ? "kaiHEN 20261128 leaves Switch 1 games out. This host needs kaiHEN 20261128.1 or newer."
                             : lib_klfs_off(L);
    if (!g->builtin && g->parked && !moving && klfs_level() < 3) {
        char romfs[96];
        snprintf(romfs, sizeof(romfs), "%s/%s/romfs.bin", GAMES_DIR, g->id);
        if (klfs_split(romfs))
            return "On this card the game is stored in parts, which this kaiHEN can't read. It needs a newer kaiHEN "
                   "or an exFAT card.";
    }
    // within a game's own host that has no save yet (just added to HOME), no save is read or written
    bool saveless = !moving && !L->play_user_has_save && switch_own(L, idx);
    if (!L->play_user_set && !saveless) return "Choose who plays first: Saves tab, Y.";
    if (lib_active(L) >= 0 && L->games[lib_active(L)].unknown)
        return "SeedSwap doesn't know the active game. Pick it in the Library and press A to add it there first.";
    if (!g->builtin && !g->parked && !moving) return "This game's files are missing from the SD card.";
    if (uid_protected(&L->play_user) && !saveless)
        return "The play user can't be used. Pick another in Saves (Y).";
    if (!L->play_user_has_save && !saveless) {
        snprintf(why, sizeof(why), "Start %s once on the play user first.", H->name);
        return why;
    }
    return NULL;
}

const char *lib_switch_blocker(const Library *L, int idx) { return switch_blocker(L, idx, false); }

bool lib_host_unguarded(const Library *L) {
    const Host *h = lib_host(L);
    return h->id == SEEDSOW_TITLE || h->id == SEEDSOW_DEMO_TITLE ||
           ((h->id == SMILEBASIC_TITLE || h->id == SMILEBASIC_DEMO_TITLE) && users_ns2jb_route());
}

bool lib_host_served(const Library *L, const Host *h) {
    (void)L;
    return h->klfs;
}

const char *lib_move_blocker(const Library *L, int idx) {
    static char why[320];
    const Game *g = &L->games[idx];
    if (g->builtin || g->unknown || g->host < 0 || g->host == L->host || g->host >= L->hs.count)
        return "This game can't be moved.";
    const Host *from = &L->hs.list[g->host];
    if (!from->user_save) {
        snprintf(why, sizeof(why), "The play user has no %s save, so its save can't be taken out.", from->name);
        return why;
    }
    return switch_blocker(L, idx, true);
}

static int builtin_index(const Library *L) {
    for (int i = 0; i < L->count; i++)
        if (L->games[i].builtin) return i;
    return -1;
}

static int game_index(const Library *L, const char *id) {
    for (int i = 0; i < L->count; i++)
        if (!L->games[i].builtin && !strcmp(L->games[i].id, id)) return i;
    return -1;
}

bool lib_move(Library *L, int idx, ProgressFn cb, char *err, size_t errn) {
    const char *why = lib_move_blocker(L, idx);
    if (why) { snprintf(err, errn, "%s", why); return false; }
    char id[24], name[128], from_name[64], to_name[64];
    snprintf(id, sizeof(id), "%s", L->games[idx].id);
    snprintf(name, sizeof(name), "%s", L->games[idx].name);
    int from = L->games[idx].host, to = L->host;
    snprintf(from_name, sizeof(from_name), "%s", L->hs.list[from].name);
    snprintf(to_name, sizeof(to_name), "%s", L->hs.list[to].name);
    app_log("move %s from %s to %s", id, L->hs.list[from].hex, L->hs.list[to].hex);
    char extra[120];
    if (lib_host_adds_settings(&L->games[idx], &L->hs.list[to], extra, sizeof(extra)))
        app_log("%s adds Nintendo's settings %s", L->hs.list[to].hex, extra);
    // 1. its host back to itself: the game's files go to SeedSwap's folder, its save to its slot
    lib_set_host(L, from);
    int b = builtin_index(L);
    char e1[300] = "";
    bool ok = b >= 0 && lib_switch(L, b, cb, e1, sizeof(e1));
    if (!ok) {
        lib_set_host(L, to);
        snprintf(err, errn, "%s couldn't leave %s: %s", name, from_name, e1[0] ? e1 : "its host has no entry of its own.");
        app_log("ERROR %s", err);
        return false;
    }
    // 2. into the host shown
    lib_set_host(L, to);
    int k = game_index(L, id);
    char e2[300] = "";
    ok = k >= 0 && lib_switch(L, k, cb, e2, sizeof(e2));
    if (!ok) {
        snprintf(err, errn, "%s left %s but didn't go into %s: %s\n\nIts files and save are kept; switch to it again "
                 "when that is sorted.", name, from_name, to_name, e2[0] ? e2 : "it's no longer in the library.");
        app_log("ERROR %s", err);
        return false;
    }
    app_log("moved %s to %s", id, L->hs.list[L->host].hex);
    return true;
}

static void fail(char *err, size_t n, const char *what) {
    snprintf(err, n, "%s: %s", what, vfs_last_error());
    app_log("ERROR %s", err);
}

// Copy the play user's save to SD:/seedswap/backups/<stamp>-<game>-<uid8>/
static bool backup_save(Library *L, char *out_dir, size_t on, ProgressFn cb, char *err, size_t errn) {
    if (!L->play_user_set) { snprintf(err, errn, "No play user is chosen (Saves tab, Y)."); return false; }
    if (uid_protected(&L->play_user)) { snprintf(err, errn, "refused: protected user"); return false; }
    char stamp[24];
    plat_now(stamp, sizeof(stamp), true);
    int a = lib_active(L);
    snprintf(out_dir, on, "%s/%s-%s-%.8s", BACKUPS_DIR, stamp, a >= 0 ? L->games[a].id : "unknown", L->play_user_hex);
    if (save_mount(&L->play_user, false) != 0) { fail(err, errn, "open the save"); return false; }
    TreeStats st = {0};
    tree_stats(VFS_SAVE, "/", &st);
    int64_t done = 0;
    bool ok = mkdirs(VFS_SD, out_dir) && copy_tree(VFS_SAVE, "/", VFS_SD, out_dir, st.bytes, &done, cb);
    save_unmount();
    TreeStats chk = {0};
    if (ok) ok = tree_stats(VFS_SD, out_dir, &chk) && chk.files == st.files && chk.bytes == st.bytes;
    if (!ok) { fail(err, errn, "back up the save"); return false; }
    app_log("backup %s: %d files, %lld bytes", out_dir, st.files, (long long)st.bytes);
    return true;
}

static int64_t mib_up(int64_t n) { return (n + 0xFFFFF) & ~(int64_t)0xFFFFF; }

// The play user's save must hold what game g may grow to (game.ini save_size, save_journal) and the
// tree at src; its journal must hold the largest file in it, since a file is written within one commit.
// A smaller save is made bigger (it can't be made smaller again). *journal: its journal size afterwards
// (0 when the console can't tell; then the save is written in one commit, as before).
static bool ensure_save_room(Library *L, const Game *g, const char *src, int64_t *journal, char *err, size_t errn) {
    *journal = 0;
    int64_t blocks = 0, largest = 0, data = 0, jour = 0;
    if (src && !tree_save_room(VFS_SD, src, &blocks, &largest)) { fail(err, errn, "read the saved slot"); return false; }
    int64_t need_d = mib_up(blocks + (1 << 20)), need_j = mib_up(largest + (1 << 20));
    if (g && g->save_need > need_d) need_d = mib_up(g->save_need);
    if (g && g->journal_need > need_j) need_j = mib_up(g->journal_need);
    if (save_get_size(&L->play_user, &data, &jour) != 0) {
        app_log("the save's size can't be read (%s); writing it as before", vfs_last_error());
        return true;
    }
    if (need_d <= data && need_j <= jour) {
        *journal = jour;
        return true;
    }
    int64_t to_d = need_d > data ? need_d : data, to_j = need_j > jour ? need_j : jour;
    if (save_extend(&L->play_user, to_d, to_j) != 0 || save_get_size(&L->play_user, &data, &jour) != 0 ||
        data < to_d || jour < to_j) {
        snprintf(err, errn, "This game needs a bigger save (%lld + %lld MiB) and the play user's %s save couldn't be "
                 "made bigger: %s. If the console's storage is full, free some space and try again.",
                 (long long)(to_d >> 20), (long long)(to_j >> 20), lib_host(L)->name, vfs_last_error());
        app_log("ERROR %s", err);
        return false;
    }
    app_log("save of %.8s made bigger for %s: now %lld + %lld MiB", L->play_user_hex, g ? g->id : "a backup",
            (long long)(data >> 20), (long long)(jour >> 20));
    *journal = jour;
    return true;
}

// Replace the play user's save with the tree at src (NULL = empty), for game g (NULL: not known);
// verify. Written in parts that each fit the save's journal, each committed.
static bool restore_save(Library *L, const Game *g, const char *src, ProgressFn cb, char *err, size_t errn) {
    if (!L->play_user_set) { snprintf(err, errn, "No play user is chosen (Saves tab, Y)."); return false; }
    if (uid_protected(&L->play_user)) { snprintf(err, errn, "refused: protected user"); return false; }
    TreeStats want = {0};
    if (src && !tree_stats(VFS_SD, src, &want)) { fail(err, errn, "read the saved slot"); return false; }
    int64_t journal = 0;
    if (!ensure_save_room(L, g, src, &journal, err, errn)) return false;
    if (save_mount(&L->play_user, true) != 0) { fail(err, errn, "open the save for writing"); return false; }
    int64_t done = 0, budget = journal > (2 << 20) ? journal - (1 << 20) : 0;
    bool ok = clear_dir(VFS_SAVE, "/") && (budget <= 0 || save_commit() == 0) &&
              (!src || copy_tree_commit(VFS_SD, src, VFS_SAVE, "/", want.bytes, &done, cb, budget, save_commit)) &&
              save_commit() == 0;
    save_unmount();
    if (!ok) { fail(err, errn, "write the save"); return false; }
    TreeStats got = {0};
    if (save_mount(&L->play_user, false) == 0) {
        tree_stats(VFS_SAVE, "/", &got);
        save_unmount();
    }
    if (got.files != want.files || got.bytes != want.bytes) {
        snprintf(err, errn, "save check failed: %d files/%lld B, expected %d/%lld", got.files, (long long)got.bytes,
                 want.files, (long long)want.bytes);
        app_log("ERROR %s", err);
        return false;
    }
    return true;
}

static void prune_backups(Library *L, int keep) {
    load_backups(L);
    for (int i = keep; i < L->backup_count; i++) {
        char p[256];
        snprintf(p, sizeof(p), "%s/%s", BACKUPS_DIR, L->backups[i].dir);
        vfs_rmtree(VFS_SD, p);
    }
    load_backups(L);
}

bool saves_backup_now(Library *L, const char *why, ProgressFn cb, char *err, size_t errn) {
    char dir[256];
    if (!L->play_user_set) { snprintf(err, errn, "No play user is chosen (Saves tab, Y)."); return false; }
    if (uid_protected(&L->play_user)) { snprintf(err, errn, "refused: protected user"); return false; }
    if (!L->play_user_has_save) { snprintf(err, errn, "The play user has no %s save.", lib_host(L)->name); return false; }
    bool ok = backup_save(L, dir, sizeof(dir), cb, err, errn);
    if (ok) app_log("backup (%s) done", why);
    prune_backups(L, 30);
    return ok;
}

bool saves_restore(Library *L, int bi, ProgressFn cb, char *err, size_t errn) {
    if (bi < 0 || bi >= L->backup_count) return false;
    char src[256], safety[256];
    snprintf(src, sizeof(src), "%s/%s", BACKUPS_DIR, L->backups[bi].dir);
    app_log("restore %s into the save of %s", src, L->play_user_hex);
    if (!backup_save(L, safety, sizeof(safety), cb, err, errn)) return false;
    int a = lib_active(L);
    const Game *g = a >= 0 ? &L->games[a] : NULL;
    if (!restore_save(L, g, src, cb, err, errn)) {
        char e2[160];
        restore_save(L, g, safety, cb, e2, sizeof(e2));
        app_log("restore failed; put back %s", safety);
        return false;
    }
    app_log("restore done (safety backup %s)", safety);
    return true;
}

bool lib_host_adds_settings(const Game *g, const Host *H, char *desc, size_t n) {
    CompatWords host, own;
    char why[200];
    desc[0] = 0;
    if (g->builtin || !g->title_id || cw_for_game(H->id, H->id, 0, &host, why, sizeof(why)) != CW_FOUND) return false;
    uint64_t game[CW_FIELDS] = {0}, extra[CW_FIELDS];
    if (g->has_compat_words) memcpy(game, g->compat_words, sizeof(game));
    else if (cw_for_game(g->title_id, g->title_id, g->version_code > 0 ? (uint64_t)g->version_code : 0, &own, why,
                         sizeof(why)) == CW_FOUND)
        memcpy(game, own.words, sizeof(game));
    bool any = false;
    for (int i = 0; i < CW_FIELDS; i++) {
        extra[i] = host.words[i] & ~game[i];
        any = any || extra[i];
    }
    if (any) cw_describe(extra, desc, n);
    return any;
}

// The slot a game's save is kept in when it leaves the host: a game in its own host shares the host entry's.
static const char *save_id(const Library *L, const Game *g, const Host *H) {
    static char id[2][32];
    static int turn;
    if (!lib_self_hosted(L, g)) return g->id;
    char *out = id[turn++ & 1];
    builtin_id(H, out, sizeof(id[0]));
    return out;
}

bool lib_switch(Library *L, int idx, ProgressFn cb, char *err, size_t errn) {
    const char *why = lib_switch_blocker(L, idx);
    if (why) { snprintf(err, errn, "%s", why); return false; }
    int ai = lib_active(L);
    Game *from = ai >= 0 ? &L->games[ai] : NULL, *to = &L->games[idx];
    Host *H = &L->hs.list[L->host];
    app_log("switch %s -> %s in %s (user %s)", from ? from->id : "-", to->id, H->hex, L->play_user_hex);
    char extra[120];
    if (lib_host_adds_settings(to, H, extra, sizeof(extra))) app_log("%s adds Nintendo's settings %s", H->hex, extra);
    L->switch_note[0] = 0;
    L->switch_backed_up = false;

    // A game switched into its own host (one added to HOME) or out of it again: the console's save for the
    // title is the game's own and stays; Nintendo's patches are the ones the console applies to that title at
    // launch, so SeedSwap's own come off its copy.
    bool self = switch_own(L, idx);
    if (self && !to->builtin && to->compat.state == COMPAT_ST_APPLIED) {
        char e2[300];
        if (!lib_compat_revert(L, idx, e2, sizeof(e2))) {
            snprintf(err, errn, "SeedSwap's copy of Nintendo's patches couldn't be taken off this game: %s", e2);
            app_log("ERROR %s", err);
            return false;
        }
        app_log("%s: SeedSwap's copy of Nintendo's patches taken off (its own host patches it at launch)", to->id);
    }

    // 0. the incoming game's code: the host's own patches must not touch it
    if (!to->builtin && !self) {
        char gdir[160], exefs[200];
        snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, to->id);
        snprintf(exefs, sizeof(exefs), "%s/exefs.nsp", gdir);
        int changes = 0;
        char e2[300] = "";
        if (H->id >> 56 == 0x04) {   // the console's Switch 1 patcher never runs for it
        } else if (!hosts_patch_check(exefs, gdir, H->id, &changes, cb, e2, sizeof(e2))) {
            app_log("host patch check: %s", e2);
            snprintf(L->switch_note, sizeof(L->switch_note), "%s", e2);
        } else if (changes) {
            snprintf(err, errn, "%s has Nintendo patches of its own that would change this game's code. Use another host "
                     "for it.", H->name);
            app_log("ERROR %s", err);
            return false;
        }
    }
    if (!to->builtin && !klfs_park_own(H->dir, true, err, errn)) return false;

    // 1. saves: back up, keep the outgoing game's slot, load the incoming game's slot (not for the game's own
    // host: both entries are the same game, with the same save)
    char backup[256] = "", slot_from[256], slot_to[256], tmp[300];
    if (self && !L->play_user_has_save) {
        app_log("%s has no save for the play user yet: nothing to back up", H->hex);
    } else {
        if (!backup_save(L, backup, sizeof(backup), cb, err, errn)) return false;
        L->switch_backed_up = true;
    }
    if (self) {
        app_log("switch within %s's own host: its save stays", H->hex);
    } else if (from) {
        slot_path(L, save_id(L, from, H), slot_from, sizeof(slot_from));
        snprintf(tmp, sizeof(tmp), "%s.new", slot_from);
        vfs_rmtree(VFS_SD, tmp);
        int64_t done = 0;
        TreeStats st = {0};
        tree_stats(VFS_SD, backup, &st);
        if (!copy_tree(VFS_SD, backup, VFS_SD, tmp, st.bytes, &done, cb)) { fail(err, errn, "keep the outgoing save"); return false; }
        vfs_rmtree(VFS_SD, slot_from);
        if (vfs_rename(VFS_SD, tmp, slot_from) != 0) { fail(err, errn, "store the outgoing save"); return false; }
    }
    slot_path(L, save_id(L, to, H), slot_to, sizeof(slot_to));
    bool dir = false;
    bool has_slot = vfs_stat(VFS_SD, slot_to, &dir, NULL) == 0 && dir;
    if (!self && !restore_save(L, to, has_slot ? slot_to : NULL, cb, err, errn)) {
        char e2[160];
        restore_save(L, from, backup, cb, e2, sizeof(e2));
        return false;
    }

    // 2. files, with a journal in case the console stops half way
    char j[512];
    snprintf(j, sizeof(j), "from=%s\nto=%s\nbackup=%s\n", from ? from->id : "", to->id, backup);
    write_text(VFS_SD, JOURNAL_INI, j);
    static const char *FILES[] = {"exefs.nsp", "romfs.bin"};
    bool ok = true;
    if (from && !from->builtin) {
        char gdir[160];
        snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, from->id);
        mkdirs(VFS_SD, gdir);
        for (int i = 0; i < 2 && ok; i++) {
            char a[256], b[256];
            snprintf(a, sizeof(a), "%s/%s", H->dir, FILES[i]);
            snprintf(b, sizeof(b), "%s/%s", gdir, FILES[i]);
            ok = vfs_rename(VFS_SD, a, b) == 0;
        }
    }
    if (ok && !to->builtin) {
        mkdirs(VFS_SD, H->dir);
        for (int i = 0; i < 2 && ok; i++) {
            char a[256], b[256];
            snprintf(a, sizeof(a), "%s/%s/%s", GAMES_DIR, to->id, FILES[i]);
            snprintf(b, sizeof(b), "%s/%s", H->dir, FILES[i]);
            ok = vfs_rename(VFS_SD, a, b) == 0;
        }
    }
    if (!ok) { fail(err, errn, "move the game files (journal kept)"); return false; }
    snprintf(H->active_id, sizeof(H->active_id), "%s", to->id);
    write_state(L, 0);
    vfs_delete(VFS_SD, JOURNAL_INI);
    char klfs_note[200] = "";
    if (to->builtin) {
        host_undress(H);
    } else {
        char romfs[96];
        host_dress(H);
        snprintf(romfs, sizeof(romfs), "%s/romfs.bin", H->dir);
        int files = klfs_level() < 3 ? klfs_romfs_files(romfs) : 0;   // from level 3 the image is the whole RomFS
        if (files > KLFS_FILES_WARN) {
            snprintf(klfs_note, sizeof(klfs_note), "This game has %d files, more than this kaiHEN may hold. If it "
                     "starts without its data, it needs a newer kaiHEN.", files);
            app_log("%s: %d files in romfs.bin (this kaiHEN's LayeredFS may not hold them)", to->id, files);
        }
    }
    prune_backups(L, 30);
    app_log("switch done: %s is active in %s", to->id, H->hex);

    // The incoming game gets Nintendo's patches now if it has not had its look yet. A failure here
    // does not undo the switch: the game is as playable as it was before.
    if (!to->builtin && !self && to->title_id && compat_patcher_present()) {
        char gdir[160], e2[300] = "", exefs[96];
        CompatInfo info;
        snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, to->id);
        snprintf(exefs, sizeof(exefs), "%s/exefs.nsp", H->dir);
        compat_load(exefs, gdir, &info);
        bool code_was_on = false;
        if ((info.state == COMPAT_ST_UNKNOWN || info.state == COMPAT_ST_PENDING) &&
            !mods_code_off(H->dir, gdir, &code_was_on, e2, sizeof(e2))) {
            snprintf(L->switch_note, sizeof(L->switch_note), "Nintendo's compatibility patches were not applied: %s", e2);
        } else if (info.state == COMPAT_ST_UNKNOWN || info.state == COMPAT_ST_PENDING) {
            bool ran = compat_run(exefs, gdir, to->title_id, true, &info, cb, e2, sizeof(e2));
            char e3[300] = "";
            if (!mods_code_on(H->dir, gdir, to->title_id, e3, sizeof(e3)))
                app_log("ERROR mods: the code mods could not be put back after Nintendo's patches: %s", e3);
            if (ran) {
                if (info.state == COMPAT_ST_APPLIED)
                    snprintf(L->switch_note, sizeof(L->switch_note),
                             "Nintendo's compatibility patches were applied to it (%d instruction%s).", info.changes,
                             info.changes == 1 ? "" : "s");
            } else {
                snprintf(L->switch_note, sizeof(L->switch_note), "Nintendo's compatibility patches could not be applied: %s", e2);
            }
        }
    }
    if (!to->builtin) record_folder_sizes(to, H->dir);
    if (klfs_note[0] && strlen(L->switch_note) + strlen(klfs_note) + 2 < sizeof(L->switch_note))
        snprintf(L->switch_note + strlen(L->switch_note), sizeof(L->switch_note) - strlen(L->switch_note), "%s%s",
                 L->switch_note[0] ? " " : "", klfs_note);
    return true;
}

// A game SeedSwap doesn't know in a host's folder becomes a library game as it is: its files and the play user's
// save stay where they are, so it can be switched out like any other.
bool lib_adopt_unknown(Library *L, int idx, char *err, size_t errn) {
    Game *g = &L->games[idx];
    if (!g->unknown || g->host < 0 || g->host >= L->hs.count) {
        snprintf(err, errn, "SeedSwap knows this game already.");
        return false;
    }
    Host *h = &L->hs.list[g->host];
    uint64_t program = folder_program(h->dir);
    bool copy = false;
    for (int i = 0; i < L->count; i++)
        copy |= !L->games[i].unknown && !L->games[i].builtin && L->games[i].title_id == program;
    if (program == h->id && !copy) program = 0;   // the host's NPDM (converted before 1.2.0): not the game's own
    char id[24] = "", gdir[160] = "", when[32];
    for (int n = 1; n < 100 && !id[0]; n++) {
        if (!program) snprintf(id, sizeof(id), "kept-%d", n);
        else if (n == 1) snprintf(id, sizeof(id), "%016llx", (unsigned long long)program);
        else snprintf(id, sizeof(id), "%016llx-%d", (unsigned long long)program, n);
        snprintf(gdir, sizeof(gdir), "%s/%s", GAMES_DIR, id);
        if (vfs_stat(VFS_SD, gdir, NULL, NULL) == 0) id[0] = 0;
    }
    if (!id[0]) {
        snprintf(err, errn, "The library has no free name for it.");
        return false;
    }
    plat_now(when, sizeof(when), false);
    const char *name = program ? lib_console_name(program) : "";
    for (int i = 0; i < L->count && program && !name[0]; i++)   // another copy of it in the library
        if (L->games[i].title_id == program && !L->games[i].unknown && lib_name_ok(L->games[i].name))
            name = L->games[i].name;
    char ini[800], tid[40] = "", p[200];
    if (program) snprintf(tid, sizeof(tid), "title_id=%016llx\n", (unsigned long long)program);
    snprintf(ini, sizeof(ini),
             "id=%s\nname=%s\n%sromfs_size=%lld\nexefs_size=%lld\nsource=%s's folder\nadded=%s\n"
             "notes=SeedSwap didn't know this game in %s's folder, so it was added as it was.\n",
             id, name, tid, (long long)g->romfs_size, (long long)g->exefs_size,
             h->name, when, h->name);
    snprintf(p, sizeof(p), "%s/game.ini", gdir);
    if (!mkdirs(VFS_SD, gdir) || !write_text(VFS_SD, p, ini)) {
        snprintf(err, errn, "%s could not be written: %s", p, vfs_last_error());
        return false;
    }
    char was[24];
    snprintf(was, sizeof(was), "%s", h->active_id);
    snprintf(h->active_id, sizeof(h->active_id), "%s", id);
    if (!write_state(L, 0)) {
        snprintf(h->active_id, sizeof(h->active_id), "%s", was);
        snprintf(err, errn, "state.ini could not be written: %s", vfs_last_error());
        return false;
    }
    app_log("host %s: the game in %s added to the library as %s (program %016llx)", h->hex, h->dir, id,
            (unsigned long long)program);
    return true;
}

// ---- hosts

void lib_set_host(Library *L, int host) {
    if (host < 0 || host >= L->hs.count || (host == L->host && L->host_chosen)) return;
    L->host = host;
    L->host_chosen = true;
    write_state(L, 0);
    app_log("showing host %s (%s)", L->hs.list[host].hex, L->hs.list[host].name);
    lib_load(L);
}

int lib_host_candidates(const Library *L, AppEntry *out, int max) {
    AppEntry *all = malloc(256 * sizeof(AppEntry));
    if (!all) return -1;
    int n = apps_list(all, 256), k = 0, mismatch = 0, unknown = 0;
    char left[200] = "", s2[200] = "";
    for (int i = 0; i < n && k < max; i++) {
        uint64_t id = all[i].id;
        unsigned ns = (unsigned)(id >> 56);
        if (hosts_find(&L->hs, id) >= 0 || (ns != 0x01 && ns != 0x04) || (id & 0xfff)) continue;  // applications only
        if (L->hs.klfs_on && !klfs_serves(id)) continue;   // a Switch 1 game under kaiHEN 20261128
        // Switch 1 and Switch 2 titles are both offered, but a game only ever goes into a host of its
        // own kind (switch_blocker): a 0x01 host gives its game the Switch 1 compatibility layer, a
        // 0x04 host runs its game natively and so can only hold a Switch 2 game. A 0x01 title the
        // console calls Switch 2 is left out. A 0x04 ID is Switch 2 by itself: the console's platform
        // value didn't say so for Pokopia (2026-11-26), so it is only logged.
        if (ns == 0x04) {
            snprintf(s2 + strlen(s2), sizeof(s2) - strlen(s2), " %016llx=%d", (unsigned long long)id, all[i].platform);
        } else if (all[i].platform > 0) {
            if (mismatch++ < 8)
                snprintf(left + strlen(left), sizeof(left) - strlen(left), " %016llx", (unsigned long long)id);
            continue;
        } else if (all[i].platform < 0) {
            unknown++;
        }
        out[k++] = all[i];
    }
    free(all);
    static bool logged;
    if (n >= 0 && !logged && (mismatch || unknown || s2[0])) {
        logged = true;
        app_log("host list: %d game(s) left out, ID and platform disagree%s%s; %d game(s) whose platform the console "
                "didn't say; Switch 2 IDs (platform):%s", mismatch, mismatch ? ":" : "", left, unknown,
                s2[0] ? s2 : " none");
    }
    return n < 0 ? -1 : k;
}

bool lib_host_add(Library *L, uint64_t id, const char *name, char *err, size_t errn) {
    char hex[17], path[96], ini[160];
    if (hosts_find(&L->hs, id) >= 0) {
        snprintf(err, errn, "That game is a host already.");
        return false;
    }
    if (!klfs_covers(id)) {
        snprintf(err, errn, "Only an installed game can be a host.");
        return false;
    }
    // the list was empty, with Seedsow as the one host: it stays a host when it is in use
    if (!L->hs.ini && (L->hs.list[0].user_save || L->hs.list[0].overlay_present)) klfs_hosts_add(SEEDSOW_TITLE);
    if (L->hs.count >= HOSTS_MAX || !klfs_hosts_add(id)) {
        snprintf(err, errn, "The host could not be added to %s.", KLFS_HOSTS_INI);
        return false;
    }
    hosts_hex(id, hex);
    snprintf(path, sizeof(path), "%s/%s", HOSTS_DIR, hex);
    mkdirs(VFS_SD, path);
    // no name from the console: none kept, so a later start can still ask for it (hosts.c host_name)
    if (name && name[0] && strcasecmp(name, hex)) {
        snprintf(path, sizeof(path), "%s/%s/host.ini", HOSTS_DIR, hex);
        snprintf(ini, sizeof(ini), "name=%s\n", name);
        write_text(VFS_SD, path, ini);
    }
    app_log("host added: %s (%s)", hex, name ? name : "");
    lib_load(L);
    int i = hosts_find(&L->hs, id);
    if (i >= 0) lib_set_host(L, i);
    return true;
}

bool lib_host_remove(Library *L, uint64_t id, char *err, size_t errn) {
    lib_load(L);   // what its folder holds now
    int i = hosts_find(&L->hs, id);
    if (i < 0) return true;
    if (L->hs.list[i].overlay_present) {
        snprintf(err, errn, "A game is in %s. Switch that host back to itself first.", L->hs.list[i].name);
        return false;
    }
    if (!klfs_hosts_remove(id)) {
        snprintf(err, errn, "The host could not be taken off %s.", KLFS_HOSTS_INI);
        return false;
    }
    app_log("host removed: %s (%s)", L->hs.list[i].hex, L->hs.list[i].name);
    lib_load(L);
    write_state(L, id);
    return true;
}
