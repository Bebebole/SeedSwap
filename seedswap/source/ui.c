// SPDX-License-Identifier: GPL-2.0-only
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "convert.h"
#include "home.h"
#include "gfx.h"
#include "model.h"
#include "nsp.h"
#include "nup.h"
#include "nupkg.h"
#include "titleinfo.h"
#include "users.h"
#include "util.h"

// ---- theme: dark and flat like the Switch 2's menus, in SeedSwap's own colours (seed green, teal, sky
// blue), with a soft glow around the selected row
#define C_BG_TOP HEX(0x1d2022)
#define C_BG HEX(0x17191a)
#define C_PANEL RGBA(255, 255, 255, 9)
#define C_PANEL2 RGBA(255, 255, 255, 18)
#define C_LINE HEX(0x3a3e40)
#define C_RULE HEX(0x4a4f52)
#define C_SEL HEX(0x1f2a27)
#define C_SEL_DLG HEX(0x2f3a37)
#define C_DLG HEX(0x26292b)
#define C_ACCENT HEX(0x3ddc97)
#define C_ACCENT_DK HEX(0x0b2a1d)
#define C_GOOD HEX(0x3ddc97)
#define C_TEXT HEX(0xffffff)
#define C_DIM HEX(0xa4a4a6)
#define C_FAINT HEX(0x76767a)
#define C_WARN HEX(0xffb84a)
#define C_BAD HEX(0xff6b6b)
#define C_INFO HEX(0x9aa7ff)
#define C_DARK HEX(0x17191a)
#define C_SCROLL HEX(0x5c6266)

// the selected row's frame, from its left edge clockwise: green into blue on the right and back
static const Color SEL_RING[] = {HEX(0x3ddc97), HEX(0x40d9c6), HEX(0x4cc3ff), HEX(0x7ea6ff), HEX(0x4cc3ff),
                                 HEX(0x40d9c6)};
#define SEL_RING_N ((int)(sizeof(SEL_RING) / sizeof(*SEL_RING)))

enum { TAB_LIBRARY, TAB_CONVERT, TAB_HOME, TAB_SAVES, TAB_MODS, TAB_LOG, TAB_COUNT };
static const char *TAB_NAMES[TAB_COUNT] = {"Library", "Convert", "HOME", "Saves", "Mods", "Log"};
typedef enum { DLG_NONE, DLG_CONFIRM, DLG_MESSAGE, DLG_PROGRESS, DLG_CHOOSE, DLG_USERS, DLG_HOSTS, DLG_HOMESTYLE,
               DLG_ICONS, DLG_HOME_PICK, DLG_HOME_ACTION } DlgKind;
typedef enum {
    ACT_NONE, ACT_SWITCH, ACT_BACKUP, ACT_RESTORE, ACT_COMPAT, ACT_COMPAT_REVERT, ACT_DLC_ADD, ACT_DLC_REMOVE, ACT_CONVERT,
    ACT_DELETE_DUMPS, ACT_SET_USER, ACT_ADD_HOST, ACT_MOVE, ACT_HOME_ADD, ACT_HOME_REMOVE, ACT_HOME_UPDATE_PROMPT,
    ACT_HOME_RESTORE_LIST, ACT_MODS_APPLY, ACT_DELETE_GAME, ACT_ADOPT
} Action;

#define DEL_MAX 104   // a game's base and update, or up to AOC_MAX_ADD_ONS DLC dumps

typedef struct { bool app; int i; } HostRow;   // a row of the host list: a host, or an installed game
typedef struct { int game, mod; } ModRow;      // a row of the Mods page: a game's mod (-1: mods whose folder is gone)

// the header rule, the footer rule, the page list on the left, then the content: a list and its details
#define HEAD_Y 86
#define FOOT_Y 648
#define EDGE_X 30
#define EDGE_W 1220
#define SIDE_X 44
#define SIDE_W 206
#define LIST_Y 100
#define LIST_H 540
#define LEFT_X 280
#define LEFT_W 430
#define RIGHT_X 730
#define RIGHT_W 520
#define INFO_H 38

static struct {
    Library lib;
    NspInfo nsps[MAX_NSPS];
    int nsp_count;
    int tab, sel[TAB_COUNT], scroll[TAB_COUNT];
    DlgKind dlg;
    Action act;
    int act_arg;
    char act_path[256];  // the dump an action works on
    int dlc_all_n;       // the Add DLC dialog: the game's dumps on the card not built in yet (X adds them all)
    bool dlc_all;        // ACT_DLC_ADD with all of them
    char dlg_title[128], dlg_body[1400];
    Color dlg_color;
    float prog;
    char prog_text[200];
    uint64_t prog_last;
    char *log;
    int log_lines, log_scroll;
    char keys_path[48];
    const char *title_keys;   // title.keys' path, NULL when the card has none (optional)
    bool auto_compat;   // look at the active game's Nintendo patches once, at start
    bool compat_auto_run;  // the running ACT_COMPAT was started by SeedSwap, not by a button
    ConvertPlan plan;      // the dumps being converted
    int plan_prog, choose_sel;
    bool allow_older;      // the user confirmed converting an older version
    char home_base[320], home_update[320];   // the dumps the Add to HOME dialog installs
    HomeInstall home;      // what it installs (home_check)
    bool home_ours;        // SeedSwap added this game to HOME before (X removes it)
    char home_stub[96];    // the package made from a .nup for the dialog (nupkg.h); deleted when it closes
    char home_nup[320];    // that .nup: X on it also adds the game to the library and switches it in
    // before a game goes on HOME: the name and icon its HOME entry gets (DLG_HOMESTYLE, titleinfo.h); a Switch 1
    // dump has its own name, so only the icon is chosen
    int hs_nsp, hs_sel;
    bool hs_icon_only;
    uint64_t hs_id;
    char hs_dump_name[128];   // the dump's own name, used when none is chosen
    char hs_name[128];        // typed in or downloaded; "" = the dump's
    char hs_name_from[32];
    char hs_publisher[96];    // from the store page; "" = the dump's or Unknown
    uint8_t *hs_icon;         // a 384 x 384 JPEG; NULL = the dump's icon, or SeedSwap's own for a .nup
    size_t hs_icon_n;
    char hs_icon_from[128];
    Image hs_preview;
    char hs_status[300];
    HomeInstall home_installs[HOME_MAX_INSTALLS];   // the Home tab: SeedSwap's installs on HOME
    int home_count;
    int home_pick[MAX_NSPS], home_pick_count, home_pick_sel, home_pick_top;
    bool home_pick_added[MAX_NSPS];
    int home_action_sel;
    bool home_remove_prompt;  // Add to HOME also hides the update notice (Y)
    bool vl_hidden;           // SeedSwap has hidden update notices (home_updates_hidden)
    size_t home_confirm_len;
    VfsEntry *icons;          // the icon picker (DLG_ICONS): pictures in SS_ROOT/icons
    int icon_count, icon_sel, icon_top;
    char del_paths[DEL_MAX][320];  // the dumps a finished conversion or DLC add offers to delete
    int del_n;
    bool del_dlc;            // they are DLC dumps
    int64_t del_bytes;
    bool del_saves_offer;    // the game being deleted has saves: X deletes them too
    bool del_saves;          // and X was pressed
    UserRow users[USERS_MAX];  // the play-user list (users.h)
    int user_count, user_sel;
    // the host list (-): the hosts, then the installed games that could become one
    HostRow host_rows[HOSTS_MAX + 64];
    int host_row_count, host_sel, host_top;
    AppEntry apps[64];         // installed games that could become a host
    int app_count;
    // the Mods page, read when it is opened: each game's mods, then one row per mod
    // rows of a game kaiHEN serves as itself have game = MAX_GAMES + its index in ktitles
    ModSet mod_sets[MAX_GAMES + KAIHEN_TITLES_MAX];
    ModRow mod_rows[(MAX_GAMES + KAIHEN_TITLES_MAX) * MODS_MAX];
    int mod_row_count;
    bool mods_loaded;
    KaihenTitle ktitles[KAIHEN_TITLES_MAX];
    Game kgames[KAIHEN_TITLES_MAX];   // their names and IDs, for the rows
    int ktitle_count;
} U;

// the HOME name and icon dialog's rows: download, name, icon, continue; a Switch 1 game has no name row
static int hs_rows(void) { return U.hs_icon_only ? 3 : 4; }
static int hs_row(int i) { return U.hs_icon_only && i ? i + 1 : i; }

// ---- small helpers
static int text_h(int font, int w, const char *s) {  // measure a wrapped paragraph
    gfx_clip((Rect){0, 0, 0, 0});
    int h = gfx_text_wrap(font, 0, 0, w, 0, 0, s);
    gfx_unclip();
    return h;
}

static void text_center(int font, Rect r, Color c, const char *s) {
    gfx_text(font, r.x + (r.w - gfx_text_width(font, s)) / 2, r.y + (r.h - gfx_line_height(font)) / 2, c, s);
}

static Color tint(Color c, unsigned a) { return (c & 0x00ffffffu) | ((Color)a << 24); }

// button glyphs, 30 high: the face buttons round, the shoulder buttons rounded squares, "LR" both shoulders
static bool face_button(const char *btn) { return strlen(btn) == 1 && btn[0] != 'L' && btn[0] != 'R'; }

static int glyph_w(const char *btn) {
    if (!strcmp(btn, "LR")) return 2 * glyph_w("L") + 6;
    return face_button(btn) ? 30 : 18 + gfx_text_width(FONT_BODY_BOLD, btn);
}

static int button_glyph(int x, int y, const char *btn, Color bg, Color fg) {
    if (!strcmp(btn, "LR")) {
        int w = button_glyph(x, y, "L", bg, fg);
        return w + 6 + button_glyph(x + w + 6, y, "R", bg, fg);
    }
    int w = glyph_w(btn);
    Rect r = {x, y, w, 30};
    gfx_round(r, face_button(btn) ? 15 : 8, bg);
    text_center(FONT_BODY_BOLD, (Rect){r.x, r.y - 1, r.w, r.h}, fg, btn);
    return w;
}

static int hint_w(const char *btn, const char *label) { return glyph_w(btn) + 10 + gfx_text_width(FONT_BODY, label); }

// y: the glyph's top
static int hint(int x, int y, const char *btn, const char *label) {
    int w = button_glyph(x, y, btn, C_TEXT, C_DARK);
    gfx_text(FONT_BODY, x + w + 10, y + (30 - gfx_line_height(FONT_BODY)) / 2, C_TEXT, label);
    return hint_w(btn, label);
}

static int pill(int x, int y, const char *text, Color bg, Color fg) {
    int w = gfx_text_width(FONT_SMALL, text) + 22;
    gfx_round((Rect){x, y, w, 28}, 14, bg);
    gfx_text(FONT_SMALL, x + 11, y + 2, fg, text);
    return w;
}

// the selected row: a faint glow fading out around it, a lighter fill, the coloured frame
static void sel_frame(Rect r, Color fill) {
    for (int d = 3; d >= 1; d--) {
        Color glow[SEL_RING_N];
        for (int i = 0; i < SEL_RING_N; i++) glow[i] = tint(SEL_RING[i], (unsigned)(16 * (4 - d)));
        gfx_round_outline_conic((Rect){r.x - d, r.y - d, r.w + 2 * d, r.h + 2 * d}, 14 + d, 1, glow, SEL_RING_N);
    }
    gfx_round(r, 14, fill);
    gfx_round_outline_conic(r, 14, 3, SEL_RING, SEL_RING_N);
}

// a row of a dialog's list: a card, framed when selected (dim when it can't be chosen)
static void card_row(Rect r, bool sel, bool off) {
    if (!sel) gfx_round(r, 14, C_PANEL2);
    else if (off) {
        gfx_round(r, 14, C_SEL_DLG);
        gfx_round_outline(r, 14, 2, C_FAINT);
    } else sel_frame(r, C_SEL_DLG);
}

// the rules between a list's rows (none next to the selected row) and the selected row's frame
static void list_rows(Rect area, int rowh, int first, int count, int per, int sel) {
    int n = count - first < per ? count - first : per;
    for (int k = 0; k + 1 < n; k++)
        if (first + k != sel && first + k + 1 != sel)
            gfx_fill((Rect){area.x + 14, area.y + (k + 1) * rowh - 1, area.w - 28, 1}, C_LINE);
    if (sel >= first && sel < first + n) sel_frame((Rect){area.x, area.y + (sel - first) * rowh, area.w, rowh}, C_SEL);
}

static uint32_t hash_str(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static void initials(const char *name, char out[4]) {
    int n = 0;
    bool start = true;
    for (const char *p = name; *p && n < 2; p++) {
        bool alnum = (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9');
        if (alnum && start) out[n++] = (*p >= 'a' && *p <= 'z') ? (char)(*p - 32) : *p;
        start = !alnum;
    }
    out[n] = 0;
}

static void game_icon(const Game *g, Rect r, bool big) {
    const Image *img = big ? &g->icon_big : &g->icon_small;
    int rad = big ? 16 : 10;
    if (img->px) { gfx_image(img, r, rad, 255); return; }
    static const Color tones[] = {HEX(0x3f6b55), HEX(0x4d5b8a), HEX(0x7a4e6b), HEX(0x80643a), HEX(0x3d6f7a), HEX(0x6a4f8c)};
    Color c = g->builtin ? HEX(0x2f6b45) : tones[hash_str(g->id) % (sizeof(tones) / sizeof(*tones))];
    gfx_round(r, rad, c);
    char ini[4];
    initials(g->name, ini);
    text_center(big ? FONT_HERO : FONT_BODY_BOLD, r, RGBA(255, 255, 255, 230), ini);
}

static void status_style(const Game *g, const char **label, Color *c) {
    if (g->builtin) { *label = "Host game"; *c = C_GOOD; return; }
    if (g->unknown) { *label = "Unrecognised"; *c = C_WARN; return; }
    const char *s = g->status;
    if (!strcmp(s, "plays")) { *label = "Plays"; *c = C_GOOD; }
    else if (!strcmp(s, "partial")) { *label = "Partly works"; *c = C_WARN; }
    else if (!strcmp(s, "crashes") || !strcmp(s, "broken")) { *label = "Does not work"; *c = C_BAD; }
    else { *label = "Not tested yet"; *c = C_INFO; }
}

static void ensure_visible(int tab, int count, int per_page) {
    int *sel = &U.sel[tab], *top = &U.scroll[tab];
    if (*sel >= count) *sel = count - 1;
    if (*sel < 0) *sel = 0;
    if (*sel < *top) *top = *sel;
    if (*sel >= *top + per_page) *top = *sel - per_page + 1;
    if (*top < 0) *top = 0;
}

static void scrollbar(Rect area, int top, int count, int per_page) {
    if (count <= per_page) return;
    int h = area.h * per_page / count, y = area.y + (area.h - h) * top / (count - per_page);
    gfx_round((Rect){area.x + area.w + 6, y, 4, h}, 2, C_SCROLL);
}

static void panel(Rect r) { gfx_round(r, 16, C_PANEL); }

// the add-ons game.ini lists as built in; more than 3 are shown as a number
static int dlc_count(const Game *g) {
    int n = g->dlc[0] ? 1 : 0;
    for (const char *p = g->dlc; *p; p++) n += *p == ',';
    return n;
}

// a settings-style row, INFO_H high: the name on the left, the value on the right, a rule under it
static void info_row(int x, int y, int w, const char *key, const char *val, Color vc) {
    gfx_text(FONT_SMALL, x, y + (INFO_H - gfx_line_height(FONT_SMALL)) / 2, C_DIM, key);
    int vy = y + (INFO_H - gfx_line_height(FONT_BODY)) / 2, room = w - 140, vw = gfx_text_width(FONT_BODY, val);
    if (vw > room) gfx_text_ellipsis(FONT_BODY, x + 140, vy, room, vc, val);
    else gfx_text(FONT_BODY, x + w - vw, vy, vc, val);
    gfx_fill((Rect){x, y + INFO_H - 1, w, 1}, C_LINE);
}

static void notice(Rect r, Color accent, const char *title, const char *body) {
    gfx_round(r, 12, tint(accent, 30));
    gfx_round((Rect){r.x, r.y + 12, 4, r.h - 24}, 2, accent);
    int y = r.y + 12;
    if (title) {
        gfx_text(FONT_BODY_BOLD, r.x + 20, y, accent, title);
        y += gfx_line_height(FONT_BODY_BOLD) + 2;
    }
    int lines = (r.y + r.h - y - 8) / gfx_line_height(FONT_SMALL);
    gfx_text_wrap(FONT_SMALL, r.x + 20, y, r.w - 36, lines < 1 ? 1 : lines, C_DIM, body);
}

// a notice sized to its text, sitting on `bottom`
static int notice_height(int w, const char *title, const char *body) {
    return 26 + (title ? gfx_line_height(FONT_BODY_BOLD) + 2 : 0) + text_h(FONT_SMALL, w - 36, body);
}
static void notice_bottom(int x, int bottom, int w, Color accent, const char *title, const char *body) {
    int h = notice_height(w, title, body);
    notice((Rect){x, bottom - h, w, h}, accent, title, body);
}

// mods that are on and usable
static int mods_on(const ModSet *s) {
    int n = 0;
    for (int i = 0; i < s->count; i++) n += s->mods[i].on && !s->mods[i].problem[0];
    return n;
}

// a row of the Mods page: a library game's, or (game >= MAX_GAMES) a game kaiHEN serves as itself
static const KaihenTitle *row_kaihen(int game) { return game >= MAX_GAMES ? &U.ktitles[game - MAX_GAMES] : NULL; }
static const Game *row_game(int game) { return game >= MAX_GAMES ? &U.kgames[game - MAX_GAMES] : &U.lib.games[game]; }
static const char *row_blocker(int game) {
    return game >= MAX_GAMES ? lib_kaihen_blocker(&U.lib, row_kaihen(game)) : lib_mods_blocker(&U.lib, game);
}

// ---- data refresh
// One line on Nintendo's compatibility patches for a game.
static void compat_text(const Game *g, char *out, size_t n, Color *c) {
    const CompatInfo *ci = &g->compat;
    switch (ci->state) {
    case COMPAT_ST_APPLIED:
        snprintf(out, n, "%d applied (system %s)", ci->changes, ci->version);
        *c = C_GOOD;
        break;
    case COMPAT_ST_NONE: snprintf(out, n, "None needed"); *c = C_TEXT; break;
    case COMPAT_ST_PENDING:
        snprintf(out, n, "%d not applied yet: press X", ci->changes);
        *c = C_WARN;
        break;
    case COMPAT_ST_NO_PATCHER: snprintf(out, n, "Patcher not copied yet: press X"); *c = C_WARN; break;
    case COMPAT_ST_FAILED:
        if (!strncmp(ci->note, "You stopped", 11)) { snprintf(out, n, "Stopped: press X to run again"); *c = C_WARN; }
        else { snprintf(out, n, "Failed: %s", ci->note); *c = C_BAD; }
        break;
    default: snprintf(out, n, "Not checked yet: press X"); *c = C_DIM; break;
    }
}

static int find_game(const char *id) {
    for (int i = 0; i < U.lib.count; i++)
        if (!strcmp(U.lib.games[i].id, id)) return i;
    return -1;
}

static void reload(void) {
    char keep[24] = {0};
    if (U.lib.count) snprintf(keep, sizeof(keep), "%s", U.lib.games[U.sel[TAB_LIBRARY]].id);
    lib_load(&U.lib);
    U.mods_loaded = false;
    int i = keep[0] ? find_game(keep) : -1;
    U.sel[TAB_LIBRARY] = i >= 0 ? i : (lib_active(&U.lib) >= 0 ? lib_active(&U.lib) : 0);
    U.nsp_count = nsp_scan(U.nsps, MAX_NSPS);
    U.home_count = home_list(U.home_installs, HOME_MAX_INSTALLS);
    U.vl_hidden = home_updates_hidden();
    if (U.sel[TAB_HOME] >= U.home_count + 1) U.sel[TAB_HOME] = U.home_count ? U.home_count - 1 : 0;
    bool named = false;   // a dump whose file name gives no name: the console's name for the game
    for (int i = 0; i < U.nsp_count; i++) {
        NspInfo *n = &U.nsps[i];
        if (n->name[0] || n->kind == NSP_DLC || !n->title_id) continue;
        snprintf(n->name, sizeof(n->name), "%s", lib_console_name(nsp_base_id(n->title_id)));
        named |= n->name[0] != 0;
    }
    if (named) nsp_sort(U.nsps, U.nsp_count);
    char own_keys[SS_PATH_MAX + 12];
    snprintf(own_keys, sizeof(own_keys), "%s/prod.keys", SS_ROOT);
    const char *KEYS[] = {"/switch/prod.keys", own_keys};
    U.keys_path[0] = 0;
    for (size_t k = 0; k < sizeof(KEYS) / sizeof(*KEYS); k++) {
        bool d;
        if (vfs_stat(VFS_SD, KEYS[k], &d, NULL) == 0 && !d) { snprintf(U.keys_path, sizeof(U.keys_path), "%s", KEYS[k]); break; }
    }
    U.title_keys = title_keys_path();
}

static void load_log(void) {
    free(U.log);
    U.log = NULL;
    VfsFile *f = vfs_open(VFS_SD, LOG_PATH, false);
    int64_t size = f ? vfs_size(f) : -1;
    if (f && size > 0) {
        int64_t want = size > 24576 ? 24576 : size;
        U.log = malloc((size_t)want + 1);
        size_t got = 0;
        if (U.log && vfs_read(f, size - want, U.log, (size_t)want, &got) == 0) {
            U.log[got] = 0;
            if (want < size) {  // start at a whole line
                char *nl = strchr(U.log, '\n');
                if (nl) memmove(U.log, nl + 1, strlen(nl + 1) + 1);
            }
        }
    }
    vfs_close(f);
    if (!U.log) U.log = strdup(app_log_tail());
    U.log_lines = 0;
    for (char *p = U.log; *p; p++)
        if (*p == '\n') U.log_lines++;
    U.log_scroll = 0;  // 0 = newest at the bottom
}

static void open_users(void);
static void open_hosts(void);

void ui_init(void) {
    memset(&U, 0, sizeof(U));
    reload();
    U.auto_compat = true;
    if (!U.lib.play_user_set) {   // first start (or the play user is gone): ask who plays
        U.tab = TAB_SAVES;
        open_users();
    } else if (!U.lib.host_chosen) open_hosts();   // no host picked yet: ask which
}

void ui_exit(void) {
    lib_free(&U.lib);
    free(U.log);
}

// ---- dialogs
static void message(Color c, const char *title, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
#include <stdarg.h>
static void message(Color c, const char *title, const char *fmt, ...) {
    U.dlg = DLG_MESSAGE;
    U.dlg_color = c;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "%s", title);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(U.dlg_body, sizeof(U.dlg_body), fmt, ap);
    va_end(ap);
}

static int user_pitch(void) { return U.user_count > 5 ? 50 : 58; }  // up to 8 users fit on the screen

// ---- hosts (-): the hosts, then every installed game that could become one
#define HOST_ROWS 6

// what a host holds, for its row
static void host_line(int i, char *out, size_t n) {
    const Library *L = &U.lib;
    const Host *h = &L->hs.list[i];
    const char *game = "Itself";
    for (int k = 0; k < L->count; k++)
        if (!L->games[k].builtin && L->games[k].host == i) game = L->games[k].name;
    snprintf(out, n, "%s%s%s", game,
             !h->klfs ? (L->hs.klfs_on ? "  \xe2\x80\xa2  needs a newer kaiHEN" : "  \xe2\x80\xa2  needs kaiHEN's LayeredFS") : "",
             L->play_user_set && !h->user_save ? "  \xe2\x80\xa2  no save for the play user yet" : "");
}

static void draw_dialog(void) {
    if (U.dlg == DLG_NONE) return;
    gfx_fill((Rect){0, 0, SCREEN_W, SCREEN_H}, RGBA(0, 0, 0, 165));
    int w = 760, pad = 36;
    int body_h = U.dlg == DLG_PROGRESS ? 96 : U.dlg == DLG_CHOOSE ? 58 * U.plan.count + 40
               : U.dlg == DLG_USERS ? user_pitch() * U.user_count + 40 + 66
               : U.dlg == DLG_HOSTS ? 58 * (U.host_row_count < HOST_ROWS ? U.host_row_count : HOST_ROWS) + 40
               : U.dlg == DLG_HOMESTYLE ? 58 * hs_rows() + 40
               : U.dlg == DLG_ICONS ? 58 * (U.icon_count < HOST_ROWS ? U.icon_count : HOST_ROWS) + 40
               : U.dlg == DLG_HOME_PICK ? 58 * (U.home_pick_count < HOST_ROWS ? U.home_pick_count : HOST_ROWS) + 40
               : U.dlg == DLG_HOME_ACTION ? 58 * 2 + 40
               : text_h(FONT_BODY, w - pad * 2, U.dlg_body);
    if (body_h > 400 && U.dlg != DLG_USERS) body_h = 400;
    int h = pad + 44 + body_h + (U.dlg == DLG_PROGRESS ? 24 : 100);
    Rect r = {(SCREEN_W - w) / 2, (SCREEN_H - h) / 2, w, h};
    gfx_round((Rect){r.x - 1, r.y - 1, r.w + 2, r.h + 2}, 20, RGBA(255, 255, 255, 28));
    gfx_round(r, 20, C_DLG);
    Color tc = U.dlg_color == C_WARN || U.dlg_color == C_BAD ? U.dlg_color : C_TEXT;
    gfx_text_ellipsis(FONT_TITLE, r.x + pad, r.y + pad + 2, w - pad * 2, tc, U.dlg_title);
    int y = r.y + pad + 52;
    if (U.dlg == DLG_PROGRESS) {
        Rect bar = {r.x + pad, y + 8, w - pad * 2, 14};
        gfx_round(bar, 7, C_PANEL2);
        if (U.prog >= 0) {
            int fw = (int)((float)bar.w * (U.prog > 1 ? 1 : U.prog));
            if (fw > 14) gfx_round((Rect){bar.x, bar.y, fw, bar.h}, 7, U.dlg_color);
            char pct[16];
            snprintf(pct, sizeof(pct), "%d%%", (int)(U.prog * 100 + 0.5f));
            gfx_text(FONT_BODY_BOLD, bar.x + bar.w - gfx_text_width(FONT_BODY_BOLD, pct), y + 34, C_TEXT, pct);
        }
        gfx_text_ellipsis(FONT_SMALL, bar.x, y + 38, bar.w - 90, C_DIM, U.prog_text);
        gfx_text(FONT_SMALL, bar.x, y + 70, C_FAINT, "Don't turn off the console or close SeedSwap.");
        return;
    }
    int by = r.y + h - pad - 30, bx = r.x + w - pad;
    gfx_fill((Rect){r.x + pad, by - 16, w - pad * 2, 1}, C_LINE);
    if (U.dlg == DLG_CHOOSE) {
        gfx_text(FONT_SMALL, r.x + pad, y, C_DIM, "This dump holds several games. Pick one.");
        for (int i = 0; i < U.plan.count; i++) {
            const ConvertProgram *p = &U.plan.programs[i];
            Rect row = {r.x + pad, y + 32 + 58 * i, w - pad * 2, 52};
            card_row(row, i == U.choose_sel, false);
            gfx_text_ellipsis(FONT_BODY_BOLD, row.x + 16, row.y + 4, row.w - 32, C_TEXT, p->name);
            char sub[200];
            snprintf(sub, sizeof(sub), "%016llX%s%s", (unsigned long long)p->program_id,
                     p->note[0] ? "  \xe2\x80\xa2  " : "", p->note);
            gfx_text_ellipsis(FONT_SMALL, row.x + 16, row.y + 28, row.w - 32, C_DIM, sub);
        }
        bx -= hint_w("B", "Cancel");
        hint(bx, by, "B", "Cancel");
        bx -= 28 + hint_w("A", "Choose");
        hint(bx, by, "A", "Choose");
        return;
    }
    if (U.dlg == DLG_HOMESTYLE) {
        int rw = w - pad * 2 - 140;
        char title[4][200], sub[4][220];
        bool only = U.hs_icon_only;
        snprintf(title[0], sizeof(title[0]), only ? "Download the icon" : "Download the name and icon");
        snprintf(sub[0], sizeof(sub[0]), only ? "From Nintendo's US store page"
                                              : "Name from switchbrew.org; icon from Nintendo's US store page");
        snprintf(title[1], sizeof(title[1]), "Name: %s", U.hs_name[0] ? U.hs_name : U.hs_dump_name);
        snprintf(sub[1], sizeof(sub[1]), "%s", U.hs_name[0] ? U.hs_name_from : "From the dump. A: type a name");
        snprintf(title[2], sizeof(title[2]), "Icon: %s",
                 U.hs_icon ? U.hs_icon_from : only ? "The dump's own" : "SeedSwap's own");
        snprintf(sub[2], sizeof(sub[2]), "A: a picture from SD:%s/" TITLEINFO_ICON_DIR_NAME, SS_ROOT);
        snprintf(title[3], sizeof(title[3]), "Continue");
        snprintf(sub[3], sizeof(sub[3]), "Add the game to HOME with this %s", only ? "icon" : "name and icon");
        for (int i = 0; i < hs_rows(); i++) {
            Rect row = {r.x + pad, y + 32 + 58 * i, rw, 52};
            card_row(row, i == U.hs_sel, false);
            gfx_text_ellipsis(FONT_BODY_BOLD, row.x + 16, row.y + 4, row.w - 32, C_TEXT, title[hs_row(i)]);
            gfx_text_ellipsis(FONT_SMALL, row.x + 16, row.y + 28, row.w - 32, C_DIM, sub[hs_row(i)]);
        }
        Rect pv = {r.x + w - pad - 120, y + 32, 120, 120};
        if (U.hs_preview.px) gfx_image(&U.hs_preview, pv, 16, 255);
        else {
            gfx_round(pv, 16, C_PANEL2);
            gfx_text_ellipsis(FONT_SMALL, pv.x + 12, pv.y + 48, pv.w - 24, C_FAINT,
                              only ? "The dump's icon" : "SeedSwap's icon");
        }
        if (U.hs_status[0])
            gfx_text_wrap(FONT_SMALL, r.x + pad, y + 32 + 58 * hs_rows() + 2, w - pad * 2, 2, C_WARN, U.hs_status);
        bx -= hint_w("B", "Cancel");
        hint(bx, by, "B", "Cancel");
        if ((hs_row(U.hs_sel) == 1 && U.hs_name[0]) || (hs_row(U.hs_sel) == 2 && U.hs_icon)) {
            bx -= 28 + hint_w("X", "Default");
            hint(bx, by, "X", "Default");
        }
        bx -= 28 + hint_w("A", "Choose");
        hint(bx, by, "A", "Choose");
        return;
    }
    if (U.dlg == DLG_ICONS) {
        char where[160];
        snprintf(where, sizeof(where), "Pictures in SD:%s/" TITLEINFO_ICON_DIR_NAME " (made square, 384 x 384)",
                 SS_ROOT);
        gfx_text(FONT_SMALL, r.x + pad, y, C_DIM, where);
        for (int k = 0; k < HOST_ROWS && U.icon_top + k < U.icon_count; k++) {
            int i = U.icon_top + k;
            Rect row = {r.x + pad, y + 32 + 58 * k, w - pad * 2, 52};
            card_row(row, i == U.icon_sel, false);
            gfx_text_ellipsis(FONT_BODY_BOLD, row.x + 16, row.y + 4, row.w - 32, C_TEXT, U.icons[i].name);
            char sz[32];
            fmt_bytes(U.icons[i].size, sz, sizeof(sz));
            gfx_text_ellipsis(FONT_SMALL, row.x + 16, row.y + 28, row.w - 32, C_DIM, sz);
        }
        bx -= hint_w("B", "Back");
        hint(bx, by, "B", "Back");
        bx -= 28 + hint_w("A", "Choose");
        hint(bx, by, "A", "Choose");
        return;
    }
    if (U.dlg == DLG_HOME_PICK) {
        gfx_text(FONT_SMALL, r.x + pad, y, C_DIM, "Pick a game dump to put on the HOME menu.");
        for (int k = 0; k < HOST_ROWS && U.home_pick_top + k < U.home_pick_count; k++) {
            int i = U.home_pick_top + k;
            const NspInfo *n = &U.nsps[U.home_pick[i]];
            bool added = U.home_pick_added[i];
            Rect row = {r.x + pad, y + 32 + 58 * k, w - pad * 2, 52};
            card_row(row, i == U.home_pick_sel, added);
            if (added && i != U.home_pick_sel) gfx_round(row, 14, RGBA(0, 0, 0, 75));
            gfx_text_ellipsis(FONT_BODY_BOLD, row.x + 16, row.y + 4, row.w - 32, added ? C_FAINT : C_TEXT,
                              n->name[0] ? n->name : n->file);
            gfx_text_ellipsis(FONT_SMALL, row.x + 16, row.y + 28, row.w - 32, added ? C_FAINT : C_DIM, n->path);
        }
        bx -= hint_w("B", "Cancel");
        hint(bx, by, "B", "Cancel");
        bx -= 28 + hint_w("A", "Choose");
        hint(bx, by, "A", "Choose");
        return;
    }
    if (U.dlg == DLG_HOME_ACTION) {
        const char *labels[2] = {"Remove from HOME", "Hide the update notice"};
        const char *subs[2] = {"Its save there is kept.", "HOME stops asking to update it."};
        for (int i = 0; i < 2; i++) {
            Rect row = {r.x + pad, y + 32 + 58 * i, w - pad * 2, 52};
            card_row(row, i == U.home_action_sel, false);
            gfx_text_ellipsis(FONT_BODY_BOLD, row.x + 16, row.y + 4, row.w - 32, C_TEXT, labels[i]);
            gfx_text_ellipsis(FONT_SMALL, row.x + 16, row.y + 28, row.w - 32, C_DIM, subs[i]);
        }
        bx -= hint_w("B", "Cancel");
        hint(bx, by, "B", "Cancel");
        bx -= 28 + hint_w("A", "Choose");
        hint(bx, by, "A", "Choose");
        return;
    }
    if (U.dlg == DLG_HOSTS) {
        const Library *L = &U.lib;
        gfx_text(FONT_SMALL, r.x + pad, y, C_DIM, "Your games run as the host. Pick one.");
        for (int k = 0; k < HOST_ROWS && U.host_top + k < U.host_row_count; k++) {
            int i = U.host_top + k;
            Rect row = {r.x + pad, y + 32 + 58 * k, w - pad * 2, 52};
            card_row(row, i == U.host_sel, false);
            char sub[200], hex[17];
            if (U.host_rows[i].app) {
                const AppEntry *a = &U.apps[U.host_rows[i].i];
                hosts_hex(a->id, hex);
                gfx_text_ellipsis(FONT_BODY_BOLD, row.x + 16, row.y + 4, row.w - 32, C_TEXT, a->name[0] ? a->name : hex);
                gfx_text_ellipsis(FONT_SMALL, row.x + 16, row.y + 28, row.w - 32, C_FAINT, "Not set up yet");
                continue;
            }
            int hi = U.host_rows[i].i;
            const Host *h = &L->hs.list[hi];
            gfx_text_ellipsis(FONT_BODY_BOLD, row.x + 16, row.y + 4, row.w - 200, C_TEXT, h->name);
            host_line(hi, sub, sizeof(sub));
            gfx_text_ellipsis(FONT_SMALL, row.x + 16, row.y + 28, row.w - 32, C_DIM, sub);
            if (hi == L->host && L->host_chosen) {
                int tw = gfx_text_width(FONT_SMALL, "Shown") + 22;
                pill(row.x + row.w - tw - 12, row.y + 12, "Shown", tint(C_ACCENT, 40), C_ACCENT);
            }
        }
        bx -= hint_w("B", "Close");
        hint(bx, by, "B", "Close");
        bx -= 28 + hint_w("A", "Choose");
        hint(bx, by, "A", "Choose");
        return;
    }
    if (U.dlg == DLG_USERS) {
        gfx_text(FONT_SMALL, r.x + pad, y, C_DIM, "Games run on this user, each with its own save.");
        for (int i = 0; i < U.user_count; i++) {
            const UserRow *u = &U.users[i];
            Rect row = {r.x + pad, y + 32 + user_pitch() * i, w - pad * 2, user_pitch() - 6};
            bool off = u->exploit || u->kept_out;
            card_row(row, i == U.user_sel, off);
            gfx_text_ellipsis(FONT_BODY_BOLD, row.x + 16, row.y + 4, row.w - 200, off ? C_FAINT : C_TEXT, u->name);
            char sub[200];
            snprintf(sub, sizeof(sub), "%.8s\xe2\x80\xa6%s%s%s", u->hex, u->hex + 24,
                     u->exploit ? "  \xe2\x80\xa2  has the exploit save" : "",
                     u->no_save && !u->exploit ? "  \xe2\x80\xa2  no save yet" : "");
            gfx_text_ellipsis(FONT_SMALL, row.x + 16, row.y + row.h - 24, row.w - 32, C_DIM, sub);
            const char *tag = u->play ? "Play user" : u->exploit ? "Never" : u->kept_out ? "Kept out" : NULL;
            if (tag) {
                Color tc = u->play ? C_ACCENT : C_FAINT;
                int tw = gfx_text_width(FONT_SMALL, tag) + 22;
                pill(row.x + row.w - tw - 12, row.y + (row.h - 28) / 2, tag, tint(tc, 40), tc);

            }
        }
        const char *why = U.user_count ? users_change_blocker(&U.lib, &U.users[U.user_sel]) : NULL;
        int wy = y + 32 + user_pitch() * U.user_count + 6;
        if (why && !U.users[U.user_sel].play)
            gfx_text_wrap(FONT_SMALL, r.x + pad, wy, w - pad * 2, 3, C_WARN, why);
        else if (users_exploit_unknown())
            gfx_text_wrap(FONT_SMALL, r.x + pad, wy, w - pad * 2, 3, C_WARN,
                          "Don't pick the user whose Seedsow save has the exploit: SeedSwap writes to the play user's save.");
        else if (!U.lib.play_user_set)
            gfx_text_wrap(FONT_SMALL, r.x + pad, wy, w - pad * 2, 3, C_DIM, "Other users are never touched.");
        bx -= hint_w("B", "Close");
        hint(bx, by, "B", "Close");
        const UserRow *cur = U.user_count ? &U.users[U.user_sel] : NULL;
        if (cur && !cur->exploit && !cur->play) {
            const char *yl = cur->kept_out ? "Let in" : "Keep out";
            bx -= 28 + hint_w("Y", yl);
            hint(bx, by, "Y", yl);
        }
        if (cur && !why) {
            bx -= 28 + hint_w("A", "Choose");
            hint(bx, by, "A", "Choose");
        }
        return;
    }
    gfx_text_wrap(FONT_BODY, r.x + pad, y, w - pad * 2, body_h / gfx_line_height(FONT_BODY), C_DIM, U.dlg_body);
    if (U.dlg == DLG_CONFIRM) {
        const char *ok = U.act == ACT_SWITCH ? "Switch" : U.act == ACT_RESTORE ? "Restore" : U.act == ACT_DLC_ADD ? "Add"
                       : U.act == ACT_DLC_REMOVE ? "Remove" : U.act == ACT_COMPAT_REVERT ? "Remove"
                       : U.act == ACT_CONVERT ? (U.plan.programs[U.plan_prog].library >= 0 ? "Update" : "Convert")
                       : U.act == ACT_HOME_ADD ? (U.home_ours ? "Add again" : "Add") : U.act == ACT_ADOPT ? "Add"
                       : U.act == ACT_HOME_REMOVE ? "Remove" : U.act == ACT_HOME_UPDATE_PROMPT ? "Hide"
                       : U.act == ACT_HOME_RESTORE_LIST ? "Undo"
                       : U.act == ACT_DELETE_DUMPS || U.act == ACT_DELETE_GAME ? "Delete"
                       : U.act == ACT_SET_USER ? "Choose"
                       : U.act == ACT_ADD_HOST ? "Set up" : U.act == ACT_MOVE ? "Move"
                       : U.act == ACT_MODS_APPLY ? (mods_on(&U.mod_sets[U.act_arg])
                                                        ? (row_kaihen(U.act_arg) ? "Copy" : "Build in") : "Take off")
                       : "Back up";
        const char *no = U.act == ACT_DELETE_DUMPS ? "Keep" : "Cancel";
        bx -= hint_w("B", no);
        hint(bx, by, "B", no);
        bx -= 28 + hint_w("A", ok);
        hint(bx, by, "A", ok);
        if (U.act == ACT_DLC_ADD && U.dlc_all_n > 1) {
            char all[32];
            snprintf(all, sizeof(all), "Add all %d", U.dlc_all_n);
            bx -= 28 + hint_w("X", all);
            hint(bx, by, "X", all);
        }
        if (U.act == ACT_HOME_ADD && U.home_ours) {
            bx -= 28 + hint_w("X", "Remove");
            hint(bx, by, "X", "Remove");
        }
        if (U.act == ACT_HOME_ADD) {
            const char *lbl = U.home_remove_prompt ? "Hide update notice: On" : "Hide update notice: Off";
            bx -= 28 + hint_w("Y", lbl);
            hint(bx, by, "Y", lbl);
        }
        if (U.act == ACT_DELETE_GAME && U.del_saves_offer) {
            bx -= 28 + hint_w("X", "Delete with saves");
            hint(bx, by, "X", "Delete with saves");
        }
    } else {
        bx -= hint_w("A", "OK");
        hint(bx, by, "A", "OK");
    }
}

static void redraw(void);
static const char *when_text(void);
static const char *when_text_for(bool hosted);
static bool progress_cb(float frac, const char *text);

#ifndef ADD_TO_HOME
#define ADD_TO_HOME 1
#endif

static void home_stub_drop(void) {
    if (U.home_stub[0]) vfs_delete(VFS_SD, U.home_stub);
    U.home_stub[0] = 0;
}

// Progress of a job B can stop (the HOME install).
static bool home_progress(float frac, const char *text) {
    progress_cb(frac, text);
    return !plat_poll_stop();
}

static bool progress_cb(float frac, const char *text) {
    uint64_t now = plat_ms();
    U.prog = frac;
    snprintf(U.prog_text, sizeof(U.prog_text), "%s", text ? text : "");
    // a redraw is the whole screen in software, on the thread that reads the game data: about 7 a second
    if (now - U.prog_last < 150 && frac < 1.f && U.prog_last) return true;
    U.prog_last = now;
    redraw();
    return true;
}

static void begin_progress(const char *title) {
    U.dlg = DLG_PROGRESS;
    U.dlg_color = C_ACCENT;
    U.prog = -1;
    U.prog_last = 0;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "%s", title);
    snprintf(U.prog_text, sizeof(U.prog_text), "Starting…");
    redraw();
}

// ---- Add to HOME from a .nup: the game goes into the library, onto HOME, and into its own host, in one go

static int game_by_title(uint64_t id) {
    for (int i = 0; i < U.lib.count; i++)
        if (!U.lib.games[i].builtin && U.lib.games[i].title_id == id) return i;
    return -1;
}

static bool game_has_files(const Game *g) { return g->parked || g->active || g->host >= 0; }

// Why the game couldn't be switched into its own host afterwards (NULL: nothing known against it).
static const char *home_nup_blocker(uint64_t app) {
    static char why[200];
    const Library *L = &U.lib;
    int gi = game_by_title(app);
    if (L->journal_pending) return "The last switch didn't finish. Check the Log tab first.";
    if (gi >= 0 && L->games[gi].host >= 0 && L->hs.list[L->games[gi].host].id != app) {
        snprintf(why, sizeof(why), "It's in %s now. Choose that host (-) and switch it to another game first.",
                 L->hs.list[L->games[gi].host].name);
        return why;
    }
    return NULL;
}

// With SeedSwap's plugin, a game on HOME starts once SeedSwap has handed the plugin FS's process this boot.
static const char *home_start_note(void) {
    return plat_signature_source() == SIGSRC_HEN ? "It starts only while kaiHEN is running."
        : "It starts only while kaiHEN is running. After each kaiHEN start, open SeedSwap once first.";
}

// With "Hide update notice" on, after Add to HOME: what to add to its message.
static void hide_notice(const HomeInstall *res, char *out, size_t n) {
    char e2[300];
    out[0] = 0;
    if (!U.home_remove_prompt) return;
    if (home_hide_update(res->app_id, res->version, e2, sizeof(e2))) {
        snprintf(out, n, " Its update notice is hidden.");
    } else {
        app_log("ERROR HOME: the update notice of %016llx is not hidden: %s", (unsigned long long)res->app_id, e2);
        snprintf(out, n, "\n\nIts update notice is not hidden: %s", e2);
    }
}

static float g_step_from, g_step_to;
static bool step_progress(float frac, const char *text) {
    return home_progress(frac < 0 ? -1.0f : g_step_from + (g_step_to - g_step_from) * frac, text);
}

static void home_add_nup(void) {
    Library *L = &U.lib;
    char err[400] = "", title[200], name[128];
    uint64_t app = U.home.app_id;
    snprintf(name, sizeof(name), "%s", U.home.name);
    snprintf(title, sizeof(title), "Adding %s to HOME", name);
    begin_progress(title);
    plat_keep_awake(true);
    int gi = game_by_title(app);
    bool convert = gi < 0 || !game_has_files(&L->games[gi]), ok;
    const char *why = home_nup_blocker(app);
    if (why) {
        message(C_BAD, "Not added", "%s\n\nNothing was changed.", why);
        goto out;
    }
    if (convert) {   // 1. into the library, as A does
        ConvertResult cres;
        g_step_from = 0;
        g_step_to = 0.9f;
        why = convert_plan(L, U.home_nup, NULL, U.keys_path, &U.plan, err, sizeof(err)) ? convert_blocker(L, &U.plan, 0, false) : err;
        ok = !why && convert_run(L, &U.plan, 0, false, U.keys_path, step_progress, &cres, err, sizeof(err));
        reload();
        if (!ok) {
            message(C_BAD, "Not added", "The game couldn't be added to the library: %s\n\nNothing was put on HOME.", why ? why : err);
            goto out;
        }
    }
    // 2. onto HOME
    HomeInstall res;
    g_step_from = convert ? 0.9f : 0;
    g_step_to = 0.97f;
    if (!home_install(U.home_base, NULL, U.keys_path, NULL, 0, step_progress, &res, err, sizeof(err))) {
        message(C_BAD, "Not added", "It couldn't be put on HOME: %s%s", err, convert ? "\n\nThe game is in the library." : "");
        goto out;
    }
    char hidden[400];
    hide_notice(&res, hidden, sizeof(hidden));
    // 3. the installed game as a host, 4. its library copy switched in
    progress_cb(0.98f, "Switching the game in");
    int hi = hosts_find(&L->hs, app);
    if (hi >= 0) lib_set_host(L, hi);
    else if (!lib_host_add(L, app, name, err, sizeof(err))) {
        reload();
        message(C_WARN, "On HOME, not ready", "%s is on HOME, but couldn't be made a host: %s\n\nMake it a host (-) and "
                "switch the game in.", name, err);
        goto out;
    }
    gi = game_by_title(app);
    if (gi < 0) snprintf(err, sizeof(err), "The game isn't in the library.");
    ok = gi >= 0 && (L->games[gi].active || lib_switch(L, gi, progress_cb, err, sizeof(err)));
    reload();
    if (ok) message(C_ACCENT, "Added to HOME", "%s is on the HOME menu. %s%s", name, home_start_note(), hidden);
    else message(C_WARN, "On HOME, not ready", "%s is on HOME, but its files couldn't be switched in: %s\n\nChoose it in "
                 "Hosts (-) and switch the game in.", name, err);
out:
    plat_keep_awake(false);
    home_stub_drop();
    U.home_nup[0] = 0;
}

// Off HOME again: its host back to itself (the files go back to the library), the install removed, the host
// taken off the list. The library copy stays.
static void home_remove_nup(void) {
    Library *L = &U.lib;
    char err[400] = "", name[128];
    uint64_t app = U.home.app_id, shown = L->host_chosen ? lib_host(L)->id : 0;
    snprintf(name, sizeof(name), "%s", U.home.name);
    U.home_nup[0] = 0;
    begin_progress("Removing from HOME");
    progress_cb(-1, name);
    int hi = hosts_find(&L->hs, app);
    if (hi >= 0) {
        lib_set_host(L, hi);
        int bi = -1;
        for (int i = 0; i < L->count; i++)
            if (L->games[i].builtin) bi = i;
        if (bi >= 0 && !L->games[bi].active && !lib_switch(L, bi, progress_cb, err, sizeof(err))) {
            reload();
            message(C_BAD, "Not removed", "The game's files couldn't be moved back to the library: %s\n\nIt is still on "
                    "HOME.", err);
            return;
        }
    }
    if (!home_remove(app, err, sizeof(err))) {
        reload();
        message(C_BAD, "Not removed", "%s", err);
        return;
    }
    if (!lib_host_remove(L, app, err, sizeof(err))) app_log("ERROR %s", err);
    int back = shown && shown != app ? hosts_find(&L->hs, shown) : -1;
    if (back >= 0) lib_set_host(L, back);
    reload();
    message(C_ACCENT, "Removed from HOME", "%s is no longer on the HOME menu. Its save there is kept, and the game stays "
            "in the library.", name);
}

static void run_action(void) {
    char err[400] = {0};
    Library *L = &U.lib;
    switch (U.act) {
    case ACT_SWITCH: {
        Game *to = &L->games[U.act_arg];
        char name[128];
        snprintf(name, sizeof(name), "%s", to->name);
        begin_progress("Switching games");
        bool ok = lib_switch(L, U.act_arg, progress_cb, err, sizeof(err));
        char note[260];  // taken before the reload, which starts the library afresh
        snprintf(note, sizeof(note), "%s%s", L->switch_note[0] ? "\n\n" : "", L->switch_note);
        bool backed_up = L->switch_backed_up;
        reload();
        if (ok)
            message(C_ACCENT, "Switched", "%s is ready. %s\n\nThe other game's save is kept for when you switch "
                    "back.%s", name, when_text(), note);
        else
            message(C_BAD, "Switch failed", "%s\n\n%s", err,
                    backed_up ? "Your save was backed up first (Saves tab)." : "Nothing was changed.");
        break;
    }
    case ACT_ADOPT: {
        bool ok = lib_adopt_unknown(L, U.act_arg, err, sizeof(err));
        reload();
        int a = lib_active(L);
        if (ok)
            message(C_ACCENT, "Added to the library", "%s is in the library now, as the active game. You can switch "
                    "games again.", a >= 0 ? L->games[a].name : "The game");
        else message(C_BAD, "Not added", "%s", err);
        break;
    }
    case ACT_BACKUP: {
        begin_progress("Backing up the save");
        bool ok = saves_backup_now(L, "by hand", progress_cb, err, sizeof(err));
        reload();
        if (ok) message(C_ACCENT, "Backed up", "Saved to SD:%s.", BACKUPS_DIR);
        else message(C_BAD, "Backup failed", "%s", err);
        break;
    }
    case ACT_RESTORE: {
        begin_progress("Restoring the save");
        bool ok = saves_restore(L, U.act_arg, progress_cb, err, sizeof(err));
        reload();
        if (ok) message(C_ACCENT, "Restored", "Backup restored. The save it replaced was backed up too.");
        else message(C_BAD, "Restore failed", "%s\n\nYour save is unchanged.", err);
        break;
    }
    case ACT_COMPAT: {
        char name[128];
        bool automatic = U.compat_auto_run;
        U.compat_auto_run = false;
        snprintf(name, sizeof(name), "%s", L->games[U.act_arg].name);
        begin_progress("Applying Nintendo's patches");
        bool ok = lib_compat(L, U.act_arg, true, progress_cb, err, sizeof(err));
        CompatInfo info = L->games[U.act_arg].compat;
        reload();
        if (!ok)
            message(C_BAD, "Patches not applied", "%s\n\n%s is unchanged.", err, name);
        else if (info.state == COMPAT_ST_APPLIED)
            message(C_ACCENT, "Patches applied", "Applied Nintendo's %d patch%s for %s (system %s).%s", info.changes,
                    info.changes == 1 ? "" : "es", name, info.version,
                    automatic ? " This is done once for every new game." : "");
        else if (!automatic)
            message(C_INFO, "Nothing to patch", "Nintendo has no patches for %s (system %s).", name, info.version);
        else
            U.dlg = DLG_NONE;
        break;
    }
    case ACT_COMPAT_REVERT: {
        char name[128];
        snprintf(name, sizeof(name), "%s", L->games[U.act_arg].name);
        bool ok = lib_compat_revert(L, U.act_arg, err, sizeof(err));
        reload();
        if (ok) message(C_ACCENT, "Patches removed", "%s is back to its unpatched files. Press X to patch it again.", name);
        else message(C_BAD, "Not removed", "%s", err);
        break;
    }
    case ACT_DLC_ADD: {
        char name[128];
        snprintf(name, sizeof(name), "%s", L->games[U.act_arg].name);
        begin_progress("Adding DLC");
        DlcResult res;
        const char *siblings[MAX_NSPS];   // the game's other DLC dumps on the card
        int nsib = 0;
        uint64_t game = 0;
        for (int i = 0; i < U.nsp_count; i++)
            if (!strcmp(U.nsps[i].path, U.act_path)) game = nsp_base_id(U.nsps[i].title_id);
        for (int i = 0; game && i < U.nsp_count; i++)
            if (U.nsps[i].kind == NSP_DLC && nsp_base_id(U.nsps[i].title_id) == game && strcmp(U.nsps[i].path, U.act_path))
                siblings[nsib++] = U.nsps[i].path;
        bool all = U.dlc_all;
        U.dlc_all = false;
        bool ok;
        if (all) {   // every dump of the game on the card that is not built in yet, in one go
            const char *paths[MAX_NSPS];
            int np = 0;
            paths[np++] = U.act_path;
            for (int i = 0; game && i < U.nsp_count; i++)
                if (U.nsps[i].kind == NSP_DLC && nsp_base_id(U.nsps[i].title_id) == game &&
                    strcmp(U.nsps[i].path, U.act_path) && !lib_dlc_built_in(&L->games[U.act_arg], U.nsps[i].title_id))
                    paths[np++] = U.nsps[i].path;
            ok = lib_dlc_add_many(L, U.act_arg, paths, np, U.keys_path, siblings, nsib, progress_cb, &res, err,
                                  sizeof(err));
        } else
            ok = lib_dlc_add(L, U.act_arg, U.act_path, U.keys_path, siblings, nsib, progress_cb, &res, err, sizeof(err));
        bool active = L->games[U.act_arg].active;
        // the dumps given (with their IDs, before the list is read again), to offer deleting the ones now in
        static char tried[DEL_MAX][320];
        static uint64_t tried_id[DEL_MAX];
        int ntried = 0;
        for (int i = 0; game && i < U.nsp_count && ntried < DEL_MAX; i++)
            if (U.nsps[i].kind == NSP_DLC && nsp_base_id(U.nsps[i].title_id) == game &&
                (all || !strcmp(U.nsps[i].path, U.act_path))) {
                snprintf(tried[ntried], sizeof(tried[0]), "%s", U.nsps[i].path);
                tried_id[ntried++] = U.nsps[i].title_id;
            }
        char gid[24];
        snprintf(gid, sizeof(gid), "%s", L->games[U.act_arg].id);
        reload();
        if (!ok) {
            message(C_BAD, "Not added", "%s\n\n%s wasn't changed.", err, name);
            break;
        }
        char body[1100];
        bool warn = res.warning[0] || res.skipped[0];
        if (warn)
            snprintf(body, sizeof(body), "Added %s to %s.%s%s%s%s", res.name, name, res.warning[0] ? "\n\n" : "",
                     res.warning, res.skipped[0] ? "\n\nLeft out: " : "", res.skipped);
        else
            snprintf(body, sizeof(body), "Added %s to %s. %s", res.name, name,
                     active ? when_text() : "It's there next time you switch to the game.");
        // the dumps that went in are offered for deleting, as after a conversion
        int gi = find_game(gid);
        U.del_bytes = 0;
        U.del_n = 0;
        U.del_dlc = true;
        memset(U.del_paths, 0, sizeof(U.del_paths));
        for (int t = 0; gi >= 0 && t < ntried; t++) {
            int64_t sz = 0;
            bool d = false;
            if (lib_dlc_built_in(&L->games[gi], tried_id[t]) && vfs_stat(VFS_SD, tried[t], &d, &sz) == 0 && !d) {
                snprintf(U.del_paths[U.del_n++], sizeof(U.del_paths[0]), "%s", tried[t]);
                U.del_bytes += sz;
            }
        }
        if (!U.del_n) {
            message(warn ? C_WARN : C_ACCENT, warn ? "Added, but check it" : "DLC added", "%s", body);
            break;
        }
        char freed[32];
        fmt_bytes(U.del_bytes, freed, sizeof(freed));
        U.dlg = DLG_CONFIRM;
        U.act = ACT_DELETE_DUMPS;
        U.dlg_color = warn ? C_WARN : C_ACCENT;
        snprintf(U.dlg_title, sizeof(U.dlg_title), "%s", warn ? "Added, but check it" : "DLC added");
        snprintf(U.dlg_body, sizeof(U.dlg_body), "%s\n\nDelete the %s to free %s? Keep %s if you'll update the game here "
                 "later: its DLC is added back from %s.", body, U.del_n == 1 ? "dump" : "dumps", freed,
                 U.del_n == 1 ? "it" : "them", U.del_n == 1 ? "that file" : "these files");
        return;
    }
    case ACT_DELETE_GAME: {
        char name[128];
        snprintf(name, sizeof(name), "%s", L->games[U.act_arg].name);
        bool saves = U.del_saves;
        U.del_saves = false;
        int at = U.act_arg;
        begin_progress("Deleting");
        bool ok = lib_delete(L, at, saves, err, sizeof(err));
        reload();
        if (ok) U.sel[TAB_LIBRARY] = at < L->count ? at : L->count ? L->count - 1 : 0;
        if (!ok) message(C_BAD, "Not deleted", "%s", err);
        else if (err[0]) message(C_WARN, "Deleted", "%s is deleted. %s", name, err);
        else if (saves) message(C_ACCENT, "Deleted", "%s and its saves are deleted.", name);
        else message(C_ACCENT, "Deleted", "%s is deleted.", name);
        break;
    }
    case ACT_DLC_REMOVE: {
        char name[128];
        snprintf(name, sizeof(name), "%s", L->games[U.act_arg].name);
        bool ok = lib_dlc_remove(L, U.act_arg, err, sizeof(err));
        reload();
        if (ok) message(C_ACCENT, "DLC removed", "%s no longer has its DLC.", name);
        else message(C_BAD, "Not removed", "%s", err);
        break;
    }
    case ACT_HOME_ADD: {
        if (U.home_nup[0]) {
            home_add_nup();
            break;
        }
        char title[200];
        snprintf(title, sizeof(title), "Adding %s to HOME", U.home.name);
        begin_progress(title);
        HomeInstall res;
        plat_keep_awake(true);
        bool ok = home_install(U.home_base, U.home_update[0] ? U.home_update : NULL, U.keys_path, U.hs_icon, U.hs_icon_n,
                               home_progress, &res, err, sizeof(err));
        plat_keep_awake(false);
        char hidden[400] = "";
        if (ok) hide_notice(&res, hidden, sizeof(hidden));
        reload();
        if (!ok) message(C_BAD, "Not added", "%s", err);
        else message(C_ACCENT, "Added to HOME", "%s is on the HOME menu. %s\n\nIt has its own save there, separate "
                     "from SeedSwap's.%s%s", res.name, home_start_note(), hidden,
                     res.icon < 0 ? "\n\nIt has the dump's icon: the new one couldn't be put in." : "");
        break;
    }
    case ACT_HOME_REMOVE: {
        home_stub_drop();
        if (U.home_nup[0] || hosts_find(&U.lib.hs, U.home.app_id) >= 0) {   // its own host: files back first
            home_remove_nup();
            break;
        }
        begin_progress("Removing from HOME");
        progress_cb(-1, U.home.name);
        bool removed = home_remove(U.home.app_id, err, sizeof(err));
        reload();
        if (!removed) message(C_BAD, "Not removed", "%s", err);
        else message(C_ACCENT, "Removed from HOME", "%s is no longer on the HOME menu. Its save there is kept.", U.home.name);
        break;
    }
    case ACT_HOME_UPDATE_PROMPT: {
        begin_progress("Hiding the update notice");
        bool ok = home_hide_update(U.home.app_id, U.home.version, err, sizeof(err));
        reload();
        if (ok) message(C_ACCENT, "Update notice hidden", "No update notice for %s now.", U.home.name);
        else message(C_BAD, "Not hidden", "%s", err);
        break;
    }
    case ACT_HOME_RESTORE_LIST: {
        begin_progress("Showing update notices again");
        int undone = home_show_updates(err, sizeof(err));
        reload();
        if (undone >= 0) message(C_ACCENT, "Update notices back", "HOME offers updates again for the games "
                                 "SeedSwap hid them for (%d).", undone);
        else message(C_BAD, "Not changed", "%s", err);
        break;
    }
    case ACT_MODS_APPLY: if (row_kaihen(U.act_arg)) {
        const KaihenTitle kt = *row_kaihen(U.act_arg);
        static ModSet set;
        set = U.mod_sets[U.act_arg];
        int on = mods_on(&set);
        begin_progress(on ? "Copying mods" : "Taking the mods out");
        ModResult res;
        plat_keep_awake(true);
        bool ok = on ? mods_kaihen_apply(kt.dir, kt.rec, kt.id, &set, home_progress, &res, err, sizeof(err))
                     : mods_kaihen_remove(kt.rec, kt.id, err, sizeof(err));
        plat_keep_awake(false);
        reload();
        if (!ok) message(C_BAD, on ? "Mods not copied" : "Mods not taken out", "%s\n\nNone of SeedSwap's copies are in "
                         "kaiHEN's folder now.", err);
        else if (!on) message(C_ACCENT, "Mods taken out", "%s runs without them from its next start.", kt.name);
        else {
            char size[32];
            fmt_bytes(res.bytes, size, sizeof(size));
            message(res.note[0] ? C_WARN : C_ACCENT, "Mods copied", "%d mod%s for %s: %d file%s (%s), %d code file%s, "
                    "%d patch%s. They load when the game starts.%s%s", on, on == 1 ? "" : "s", kt.name, res.added,
                    res.added == 1 ? "" : "s", size, res.modules, res.modules == 1 ? "" : "s", res.patches,
                    res.patches == 1 ? "" : "es", res.note[0] ? "\n\n" : "", res.note);
        }
        break;
    } else {
        int gi = U.act_arg;
        static ModSet set;
        set = U.mod_sets[gi];
        char name[128], gid[24];
        snprintf(name, sizeof(name), "%s", L->games[gi].name);
        snprintf(gid, sizeof(gid), "%s", L->games[gi].id);
        int on = mods_on(&set);
        bool active = L->games[gi].active;
        begin_progress(on ? "Building in mods" : "Taking the mods off");
        ModResult res;
        plat_keep_awake(true);
        bool ok = lib_mods_apply(L, gi, &set, home_progress, &res, err, sizeof(err));
        plat_keep_awake(false);
        reload();
        if (!ok) {
            int now = find_game(gid);
            static ModSet after;
            bool none = now < 0 || lib_mods_scan(L, now, &after) < 0 || !after.applied;
            message(C_BAD, on ? "Mods not built in" : "Mods not taken off", "%s\n\n%s", err,
                    none ? "No mods are built in now." : "The game's files are as they were.");
            break;
        }
        if (!on) {
            message(C_ACCENT, "Mods taken off", "%s is back to its own files.", name);
            break;
        }
        char size[32], body[900];
        fmt_bytes(res.bytes, size, sizeof(size));
        snprintf(body, sizeof(body), "%d mod%s in %s.", on, on == 1 ? "" : "s", name);
        if (res.replaced || res.added)
            snprintf(body + strlen(body), sizeof(body) - strlen(body), " Game files: %d replaced, %d added (%s).",
                     res.replaced, res.added, size);
        if (res.modules)
            snprintf(body + strlen(body), sizeof(body) - strlen(body), " Code: %d module%s changed.", res.modules,
                     res.modules == 1 ? "" : "s");
        snprintf(body + strlen(body), sizeof(body) - strlen(body), "%s%s\n\n%s", res.note[0] ? "\n\n" : "", res.note,
                 active ? when_text() : "It's there next time you switch to the game.");
        message(res.note[0] ? C_WARN : C_ACCENT, "Mods built in", "%s", body);
        break;
    }
    case ACT_CONVERT: {
        const ConvertProgram *p = &U.plan.programs[U.plan_prog];
        char title[160];
        snprintf(title, sizeof(title), "Converting %s", p->name);
        begin_progress(title);
        ConvertResult res;
        plat_keep_awake(true);
        bool ok = convert_run(L, &U.plan, U.plan_prog, U.allow_older, U.keys_path, progress_cb, &res, err, sizeof(err));
        plat_keep_awake(false);
        reload();
        if (!ok) {
            message(C_BAD, "Not converted", "%s\n\n%s", err,
                    p->library >= 0 ? "The game in the library wasn't changed." : "Nothing was added to the library.");
            break;
        }
        char size[32], extra[1000] = "", place[64] = "";
        fmt_bytes((int64_t)res.romfs_size, size, sizeof(size));
        int gi = find_game(res.id);
        bool active = gi >= 0 && U.lib.games[gi].active;
        snprintf(extra, sizeof(extra), "%s%s%sNintendo's patches: %s.%s%s%s%s", res.fixes[0] ? "Fixes: " : "", res.fixes,
                 res.fixes[0] ? ".\n" : "", res.compat, res.dlc[0] ? "\nDLC: " : "", res.dlc,
                 res.warnings[0] ? "\n\n" : "", res.warnings);
        if (res.replaced) snprintf(place, sizeof(place), ", replacing %s (save kept)", res.replaced_version);
        U.del_bytes = 0;
        U.del_dlc = false;
        int ndel = 0;
        memset(U.del_paths, 0, sizeof(U.del_paths));
        const char *paths[2] = {U.plan.base_path, strcmp(U.plan.update_path, U.plan.base_path) ? U.plan.update_path : ""};
        for (int k = 0; k < 2; k++) {
            int64_t sz = 0;
            bool d = false;
            if (paths[k][0] && vfs_stat(VFS_SD, paths[k], &d, &sz) == 0) {
                snprintf(U.del_paths[ndel++], sizeof(U.del_paths[0]), "%s", paths[k]);
                U.del_bytes += sz;
            }
        }
        U.del_n = ndel;
        char freed[32], head[600];
        fmt_bytes(U.del_bytes, freed, sizeof(freed));
        snprintf(head, sizeof(head), "%s %s is in the library%s (%s, took %d:%02d). %s", res.name, res.version, place,
                 size, res.seconds / 60, res.seconds % 60, active ? when_text() : "Switch to it in the Library.");
        snprintf(U.dlg_title, sizeof(U.dlg_title), "%s %s", res.replaced ? "Updated:" : "Converted:", res.name);
        if (!ndel) {
            message(C_ACCENT, U.dlg_title, "%s\n\n%s", head, extra);
            break;
        }
        U.dlg = DLG_CONFIRM;
        U.act = ACT_DELETE_DUMPS;
        U.dlg_color = C_ACCENT;
        snprintf(U.dlg_body, sizeof(U.dlg_body), "%s\n\n%s\n\nDelete the dump%s to free %s?", head, extra,
                 ndel == 1 ? "" : "s", freed);
        return;
    }
    case ACT_DELETE_DUMPS: {
        int done = 0;
        for (int k = 0; k < U.del_n && k < DEL_MAX; k++)
            if (U.del_paths[k][0] && vfs_delete(VFS_SD, U.del_paths[k]) == 0) {
                app_log("deleted the dump %s after %s", U.del_paths[k], U.del_dlc ? "adding it" : "converting it");
                done++;
            }
        reload();
        if (U.sel[TAB_CONVERT] >= U.nsp_count) U.sel[TAB_CONVERT] = U.nsp_count ? U.nsp_count - 1 : 0;
        message(C_ACCENT, "Dumps deleted", "Deleted %d file%s. %s", done, done == 1 ? "" : "s",
                U.del_dlc ? "The DLC stays in the game." : "The game stays in the library.");
        break;
    }
    case ACT_ADD_HOST: {
        AppEntry app = U.apps[U.act_arg];
        char name[64];
        snprintf(name, sizeof(name), "%s", app.name[0] ? app.name : "The game");
        bool ok = lib_host_add(L, app.id, app.name, err, sizeof(err));
        reload();
        if (ok)
            message(C_ACCENT, "Host added", "%s is a host now. If the play user has no save in it yet, start it once "
                    "first.", name);
        else message(C_BAD, "Not set up", "%s", err);
        break;
    }
    case ACT_MOVE: {
        char name[128], host[64];
        snprintf(name, sizeof(name), "%s", L->games[U.act_arg].name);
        snprintf(host, sizeof(host), "%s", lib_host(L)->name);
        begin_progress("Moving the game");
        bool ok = lib_move(L, U.act_arg, progress_cb, err, sizeof(err));
        char note[260];
        snprintf(note, sizeof(note), "%s%s", L->switch_note[0] ? "\n\n" : "", L->switch_note);
        reload();
        if (ok) message(C_ACCENT, "Moved", "%s is in %s now, with its save. %s%s", name, host, when_text(), note);
        else message(C_BAD, "Move failed", "%s", err);
        break;
    }
    case ACT_SET_USER: {
        UserRow row = U.users[U.act_arg];
        bool ok = users_set_play(L, &row, err, sizeof(err));
        reload();
        if (ok)
            message(C_ACCENT, "Play user set", "Games now run on %s.%s", row.name,
                    U.lib.play_user_has_save ? "" : "\n\nStart the host game on this user once before switching games. "
                                                     "Don't have it? Pick another host in Library (-).");
        else message(C_BAD, "Not changed", "%s", err);
        break;
    }
    default: U.dlg = DLG_NONE;
    }
    U.act = ACT_NONE;
}

// The play-user list (users.h). keep: the user to select again ("" = the play user).
static void open_users_at(const char *keep) {
    U.user_count = users_rows(&U.lib, U.users, USERS_MAX);
    if (!U.user_count) {
        message(C_WARN, "No users to pick from", "Start %s once on the user you want to play on, then come back here.",
                lib_host(&U.lib)->name);
        return;
    }
    U.user_sel = -1;
    for (int i = 0; i < U.user_count && U.user_sel < 0; i++)
        if (keep[0] ? !strcmp(U.users[i].hex, keep) : U.users[i].play) U.user_sel = i;
    for (int i = 0; i < U.user_count && U.user_sel < 0; i++)  // else the first one that can be chosen
        if (!users_change_blocker(&U.lib, &U.users[i])) U.user_sel = i;
    if (U.user_sel < 0) U.user_sel = 0;
    U.dlg = DLG_USERS;
    U.dlg_color = C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Play user");
}

static void open_users(void) { open_users_at(""); }

static void users_choose(void) {
    const UserRow *u = &U.users[U.user_sel];
    if (users_change_blocker(&U.lib, u)) return;   // the list says why
    U.act = ACT_SET_USER;
    U.act_arg = U.user_sel;
    U.dlg = DLG_CONFIRM;
    U.dlg_color = C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Play on %s?", u->name);
    snprintf(U.dlg_body, sizeof(U.dlg_body), "Games will run on %s, each with its own save. Its save is backed up "
             "before every switch.", u->name);
}

static void users_keep_out(void) {
    char err[400], keep[33];
    UserRow row = U.users[U.user_sel];
    snprintf(keep, sizeof(keep), "%s", row.hex);
    if (!users_toggle_kept_out(&U.lib, &row, err, sizeof(err))) {
        message(C_WARN, "Not changed", "%s", err);
        return;
    }
    reload();
    open_users_at(keep);
}

// ---- header, pages and footer
// The title on the left, the play user on the right, as the Switch 2's menus do, over a light rule.
static void draw_header(void) {
    Library *L = &U.lib;
    int ty = (HEAD_Y - gfx_line_height(FONT_HEAD)) / 2 + 2, cy = HEAD_Y / 2 + 1;
    gfx_circle(66, cy, 14, C_ACCENT);   // the seed
    gfx_circle(61, cy - 5, 5, RGBA(255, 255, 255, 90));
    int x = 92 + gfx_text(FONT_HEAD, 92, ty, C_TEXT, "SeedSwap");
    gfx_text(FONT_SMALL, x + 12, ty + font_faces[FONT_HEAD].ascent - font_faces[FONT_SMALL].ascent, C_FAINT,
             "v" SEEDSWAP_VERSION);
    const char *who = L->play_user_set ? L->play_user_name : "No play user";
    int nw = gfx_text_width(FONT_BODY, who), nx = EDGE_X + EDGE_W - 14 - nw;
    gfx_text(FONT_BODY, nx, (HEAD_Y - gfx_line_height(FONT_BODY)) / 2 + 2, L->play_user_set ? C_TEXT : C_WARN, who);
    static const Color tones[] = {HEX(0x3d6f7a), HEX(0x4d5b8a), HEX(0x7a4e6b), HEX(0x80643a), HEX(0x3f6b55), HEX(0x6a4f8c)};
    Rect av = {nx - 54, (HEAD_Y - 42) / 2 + 2, 42, 42};
    gfx_round(av, 21, !L->play_user_set || !L->play_user_has_save ? C_FAINT
                      : tones[hash_str(L->play_user_hex) % (sizeof(tones) / sizeof(*tones))]);
    char ini[4];
    initials(L->play_user_set ? who : "?", ini);
    text_center(FONT_BODY_BOLD, av, C_TEXT, ini);
    gfx_fill((Rect){EDGE_X, HEAD_Y, EDGE_W, 1}, C_RULE);
}

// The pages down the left, the open one on a tinted pill with a seed dot; under them the host and anything
// that needs doing.
static void draw_sidebar(const char *status, Color sc) {
    const Library *L = &U.lib;
    int y = LIST_Y + 8;
    for (int i = 0; i < TAB_COUNT; i++, y += 64) {
        bool on = i == U.tab;
        if (on) {
            gfx_round((Rect){SIDE_X, y + 4, SIDE_W, 48}, 24, tint(C_ACCENT, 26));
            gfx_circle(SIDE_X + 20, y + 28, 4, C_ACCENT);
        }
        gfx_text(FONT_BODY, SIDE_X + 36, y + (56 - gfx_line_height(FONT_BODY)) / 2, on ? C_ACCENT : C_TEXT, TAB_NAMES[i]);
    }
    y += 6;
    gfx_fill((Rect){SIDE_X, y, SIDE_W, 1}, C_LINE);
    y += 18;
    gfx_text(FONT_SMALL, SIDE_X + 20, y, C_DIM, "Host");
    y += gfx_line_height(FONT_SMALL);
    y += gfx_text_wrap(FONT_BODY, SIDE_X + 20, y, SIDE_W - 22, 2, L->host_chosen ? C_TEXT : C_WARN,

                       L->host_chosen ? lib_host(L)->name : "None yet");
    if (status) {
        int w = SIDE_W - 8, h = notice_height(w, NULL, status), top = y + 18;
        if (top + h > LIST_Y + LIST_H - 8) h = LIST_Y + LIST_H - 8 - top;
        notice((Rect){SIDE_X + 8, top, w, h}, sc, NULL, status);
    }
}

// the time, as the console has it ("18:40"); empty when it doesn't know
static const char *clock_text(void) {
    static char hm[8];
    static uint64_t last;
    static bool asked;
    uint64_t now = plat_ms();
    if (!asked || now - last >= 1000) {
        char t[40];
        asked = true;
        last = now;
        if (plat_now(t, sizeof(t), false) && strlen(t) >= 16) snprintf(hm, sizeof(hm), "%.5s", t + 11);
        else hm[0] = 0;
    }
    return hm;
}

// an SD card, 18 x 22: the cut corner and the contacts in the background colour
static void sd_icon(int x, int y) {
    gfx_round((Rect){x, y, 18, 22}, 3, C_TEXT);
    for (int k = 0; k < 6; k++) gfx_fill((Rect){x + 12 + k, y + k, 6 - k, 1}, C_BG);
    for (int k = 0; k < 3; k++) gfx_fill((Rect){x + 3 + k * 3, y + 3, 2, 5}, C_BG);
}

typedef struct { const char *btn, *label; } Hint;

// Free space and the time on the left, the buttons on the right, under a light rule.
static void draw_footer(const Hint *h, int n) {
    gfx_fill((Rect){EDGE_X, FOOT_Y, EDGE_W, 1}, C_RULE);
    int cy = FOOT_Y + (SCREEN_H - FOOT_Y) / 2, ty = cy - gfx_line_height(FONT_BODY) / 2;
    char free_s[32], line[48];
    fmt_bytes(U.lib.sd_free, free_s, sizeof(free_s));
    snprintf(line, sizeof(line), "%s free", free_s);
    sd_icon(58, cy - 11);
    int x = 86 + gfx_text(FONT_BODY, 86, ty, C_TEXT, line);
    int hints = 0;
    for (int i = 0; i < n; i++) hints += hint_w(h[i].btn, h[i].label) + (i ? 32 : 0);
    const char *clock = clock_text();
    // the clock only where the hints leave room for it
    if (clock[0] && x + 30 + gfx_text_width(FONT_BODY, clock) + 32 <= EDGE_X + EDGE_W - 14 - hints)
        gfx_text(FONT_BODY, x + 30, ty, C_TEXT, clock);
    x = EDGE_X + EDGE_W - 14;
    for (int i = n - 1; i >= 0; i--) {
        x -= hint_w(h[i].btn, h[i].label);
        hint(x, cy - 15, h[i].btn, h[i].label);
        x -= 32;
    }
}


static void loader_status(const char **text, Color *c) {
    const Library *L = &U.lib;
    // nothing to say when all is well; only what needs doing
    *text = NULL;
    *c = C_DIM;
    if (L->journal_pending) { *text = "The last switch didn't finish. See the Log tab."; *c = C_BAD; }
    else if (!L->hs.klfs_on && L->old_loader_gone) { *text = "Old loader removed. Restart the console."; *c = C_WARN; }
    else if (!L->hs.klfs_on && L->old_loader) { *text = "Delete SD:/kaihen/s2_ml.lua and restart."; *c = C_WARN; }
    else if (!L->hs.klfs_on) { *text = "kaiHEN's LayeredFS isn't on."; *c = C_WARN; }
}

// when the switched game starts, for the dialogs
static const char *when_text(void) { return when_text_for(true); }

// hosted: a game in the host starts, not the host itself
static const char *when_text_for(bool hosted) {
    static char buf[200];
    const Library *L = &U.lib;
    if (!L->play_user_set)
        snprintf(buf, sizeof(buf), "Choose who plays first: Saves tab, Y.");
    else if (hosted && lib_host_unguarded(L))
        snprintf(buf, sizeof(buf), "Start %s on %s to play. Never on the launcher's user: the game would use its "
                 "save.", lib_host(L)->name, L->play_user_name);
    else
        snprintf(buf, sizeof(buf), "Start %s on %s to play.", lib_host(L)->name, L->play_user_name);
    return buf;
}

// ---- Library
static void draw_library(void) {
    Library *L = &U.lib;
    const int rowh = 88, per = LIST_H / rowh;
    ensure_visible(TAB_LIBRARY, L->count, per);
    Rect area = {LEFT_X, LIST_Y, LEFT_W, per * rowh};
    list_rows(area, rowh, U.scroll[TAB_LIBRARY], L->count, per, U.sel[TAB_LIBRARY]);
    for (int k = 0; k < per && U.scroll[TAB_LIBRARY] + k < L->count; k++) {
        int i = U.scroll[TAB_LIBRARY] + k;
        const Game *g = &L->games[i];
        Rect r = {area.x, area.y + k * rowh, area.w, rowh};
        game_icon(g, (Rect){r.x + 14, r.y + 12, 64, 64}, false);
        int bx = r.x + r.w - 16;
        const char *tag = g->active ? "Active" : !g->builtin && g->host >= 0 ? "Other host"   // in another host's folder
                        : !g->builtin && !g->parked ? "No files" : NULL;
        if (tag) {
            bx -= gfx_text_width(FONT_SMALL, tag) + 22;
            pill(bx, r.y + 14, tag, g->active ? C_ACCENT : g->host >= 0 ? C_PANEL2 : tint(C_BAD, 50),
                 g->active ? C_ACCENT_DK : g->host >= 0 ? C_DIM : C_BAD);
            bx -= 8;
        }
        gfx_text_ellipsis(FONT_BODY, r.x + 94, r.y + 14, bx - (r.x + 94) - 8, C_TEXT, g->name);
        char sub[200];
        const char *st;
        Color sc;
        status_style(g, &st, &sc);
        snprintf(sub, sizeof(sub), "%s%s%s", g->publisher[0] ? g->publisher : (g->builtin ? "" : "Unknown publisher"),
                 g->version[0] ? "  \xe2\x80\xa2  " : "", g->version);
        gfx_circle(r.x + 99, r.y + 60, 5, sc);
        gfx_text_ellipsis(FONT_SMALL, r.x + 112, r.y + 48, r.w - 128, C_DIM, sub[0] ? sub : st);
    }
    scrollbar(area, U.scroll[TAB_LIBRARY], L->count, per);

    // detail
    Rect d = {RIGHT_X, LIST_Y, RIGHT_W, LIST_H - 8};
    panel(d);
    if (!L->count) {
        if (!L->host_chosen) {
            gfx_text(FONT_BODY_BOLD, d.x + 28, d.y + 28, C_TEXT, "No host yet");
            gfx_text_wrap(FONT_SMALL, d.x + 28, d.y + 64, d.w - 56, 6, C_DIM,
                          "Your games run as an installed game, the host. Press - to pick one.");
        }
        return;
    }
    const Game *g = &L->games[U.sel[TAB_LIBRARY]];
    game_icon(g, (Rect){d.x + 20, d.y + 20, 128, 128}, true);
    int tx = d.x + 168, tw = d.w - 188;
    int y = d.y + 20;
    y += gfx_text_wrap(FONT_TITLE, tx, y, tw, 2, C_TEXT, g->name);
    gfx_text_ellipsis(FONT_BODY, tx, y + 2, tw, C_DIM, g->publisher[0] ? g->publisher : "Publisher unknown");
    y += gfx_line_height(FONT_BODY) + 12;
    const char *st;
    Color sc;
    status_style(g, &st, &sc);
    int px = tx;
    px += pill(px, y, st, tint(sc, 45), sc) + 8;
    const Host *gh = lib_game_host(L, g);
    if (g->active) pill(px, y, "Active", C_ACCENT, C_ACCENT_DK);
    else if (gh && !g->builtin) {
        char in[80];
        snprintf(in, sizeof(in), "In %s", gh->name);
        pill(px, y, in, C_PANEL2, C_DIM);
    } else if (g->parked) pill(px, y, "On SD card", C_PANEL2, C_DIM);

    // facts
    char v[160], a[32], b[32];
    int fy = y + 28 + 18 > d.y + 166 ? y + 28 + 18 : d.y + 166, fx = d.x + 20, fw = d.w - 40;
    if (g->builtin) snprintf(v, sizeof(v), "Installed on the console");
    else if (g->romfs_size >= 0) {
        fmt_bytes(g->romfs_size + (g->exefs_size > 0 ? g->exefs_size : 0), a, sizeof(a));
        snprintf(v, sizeof(v), "%s", a);
    } else snprintf(v, sizeof(v), "Files not on the SD card");
    info_row(fx, fy, fw, "Game files", v, g->builtin || gh || g->parked ? C_TEXT : C_BAD);
    fy += INFO_H;
    if (g->active || (gh && !g->builtin)) snprintf(v, sizeof(v), "In use by %s", L->play_user_name);
    else if (g->slot) {
        fmt_bytes(g->slot_stats.bytes, b, sizeof(b));
        snprintf(v, sizeof(v), "Kept (%s)", b);
    } else snprintf(v, sizeof(v), "None yet");
    info_row(fx, fy, fw, "Save", v, g->slot || g->active || gh ? C_TEXT : C_DIM);
    fy += INFO_H;
    if (g->title_id) {
        // "v4.0.1 (1507328)": the display version and, when it says more, the package's version number
        char num[40] = "";
        if (g->version_code > 0 && version_code_from_text(g->version) != g->version_code)
            snprintf(num, sizeof(num), " (%lld)", (long long)g->version_code);
        snprintf(v, sizeof(v), "%016llX%s%s%s", (unsigned long long)g->title_id, g->version[0] ? "  \xe2\x80\xa2  " : "",
                 g->version, g->version[0] ? num : "");
        info_row(fx, fy, fw, "Title ID", v, C_TEXT);
        fy += INFO_H;
    }
    if (g->added[0]) {
        // an entry that an update replaced says so, and what it was before
        if (g->prev_version[0])
            snprintf(v, sizeof(v), "%s, was %s%s%s", g->added, g->prev_version, g->source[0] ? ", from " : "", g->source);
        else snprintf(v, sizeof(v), "%s%s%s", g->added, g->source[0] ? " from " : "", g->source);
        info_row(fx, fy, fw, g->prev_version[0] ? "Updated" : "Added", v, C_TEXT);
        fy += INFO_H;
    }
    if (!g->builtin && !g->unknown && (gh || g->parked)) {
        Color cc = C_DIM;
        compat_text(g, v, sizeof(v), &cc);
        info_row(fx, fy, fw, "Patches", v, cc);
        fy += INFO_H;
    }
    if (g->dlc[0]) {
        if (dlc_count(g) > 3) snprintf(v, sizeof(v), "%d add-ons built in", dlc_count(g));
        else snprintf(v, sizeof(v), "%s built in", g->dlc_names[0] ? g->dlc_names : g->dlc);
        info_row(fx, fy, fw, "DLC", v, C_GOOD);
        fy += INFO_H;
    }
    if (g->has_compat_words) {  // the words themselves are in game.ini and the log
        info_row(fx, fy, fw, "Settings", "Nintendo's for this game", C_TEXT);
        fy += INFO_H;
    }
    // action (sized first, so the notes above it get only the room that is left)
    Rect act = {d.x + 20, d.y + d.h - 80, d.w - 40, 60};
    const char *why = lib_switch_blocker(L, U.sel[TAB_LIBRARY]);
    const char *ntitle = NULL, *nbody = NULL;
    Color ncol = C_ACCENT;
    char nb[200], mt[96];
    bool elsewhere = gh && !g->builtin && L->host_chosen && g->host != L->host;
    const char *mwhy = elsewhere ? lib_move_blocker(L, U.sel[TAB_LIBRARY]) : NULL;
    if (g->unknown) {
        ntitle = "Not in the library", nbody = "Press A to add it as it is. Then you can switch games again.";
        ncol = C_WARN;
    } else if (g->active) {
        snprintf(nb, sizeof(nb), "%s", when_text());
        ntitle = "Active game", nbody = nb;
    } else if (elsewhere) {
        snprintf(mt, sizeof(mt), "In %s", gh->name);
        snprintf(nb, sizeof(nb), "%s", mwhy ? mwhy : "Press A to move it here, with its save.");
        ntitle = mt, nbody = nb, ncol = mwhy ? C_WARN : C_INFO;
    } else if (why) {
        ntitle = "Can't switch yet", nbody = why, ncol = C_WARN;
    }
    int act_top = nbody ? act.y + act.h - notice_height(act.w, ntitle, nbody) : act.y;
    int note_lines = (act_top - 10 - (fy + 6)) / gfx_line_height(FONT_SMALL);
    if (g->notes[0] && note_lines > 0) gfx_text_wrap(FONT_SMALL, fx, fy + 6, fw, note_lines > 2 ? 2 : note_lines, C_DIM, g->notes);
    if (nbody) {
        notice_bottom(act.x, act.y + act.h, act.w, ncol, ntitle, nbody);
    } else {
        gfx_round(act, act.h / 2, C_ACCENT);
        snprintf(v, sizeof(v), "Switch to %s", g->name);
        int w = glyph_w("A") + 12 + gfx_text_width(FONT_BODY_BOLD, v);
        if (w > act.w - 40) w = act.w - 40;
        int x = act.x + (act.w - w) / 2;
        button_glyph(x, act.y + (act.h - 30) / 2, "A", C_ACCENT_DK, C_ACCENT);
        gfx_text_ellipsis(FONT_BODY_BOLD, x + glyph_w("A") + 12, act.y + (act.h - gfx_line_height(FONT_BODY_BOLD)) / 2,
                          w - glyph_w("A") - 12, C_ACCENT_DK, v);
    }

}

// X on a game: look at Nintendo's patches for it, apply them, or offer to take them off.
static void library_compat(void) {
    Library *L = &U.lib;
    if (!L->count) return;
    int i = U.sel[TAB_LIBRARY];
    Game *g = &L->games[i];
    if (g->builtin) { message(C_INFO, g->name, "The host game doesn't need patches."); return; }
    if (g->unknown || !(g->host >= 0 || g->parked)) {
        message(C_WARN, "No files to patch", "%s's files aren't on the SD card.", g->name);
        return;
    }
    if (g->compat.state == COMPAT_ST_APPLIED && g->compat.have_original) {
        U.dlg = DLG_CONFIRM;
        U.act = ACT_COMPAT_REVERT;
        U.act_arg = i;
        U.dlg_color = C_WARN;
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Remove Nintendo's patches from %s?", g->name);
        snprintf(U.dlg_body, sizeof(U.dlg_body), "This puts back %s's files without its %d patch%s. Only useful for "
                 "testing.", g->name, g->compat.changes, g->compat.changes == 1 ? "" : "es");
        return;
    }
    if (!L->patcher_present) {
        char err[200];
        if (!compat_ensure_patcher(false, err, sizeof(err))) {
            message(C_WARN, "Can't get Nintendo's patcher", "SeedSwap copies it from the console's system. %s", err);
            return;
        }
        L->patcher_present = true;
    }
    U.act = ACT_COMPAT;
    U.act_arg = i;
    run_action();
}

static void library_delete(void) {
    Library *L = &U.lib;
    if (!L->count) return;
    int i = U.sel[TAB_LIBRARY];
    const Game *g = &L->games[i];
    const char *why = lib_delete_blocker(L, i);
    if (why) { message(C_WARN, "Can't delete it", "%s", why); return; }
    int64_t gb, sb;
    lib_delete_sizes(L, i, &gb, &sb);
    char gs[32], ss[32];
    fmt_bytes(gb, gs, sizeof(gs));
    U.dlg = DLG_CONFIRM;
    U.act = ACT_DELETE_GAME;
    U.act_arg = i;
    U.del_saves_offer = sb >= 0;
    U.del_saves = false;
    U.dlg_color = C_WARN;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Delete %s?", g->name);
    if (sb >= 0) {
        fmt_bytes(sb, ss, sizeof(ss));
        snprintf(U.dlg_body, sizeof(U.dlg_body), "Its files (%s) are deleted from the SD card. A keeps its saves (%s), "
                 "X deletes them too.", gs, ss);
    } else {
        snprintf(U.dlg_body, sizeof(U.dlg_body), "Its files (%s) are deleted from the SD card.", gs);
    }
}

static void open_hosts(void) {
    Library *L = &U.lib;
    U.host_row_count = 0;
    for (int i = 0; i < L->hs.count; i++) U.host_rows[U.host_row_count++] = (HostRow){false, i};
    U.app_count = lib_host_candidates(L, U.apps, 64);
    for (int i = 0; i < U.app_count; i++) U.host_rows[U.host_row_count++] = (HostRow){true, i};
    U.host_sel = L->host_chosen ? L->host : 0;
    U.host_top = U.host_sel >= HOST_ROWS ? U.host_sel - HOST_ROWS + 1 : 0;
    U.dlg = DLG_HOSTS;
    U.dlg_color = C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Hosts");
}

static void add_host_confirm(int app) {
    const AppEntry *a = &U.apps[app];
    char hex[17];
    hosts_hex(a->id, hex);
    U.act = ACT_ADD_HOST;
    U.act_arg = app;
    U.dlg = DLG_CONFIRM;
    U.dlg_color = C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Use %s as a host?", a->name[0] ? a->name : hex);
    snprintf(U.dlg_body, sizeof(U.dlg_body), "It still plays as itself until you put a game in it. No restart is "
             "needed.");
}

static void hosts_choose(void) {
    Library *L = &U.lib;
    if (!U.host_row_count) return;
    int i = U.host_rows[U.host_sel].i;
    if (U.host_rows[U.host_sel].app) { add_host_confirm(i); return; }
    U.dlg = DLG_NONE;
    if (i != L->host || !L->host_chosen) {
        lib_set_host(L, i);
        reload();
        U.sel[TAB_LIBRARY] = lib_active(L) >= 0 ? lib_active(L) : 0;
    }
}

// a host whose own Nintendo settings the game would get too
static void settings_note(const Game *g, const Host *H, const char *extra, char *out, size_t n) {
    snprintf(out, n, "%s has Nintendo settings that %s doesn't (%s). %s gets them too. If it acts up, try another "
             "host.\n\n", H->name, g->name, extra, g->name);
}

static void library_activate(void) {
    Library *L = &U.lib;
    if (!L->count) return;
    int i = U.sel[TAB_LIBRARY];
    Game *g = &L->games[i];
    const char *why = lib_switch_blocker(L, i);
    if (g->unknown) {
        U.dlg = DLG_CONFIRM;
        U.act = ACT_ADOPT;
        U.act_arg = i;
        U.dlg_color = C_ACCENT;
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Add this game to the library?");
        snprintf(U.dlg_body, sizeof(U.dlg_body), "SeedSwap doesn't know the game in %s's folder. This adds it to the "
                 "library as it is, with the save it has now, so you can switch games again.",
                 g->host >= 0 && g->host < L->hs.count ? L->hs.list[g->host].name : "the host");
        return;
    }
    if (g->active) { message(C_ACCENT, g->name, "%s", when_text_for(!g->builtin)); return; }
    const Host *other = !g->builtin ? lib_game_host(L, g) : NULL;
    if (other && L->host_chosen && g->host != L->host) {   // in another host: move it here, with its save
        const char *mwhy = lib_move_blocker(L, i);
        if (mwhy) { message(C_WARN, "Can't move it yet", "%s", mwhy); return; }
        U.dlg = DLG_CONFIRM;
        U.act = ACT_MOVE;
        U.act_arg = i;
        char extra[120], note[300] = "";
        if (lib_host_adds_settings(g, lib_host(L), extra, sizeof(extra))) settings_note(g, lib_host(L), extra, note, sizeof(note));
        U.dlg_color = note[0] ? C_WARN : C_ACCENT;
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Move %s to %s?", g->name, lib_host(L)->name);
        snprintf(U.dlg_body, sizeof(U.dlg_body), "%sIts save moves with it. %s plays as itself again. Close both games "
                 "first.", note, other->name);
        return;
    }
    if (why) { message(C_WARN, "Can't switch yet", "%s", why); return; }
    int a = lib_active(L);
    const char *from = a >= 0 ? L->games[a].name : "the current game";
    char warn[820] = "", extra[120];
    if (!strcmp(g->status, "crashes") || !strcmp(g->status, "broken") || !strcmp(g->status, "partial")) {
        size_t nl = strlen(g->notes);
        bool dot = nl && (g->notes[nl - 1] == '.' || g->notes[nl - 1] == '!');
        snprintf(warn, sizeof(warn), "%s %s on Seedsow. %s%s\n\n", g->name,
                 g->status[0] == 'p' ? "only partly works" : "doesn't work", g->notes, nl && !dot ? "." : "");
    }
    if (lib_host_adds_settings(g, lib_host(L), extra, sizeof(extra)))
        settings_note(g, lib_host(L), extra, warn + strlen(warn), sizeof(warn) - strlen(warn));
    U.dlg = DLG_CONFIRM;
    U.act = ACT_SWITCH;
    U.act_arg = i;
    U.dlg_color = warn[0] ? C_WARN : C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Switch to %s?", g->name);
    if (lib_self_hosted(L, g) || (a >= 0 && lib_self_hosted(L, &L->games[a])))
        snprintf(U.dlg_body, sizeof(U.dlg_body), "%sBoth are %s, so the save stays as it is. %s", warn,
                 lib_host(L)->name, when_text_for(!g->builtin));
    else
        snprintf(U.dlg_body, sizeof(U.dlg_body), "%sYour save for %s is kept, and %s %s. %s", warn, from, g->name,
                 g->slot ? "picks up where you left off" : "starts with a new save", when_text_for(!g->builtin));
}

// ---- Convert
static int find_by_title(uint64_t tid) {
    for (int i = 0; i < U.lib.count; i++)
        if (U.lib.games[i].title_id && U.lib.games[i].title_id == tid) return i;
    return -1;
}

static const char *dump_kind(const NspInfo *n) {
    return n->with_update ? "Base game + update" : nsp_kind_name(n->kind);
}

static void draw_convert(void) {
    const int rowh = 88, per = LIST_H / rowh;
    ensure_visible(TAB_CONVERT, U.nsp_count, per);
    Rect area = {LEFT_X, LIST_Y, LEFT_W, per * rowh};
    if (!U.nsp_count) {
        panel((Rect){area.x, area.y, area.w, LIST_H - 8});
        gfx_text(FONT_BODY_BOLD, area.x + 28, area.y + 28, C_TEXT, "No game dumps found");
        char hint[220];
        snprintf(hint, sizeof(hint), "Put your dumps (.nsp, .nsz, .xci, .xcz or .nup) in SD:%s or the root of the SD "
                 "card, then press Y.", NSP_DIR);
        gfx_text_wrap(FONT_SMALL, area.x + 28, area.y + 64, area.w - 56, 6, C_DIM, hint);
    }
    list_rows(area, rowh, U.scroll[TAB_CONVERT], U.nsp_count, per, U.sel[TAB_CONVERT]);
    for (int k = 0; k < per && U.scroll[TAB_CONVERT] + k < U.nsp_count; k++) {
        int i = U.scroll[TAB_CONVERT] + k;
        NspInfo *n = &U.nsps[i];
        Rect r = {area.x, area.y + k * rowh, area.w, rowh};
        Color kc = n->kind == NSP_BASE ? C_GOOD : n->kind == NSP_UPDATE ? C_INFO : n->kind == NSP_DLC ? C_WARN : C_FAINT;
        Rect badge = {r.x + 14, r.y + 14, 60, 60};
        gfx_round(badge, 12, tint(kc, 45));
        text_center(FONT_TITLE, badge, kc, n->kind == NSP_BASE ? "G" : n->kind == NSP_UPDATE ? "U" : n->kind == NSP_DLC ? "D" : "?");
        gfx_text_ellipsis(FONT_BODY, r.x + 92, r.y + 14, r.w - 108, C_TEXT, n->name[0] ? n->name : n->file);
        char sub[96], sz[32];
        fmt_bytes(n->size, sz, sizeof(sz));
        snprintf(sub, sizeof(sub), "%s%s%s  \xe2\x80\xa2  %s", dump_kind(n), n->version[0] ? "  \xe2\x80\xa2  " : "",
                 n->version, sz);
        gfx_text_ellipsis(FONT_SMALL, r.x + 92, r.y + 48, r.w - 108, C_DIM, sub);
    }
    scrollbar(area, U.scroll[TAB_CONVERT], U.nsp_count, per);

    Rect d = {RIGHT_X, LIST_Y, RIGHT_W, LIST_H - 8};
    panel(d);
    int x = d.x + 20, w = d.w - 40, y = d.y + 20;
    char v[200], sz[32];
    if (U.nsp_count) {
        NspInfo *n = &U.nsps[U.sel[TAB_CONVERT]];
        if (!n->inspected) nsp_inspect(n);
        y += gfx_text_wrap(FONT_TITLE, x, y, w, 2, C_TEXT, n->name[0] ? n->name : n->file) + 6;
        gfx_text_ellipsis(FONT_SMALL, x, y, w, C_FAINT, n->path);
        y += 36;
        snprintf(v, sizeof(v), "%s (%s)", dump_kind(n), n->container);
        info_row(x, y, w, "Content", v, C_TEXT);
        y += INFO_H;
        if (n->title_id) snprintf(v, sizeof(v), "%016llX", (unsigned long long)n->title_id);
        else snprintf(v, sizeof(v), "unknown");
        info_row(x, y, w, "Title ID", v, C_TEXT);
        y += INFO_H;
        fmt_bytes(n->size, sz, sizeof(sz));
        if (n->ok && nup_is_name(n->path)) snprintf(v, sizeof(v), "%s, game files", sz);
        else if (n->ok && !n->files) snprintf(v, sizeof(v), "%s, cartridge image", sz);
        else if (n->ok) snprintf(v, sizeof(v), "%s, %d NCA%s%s%s", sz, n->ncas, n->ncas == 1 ? "" : "s", n->ticket ? ", ticket" : ", no ticket",
                            n->cnmt ? "" : ", no CNMT");
        else snprintf(v, sizeof(v), "%s: %s", sz, n->err[0] ? n->err : "not read");
        info_row(x, y, w, "Package", v, n->ok ? C_TEXT : C_BAD);
        y += INFO_H;
        int gi = n->title_id ? find_by_title(nsp_base_id(n->title_id)) : -1;
        Color lc = gi >= 0 ? C_GOOD : C_DIM;
        if (gi >= 0 && n->kind != NSP_DLC) {
            // a base game or an update of a game the library holds: newer, the same, or older?
            const Game *lg = &U.lib.games[gi];
            const char *have = lg->version[0] ? lg->version : "version unknown";
            switch (lib_version_relation(lg, version_code_from_text(n->version))) {
            case VER_NEWER: snprintf(v, sizeof(v), "Newer than your %s", have); break;
            case VER_SAME: snprintf(v, sizeof(v), "Same as your %s", have); break;
            case VER_OLDER:
                snprintf(v, sizeof(v), "Older than your %s", have);
                lc = C_WARN;
                break;
            default: snprintf(v, sizeof(v), "In the library (%s)", have); break;
            }
        } else if (gi >= 0) {
            const Game *lg = &U.lib.games[gi];
            bool in = lib_dlc_built_in(lg, n->title_id);
            snprintf(v, sizeof(v), "%s: %s", lg->name, in ? "added" : "not added yet");
        } else if (n->kind == NSP_BASE) snprintf(v, sizeof(v), "Not in the library yet");
        else snprintf(v, sizeof(v), "Its game isn't in the library");
        info_row(x, y, w, "Library", v, lc);
        y += INFO_H;
    } else {
        gfx_text(FONT_TITLE, x, y, C_TEXT, "Add games");
        y += 60;
    }
    snprintf(v, sizeof(v), "%s", U.keys_path[0] ? U.keys_path : "not found (SD:/switch/prod.keys)");
    info_row(x, y, w, "prod.keys", v, U.keys_path[0] ? C_GOOD : C_WARN);
    y += INFO_H;
    // optional: title keys for dumps without a usable ticket
    info_row(x, y, w, "title.keys", U.title_keys ? U.title_keys : "not found (SD:/switch/title.keys)",
             U.title_keys ? C_GOOD : C_DIM);
    const NspInfo *sel = U.nsp_count ? &U.nsps[U.sel[TAB_CONVERT]] : NULL;
    if (sel && sel->kind == NSP_DLC)
        notice_bottom(d.x + 20, d.y + d.h - 20, d.w - 40, C_WARN, "DLC",
               "Press A to add this DLC to its game. Press A again to remove it.");
    else if (sel && sel->kind == NSP_UPDATE)
        notice_bottom(d.x + 20, d.y + d.h - 20, d.w - 40, C_INFO, "Update",
               "Press A to update the game. The base game's dump has to be on the SD card too. Your save is kept.");
    else if (sel && nup_is_name(sel->path))
        notice_bottom(d.x + 20, d.y + d.h - 20, d.w - 40, C_GOOD, "Game",
               sel->with_update ? "Press A to add this game to the library. The update in the file is included."
                                : "Press A to add this game to the library.");
    else
        notice_bottom(d.x + 20, d.y + d.h - 20, d.w - 40, C_GOOD, "Game",
               "Press A to add this game to the library. An update for it on the SD card is included.");
}

// A on a dump in the Convert tab: add-on content is built into (or taken out of) its game.
static void convert_confirm(int k);

// The dump of a base game and the newest update for it on the SD card, from the selected dump.
static bool pick_dumps(const NspInfo *n, const NspInfo **base, const NspInfo **update) {
    *base = *update = NULL;
    uint64_t game = n->title_id ? nsp_base_id(n->title_id) : 0;
    if (n->kind == NSP_UPDATE) *update = n;
    else *base = n;
    // a base game's dump that holds its update too: another update dump is used only when newer
    int64_t best = n->with_update ? version_code_from_text(n->version) : -1;
    for (int i = 0; game && i < U.nsp_count; i++) {
        const NspInfo *o = &U.nsps[i];
        if (!o->title_id || nsp_base_id(o->title_id) != game) continue;
        if (o->kind == NSP_BASE && !*base) *base = o;
        if (o->kind == NSP_UPDATE && n->kind != NSP_UPDATE && version_code_from_text(o->version) > best) {
            best = version_code_from_text(o->version);
            *update = o;
        }
        if (o->kind == NSP_UPDATE && n->kind != NSP_UPDATE && !*update && !n->with_update) *update = o;
    }
    return *base != NULL;
}

// A dump whose title the list does not know: a cartridge image (or a file named without its ID) tells only when it
// is opened with the keys.
static bool title_unknown(const NspInfo *o) { return o->ok && !o->title_id && o->kind != NSP_UPDATE && o->kind != NSP_DLC; }

// After planning a base game: an update dump of the same game on the card that is newer than the plan's update
// (or the update a cartridge carries) takes its place. Update dumps whose version the list does not know are
// opened to find out.
static void plan_newer_update(const NspInfo *base) {
    static ConvertPlan alt;
    for (int i = 0; i < U.nsp_count; i++) {
        NspInfo *o = &U.nsps[i];
        if (o != base && !o->inspected) nsp_inspect(o);   // the list reads a dump's header only when it is selected
        if (o == base || !o->ok || o->kind != NSP_UPDATE || !o->title_id || nsp_base_id(o->title_id) != U.plan.app_id)
            continue;
        int64_t v = version_code_from_text(o->version);
        if (U.plan.has_update && v >= 0 && v <= (int64_t)U.plan.update_version) continue;
        char e[400];
        progress_cb(-1, "Looking at another update on the card");
        if (convert_plan(&U.lib, base->path, o->path, U.keys_path, &alt, e, sizeof(e)) && alt.has_update &&
            (!U.plan.has_update || alt.update_version > U.plan.update_version))
            U.plan = alt;
    }
}

static void convert_dumps(const NspInfo *n) {
    if (nup_is_name(n->path)) {   // a .nup holds its update and needs no keys
        char err[400];
        begin_progress("Reading the dump");
        progress_cb(-1, n->name[0] ? n->name : n->file);
        bool ok = convert_plan(&U.lib, n->path, NULL, U.keys_path, &U.plan, err, sizeof(err));
        U.dlg = DLG_NONE;
        if (!ok) {
            message(C_BAD, "The dump cannot be used", "%s", err);
            return;
        }
        U.allow_older = false;
        convert_confirm(0);
        return;
    }
    if (!U.keys_path[0]) {
        message(C_WARN, "prod.keys is missing", "Put your console's prod.keys at SD:/switch/prod.keys.");
        return;
    }
    const NspInfo *base, *update;
    bool found_base = false;
    char err[400];
    if (!pick_dumps(n, &base, &update) && n->cnmts >= 2) {
        base = n;   // it may hold the base game too (read with the keys below: the plan says for sure)
        update = NULL;
    } else if (!base) {
        // an update whose base game's dump the list cannot name: try the dumps of unknown title (cartridge images)
        begin_progress("Looking for the base game");
        for (int i = 0; i < U.nsp_count && !found_base; i++) {
            NspInfo *o = &U.nsps[i];
            if (o != n && !o->inspected) nsp_inspect(o);
            if (!title_unknown(o)) continue;
            progress_cb(-1, o->name[0] ? o->name : o->file);
            if (convert_plan(&U.lib, o->path, NULL, U.keys_path, &U.plan, err, sizeof(err)) &&
                U.plan.app_id == nsp_base_id(n->title_id)) {
                base = o;
                found_base = true;
            }
        }
        U.dlg = DLG_NONE;
        if (!found_base) {
            message(C_WARN, "Base game needed", "%s is an update. Put the base game's dump (%016llX) on the SD card "
                    "too.", n->name, (unsigned long long)nsp_base_id(n->title_id));
            return;
        }
        update = n;
    }
    begin_progress("Reading the dumps");
    progress_cb(-1, update ? "The base game and its update" : "The base game");
    bool ok = convert_plan(&U.lib, base->path, update ? update->path : NULL, U.keys_path, &U.plan, err, sizeof(err));
    // a base dump the list could not match by title (a cartridge image), or one that carries its own update:
    // a newer update dump on the card is used instead
    if (ok && (!base->title_id || !strcmp(U.plan.update_path, U.plan.base_path))) plan_newer_update(base);
    U.dlg = DLG_NONE;
    if (!ok) {
        message(C_BAD, "The dump cannot be used", "%s", err);
        return;
    }
    U.allow_older = false;
    if (U.plan.count > 1) {
        U.dlg = DLG_CHOOSE;
        U.dlg_color = C_ACCENT;
        U.choose_sel = 0;
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Which game?");
        return;
    }
    convert_confirm(0);
}

static void convert_confirm(int k) {
    const ConvertProgram *p = &U.plan.programs[k];
    U.plan_prog = k;
    const char *why = convert_blocker(&U.lib, &U.plan, k, true);
    if (why) {
        message(C_WARN, "Not possible right now", "%s", why);
        return;
    }
    char size[32], ver[96], lib[560] = "";
    fmt_bytes((int64_t)p->romfs_size, size, sizeof(size));
    bool upd = U.plan.has_update && p->with_update;
    unsigned code = upd ? U.plan.update_version : U.plan.base_version;
    if (U.plan.display_version[0])
        snprintf(ver, sizeof(ver), "v%s (%s v%u)", U.plan.display_version, upd ? "update" : "base game", code);
    else snprintf(ver, sizeof(ver), "%s v%u", upd ? "Update" : "Base game", code);
    bool older = false;
    if (p->library >= 0) {
        const Game *g = &U.lib.games[p->library];
        older = p->relation == VER_OLDER;
        const char *have = g->version[0] ? g->version : "(version unknown)";
        if (older)
            snprintf(lib, sizeof(lib), "\n\nThis is older than your %s. Your save might not work with it.", have);
        else if (p->relation == VER_SAME)
            snprintf(lib, sizeof(lib), "\n\nYou already have %s. It will be rebuilt.", have);
        else snprintf(lib, sizeof(lib), "\n\nThis replaces your %s. Your save is kept.", have);
        if (g->active) snprintf(lib + strlen(lib), sizeof(lib) - strlen(lib), " It's backed up first.");
        if (g->dlc[0]) snprintf(lib + strlen(lib), sizeof(lib) - strlen(lib), " Its DLC is added again.");
    }
    U.allow_older = older;
    U.act = ACT_CONVERT;
    U.dlg = DLG_CONFIRM;
    U.dlg_color = older ? C_WARN : C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "%s %s?", p->library >= 0 ? "Update" : "Convert", p->name);
    snprintf(U.dlg_body, sizeof(U.dlg_body), "%s, from %s%s (%s). This takes a few minutes for a big game.%s%s%s", ver,
             U.plan.base_file, U.plan.has_update && strcmp(U.plan.update_path, U.plan.base_path) ? " and its update" : "",
             size, p->note[0] ? "\n\nNote: " : "", p->note, lib);
}

// ---- the HOME name and icon of a .nup (which has neither): downloaded (titleinfo.h), typed, picked, or SeedSwap's
// own (the dump's name and SeedSwap's icon, as before). A Switch 1 dump gets only the icon: downloaded, picked, or
// its own.

static void hs_icon_clear(void) {
    free(U.hs_icon);
    U.hs_icon = NULL;
    U.hs_icon_n = 0;
    U.hs_icon_from[0] = 0;
    img_free(&U.hs_preview);
}

static void hs_icon_set(uint8_t *jpeg, size_t n, const char *from) {
    hs_icon_clear();
    U.hs_icon = jpeg;
    U.hs_icon_n = n;
    snprintf(U.hs_icon_from, sizeof(U.hs_icon_from), "%s", from);
    if (!img_decode_jpeg(jpeg, (int)n, &U.hs_preview)) memset(&U.hs_preview, 0, sizeof(U.hs_preview));
}

static void home_style_show(void) {
    U.dlg = DLG_HOMESTYLE;
    U.dlg_color = C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "%s on HOME", U.hs_dump_name);
}

static void home_style_open(int nsp) {
    const NspInfo *n = &U.nsps[nsp];
    hs_icon_clear();
    U.hs_nsp = nsp;
    U.hs_sel = 0;
    U.hs_icon_only = !nup_is_name(n->path);
    U.hs_id = n->title_id & ~0xfffull;
    U.hs_name[0] = U.hs_name_from[0] = U.hs_publisher[0] = U.hs_status[0] = 0;
    snprintf(U.hs_dump_name, sizeof(U.hs_dump_name), "%s", n->name[0] ? n->name : n->file);
    home_style_show();
}

static bool https_progress(size_t bytes, size_t total, void *user) {
    const char *what = user ? (const char *)user : "Downloading";
    char text[128];
    if (total) snprintf(text, sizeof(text), "%s: %zu%%", what, bytes * 100 / total);
    else snprintf(text, sizeof(text), "%s: %zu KB", what, bytes / 1024);
    return home_progress(total ? (float)bytes / (float)total : -1.0f, text);
}

static void home_style_download(void) {
    char name[128], publisher[96] = "", nerr[200] = "", ierr[200] = "";
    bool only = U.hs_icon_only, got_name = false;
    begin_progress(only ? "Downloading the icon" : "Downloading the name and icon");
    if (!only) {
        progress_cb(0.0f, "The name, from switchbrew.org");
        got_name = titleinfo_fetch_name(U.hs_id, name, sizeof(name), https_progress, "The name", nerr, sizeof(nerr));
    }
    progress_cb(only ? 0.0f : 0.5f, only ? "The icon, from Nintendo's US store page"
                                         : "The icon and publisher, from Nintendo's US store page");
    uint8_t *jpeg = NULL;
    size_t jn = 0;
    bool got_icon = titleinfo_fetch_icon(U.hs_id, &jpeg, &jn, publisher, sizeof(publisher), https_progress, "The icon",
                                         ierr, sizeof(ierr));
    if (got_name) {
        snprintf(U.hs_name, sizeof(U.hs_name), "%s", name);
        snprintf(U.hs_name_from, sizeof(U.hs_name_from), "From switchbrew.org");
    }
    if (publisher[0]) snprintf(U.hs_publisher, sizeof(U.hs_publisher), "%s", publisher);
    if (got_icon) hs_icon_set(jpeg, jn, "from Nintendo's store");
    if (only) {
        if (got_icon) U.hs_status[0] = 0;
        else snprintf(U.hs_status, sizeof(U.hs_status), "No icon: %s", ierr);
        app_log("HOME icon for %016llx: %s", (unsigned long long)U.hs_id, got_icon ? "downloaded" : ierr);
        home_style_show();
        return;
    }
    if (got_name && got_icon) U.hs_status[0] = 0;
    else if (got_name) snprintf(U.hs_status, sizeof(U.hs_status), "No icon: %s", ierr);
    else if (got_icon) snprintf(U.hs_status, sizeof(U.hs_status), "No name: %s", nerr);
    else snprintf(U.hs_status, sizeof(U.hs_status), "Nothing downloaded: %s", nerr);
    app_log("HOME name and icon for %016llx: name %s, icon %s", (unsigned long long)U.hs_id,
            got_name ? U.hs_name : nerr, got_icon ? "downloaded" : ierr);
    home_style_show();
}

static void home_style_type_name(void) {
    char out[128] = "";
    if (plat_keyboard("The game's name on HOME", U.hs_name[0] ? U.hs_name : U.hs_dump_name, out, sizeof(out))) {
        snprintf(U.hs_name, sizeof(U.hs_name), "%s", out);
        snprintf(U.hs_name_from, sizeof(U.hs_name_from), "Typed in");
        U.hs_status[0] = 0;
    }
}

static bool picture_name(const char *s) {
    const char *dot = strrchr(s, '.');
    return dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png"));
}

static int cmp_entry_name(const void *a, const void *b) {
    return strcasecmp(((const VfsEntry *)a)->name, ((const VfsEntry *)b)->name);
}

static void home_style_icons_open(void) {
    char dir[160];
    snprintf(dir, sizeof(dir), "%s/" TITLEINFO_ICON_DIR_NAME, SS_ROOT);
    vfs_mkdir(VFS_SD, dir);
    free(U.icons);
    U.icons = NULL;
    U.icon_count = 0;
    VfsEntry *e = NULL;
    int c = 0;
    if (vfs_list(VFS_SD, dir, &e, &c) != 0) c = 0;
    for (int i = 0; i < c; i++)
        if (!e[i].is_dir && picture_name(e[i].name)) e[U.icon_count++] = e[i];
    if (!U.icon_count) {
        free(e);
        snprintf(U.hs_status, sizeof(U.hs_status), "No pictures in SD:%s yet. Put .jpg or .png files there.", dir);
        return;
    }
    U.icons = e;
    qsort(U.icons, (size_t)U.icon_count, sizeof(VfsEntry), cmp_entry_name);
    U.icon_sel = U.icon_top = 0;
    U.dlg = DLG_ICONS;
}

static void home_style_icon_pick(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/" TITLEINFO_ICON_DIR_NAME "/%s", SS_ROOT, U.icons[U.icon_sel].name);
    void *data = NULL;
    size_t len = 0;
    uint8_t *jpeg = NULL;
    size_t jn = 0;
    if (read_blob(VFS_SD, path, 32u * 1024 * 1024, &data, &len) && titleinfo_icon_from_image(data, len, &jpeg, &jn)) {
        hs_icon_set(jpeg, jn, U.icons[U.icon_sel].name);
        U.hs_status[0] = 0;
    } else {
        snprintf(U.hs_status, sizeof(U.hs_status), "%s could not be read as a JPEG or PNG picture.",
                 U.icons[U.icon_sel].name);
    }
    free(data);
    home_style_show();
}

static void home_offer_go(void);

static void home_add_checkbox(void) {
    U.home_confirm_len = strlen(U.dlg_body);
    snprintf(U.dlg_body + U.home_confirm_len, sizeof(U.dlg_body) - U.home_confirm_len,
             "\n\nHide its update notice (Y): %s. Turn it on when this isn't the newest update.",
             U.home_remove_prompt ? "on" : "off");
}

// A dump picked on the HOME page: the game installed as a console title with its own HOME icon. Its icon is chosen
// first (a .nup's name too).
static void home_offer(void) {
    const NspInfo *n = &U.nsps[U.sel[TAB_CONVERT]];
    if (!n->inspected) nsp_inspect(&U.nsps[U.sel[TAB_CONVERT]]);
    if (!n->ok || n->kind == NSP_DLC) {
        message(C_WARN, "Not a game", "Only a base game (with or without its update) can go on HOME.");
        return;
    }
    home_style_open(U.sel[TAB_CONVERT]);
}

static void home_offer_go(void) {
    const NspInfo *n = &U.nsps[U.sel[TAB_CONVERT]];
    const NspInfo *base = n, *update = NULL;
    const char *base_path = n->path;
    char err[400];
    home_stub_drop();
    U.home_nup[0] = 0;
    if (nup_is_name(n->path)) {   // a .nup has no packages: a small one is made from its code (nupkg.h)
        snprintf(U.home_nup, sizeof(U.home_nup), "%s", n->path);
        begin_progress("Reading the dump");
        if (!nupkg_build(n->path, U.hs_name[0] ? U.hs_name : NULL, U.hs_publisher, U.hs_icon, U.hs_icon_n,
                         U.home_stub, sizeof(U.home_stub), home_progress, err, sizeof(err))) {
            message(C_BAD, "Can't add to HOME", "%s", err);
            return;
        }
        base_path = U.home_stub;
    } else if (!pick_dumps(n, &base, &update)) {
        if (n->cnmts < 2) {
            message(C_WARN, "Base game needed", "%s is an update. Put the base game's dump on the SD card too.", n->name);
            return;
        }
        base = n;   // it may hold the base game too
        update = NULL;
        base_path = base->path;
    } else base_path = base->path;
    begin_progress("Reading the dumps");
    progress_cb(-1, update ? "The base game and its update" : "The base game");
    bool ok = home_check(base_path, update ? update->path : NULL, U.keys_path, &U.home, err, sizeof(err));
    U.dlg = DLG_NONE;
    if (!ok) {
        home_stub_drop();
        message(C_BAD, "Can't add to HOME", "%s", err);
        return;
    }
    snprintf(U.home_base, sizeof(U.home_base), "%s", base_path);
    snprintf(U.home_update, sizeof(U.home_update), "%s", update ? update->path : "");
    U.home_ours = home_is_ours(U.home.app_id);
    if (U.home_nup[0]) {   // one press: into the library when it isn't there, onto HOME, into its own host
        int gi = game_by_title(U.home.app_id);
        bool convert = gi < 0 || !game_has_files(&U.lib.games[gi]);
        const char *why = home_nup_blocker(U.home.app_id);
        if (!why && convert)
            why = convert_plan(&U.lib, U.home_nup, NULL, U.keys_path, &U.plan, err, sizeof(err))
                      ? convert_blocker(&U.lib, &U.plan, 0, false) : err;
        if (why) {
            home_stub_drop();
            message(C_BAD, "Can't add to HOME", "%s", why);
            return;
        }
        U.act = ACT_HOME_ADD;
        U.dlg = DLG_CONFIRM;
        U.dlg_color = C_ACCENT;
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Add %s to HOME?", U.home.name);
        snprintf(U.dlg_body, sizeof(U.dlg_body), "%s puts it on HOME with its own icon. %sIt starts only while kaiHEN is "
                 "running, and keeps its own save.%s%s%s%s", convert ? "Adds the game to the library and" : "Takes the game "
                 "from the library and", convert ? "This takes a while for a big game. " : "",
                 U.home.signer[0] ? " It starts with the signature of host " : "", U.home.signer, U.home.signer[0] ? "." : "",
                 U.home_ours ? "\n\nSeedSwap added it before: A puts it there again, X takes it off HOME." : "");
        home_add_checkbox();
        return;
    }
    char size[32], ver[48];
    fmt_bytes(U.home.bytes, size, sizeof(size));
    if (U.home.display_version[0]) snprintf(ver, sizeof(ver), "v%s", U.home.display_version);
    else snprintf(ver, sizeof(ver), "version %u", U.home.version);
    U.act = ACT_HOME_ADD;
    U.dlg = DLG_CONFIRM;
    U.dlg_color = C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Add %s to HOME?", U.home.name);
    char signer[96] = "";
    if (U.home.signer[0]) snprintf(signer, sizeof(signer), " It starts with the signature of host %s.", U.home.signer);
    snprintf(U.dlg_body, sizeof(U.dlg_body), "Installs it on the SD card with its own HOME icon (%s, %s). "
             "It starts only while kaiHEN is running, and keeps its own save.%s%s", ver, size, signer,
             U.home_ours ? "\n\nSeedSwap added it before: A puts it there again, X takes it off HOME." : "");
    home_add_checkbox();
}

// ---- Home: the games SeedSwap installed on the HOME menu

static bool home_added_title(uint64_t id) {
    uint64_t base = nsp_base_id(id);
    for (int i = 0; i < U.home_count; i++)
        if (U.home_installs[i].app_id == base) return true;
    return false;
}

static void home_add_open(void) {
    U.home_pick_count = 0;
    int unread = 0;
    for (int i = 0; i < U.nsp_count; i++) unread += !U.nsps[i].inspected;
    if (unread > 4) begin_progress("Reading the dumps");
    // unadded games first, the ones already on HOME last (still selectable)
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < U.nsp_count && U.home_pick_count < MAX_NSPS; i++) {
            NspInfo *n = &U.nsps[i];
            if (!n->inspected) {
                if (unread > 4) progress_cb((float)i / (float)U.nsp_count, n->file);
                nsp_inspect(n);
            }
            if (!n->ok || n->kind == NSP_DLC) continue;
            bool added = home_added_title(n->title_id);
            if (added != (pass == 1)) continue;
            U.home_pick[U.home_pick_count] = i;
            U.home_pick_added[U.home_pick_count] = added;
            U.home_pick_count++;
        }
    if (!U.home_pick_count) {
        message(C_WARN, "No games to add", "Put a game dump (.nsp, .xci or .nup) on the SD card first.");
        return;
    }
    U.home_pick_sel = U.home_pick_top = 0;
    U.dlg = DLG_HOME_PICK;
    U.dlg_color = C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Add a game to HOME");
}

static void home_choose(void) {
    if (U.sel[TAB_HOME] >= U.home_count) {
        home_add_open();
        return;
    }
    U.home = U.home_installs[U.sel[TAB_HOME]];
    U.home_nup[0] = 0;
    U.home_action_sel = 0;
    U.dlg = DLG_HOME_ACTION;
    U.dlg_color = C_ACCENT;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "%s", U.home.name);
}

static void draw_home(void) {
    const int rowh = 88, per = LIST_H / rowh;
    int rows = U.home_count + 1;   // the installs, then the add row
    ensure_visible(TAB_HOME, rows, per);
    Rect area = {LEFT_X, LIST_Y, LEFT_W, per * rowh};
    list_rows(area, rowh, U.scroll[TAB_HOME], rows, per, U.sel[TAB_HOME]);
    for (int k = 0; k < per && U.scroll[TAB_HOME] + k < rows; k++) {
        int i = U.scroll[TAB_HOME] + k;
        Rect r = {area.x, area.y + k * rowh, area.w, rowh};
        if (i == U.home_count) {
            gfx_round((Rect){r.x + 14, r.y + 12, 64, 64}, 12, tint(C_ACCENT, 38));
            gfx_fill((Rect){r.x + 42, r.y + 27, 8, 34}, C_ACCENT);
            gfx_fill((Rect){r.x + 29, r.y + 40, 34, 8}, C_ACCENT);
            gfx_text(FONT_BODY_BOLD, r.x + 94, r.y + 16, C_TEXT, "Add a game to HOME");
            gfx_text(FONT_SMALL, r.x + 94, r.y + 46, C_DIM, "Pick a dump on the SD card");
            continue;
        }
        const HomeInstall *h = &U.home_installs[i];
        int gi = game_by_title(h->app_id);
        if (gi >= 0) game_icon(&U.lib.games[gi], (Rect){r.x + 14, r.y + 12, 64, 64}, false);
        else {
            gfx_round((Rect){r.x + 14, r.y + 12, 64, 64}, 12, tint(C_ACCENT, 28));
            char ini[4];
            initials(h->name, ini);
            text_center(FONT_HERO, (Rect){r.x + 14, r.y + 12, 64, 64}, C_TEXT, ini);
        }
        const char *ver = h->display_version[0] ? h->display_version
                          : gi >= 0 && U.lib.games[gi].version[0] ? U.lib.games[gi].version : "version ?";
        char sub[200];
        snprintf(sub, sizeof(sub), "%s%s%s", ver, h->signer[0] ? "  |  " : "", h->signer[0] ? h->signer : "");
        gfx_text_ellipsis(FONT_BODY_BOLD, r.x + 94, r.y + 14, r.w - 112, C_TEXT, h->name[0] ? h->name : "Unnamed");
        gfx_text_ellipsis(FONT_SMALL, r.x + 94, r.y + 48, r.w - 112, C_DIM, sub);
    }
    scrollbar(area, U.scroll[TAB_HOME], rows, per);

    Rect d = {RIGHT_X, LIST_Y, RIGHT_W, LIST_H - 8};
    panel(d);
    int x = d.x + 20, y = d.y + 20, w = d.w - 40;
    if (U.sel[TAB_HOME] >= U.home_count) {
        gfx_text(FONT_TITLE, x, y, C_TEXT, "HOME");
        gfx_text_wrap(FONT_BODY, x, y + 54, w, 6, C_DIM, "Games SeedSwap put on the HOME menu.");
        return;
    }
    const HomeInstall *h = &U.home_installs[U.sel[TAB_HOME]];
    y += gfx_text_wrap(FONT_TITLE, x, y, w, 2, C_TEXT, h->name);
    int gi = game_by_title(h->app_id);
    const char *ver = h->display_version[0] ? h->display_version
                      : gi >= 0 && U.lib.games[gi].version[0] ? U.lib.games[gi].version : "";
    char v[200];
    if (ver[0]) snprintf(v, sizeof(v), "%s (version %u)", ver, h->version);
    else snprintf(v, sizeof(v), "version %u", h->version);
    info_row(x, y + 8, w, "Version", v, C_TEXT);
    y += INFO_H;
    snprintf(v, sizeof(v), "%016llX", (unsigned long long)h->app_id);
    info_row(x, y, w, "Title ID", v, C_DIM);
    y += INFO_H;
    snprintf(v, sizeof(v), "%d file%s", h->contents, h->contents == 1 ? "" : "s");
    info_row(x, y, w, "Contents", v, C_TEXT);
    y += INFO_H;
    if (h->signer[0]) {
        info_row(x, y, w, "Signature", h->signer, C_TEXT);
        y += INFO_H;
    }
}

static void convert_activate(void) {
    NspInfo *n = &U.nsps[U.sel[TAB_CONVERT]];
    if (!n->inspected) nsp_inspect(n);
    if (n->kind != NSP_DLC) {
        if (!n->ok) { message(C_BAD, "The dump cannot be used", "%s: %s", n->file, n->err); return; }
        convert_dumps(n);
        return;
    }
    if (!n->inspected) nsp_inspect(n);
    if (!n->ok) { message(C_BAD, "The dump cannot be used", "%s: %s", n->file, n->err); return; }
    int gi = n->title_id ? find_by_title(nsp_base_id(n->title_id)) : -1;
    if (gi < 0) {
        message(C_WARN, "Game not in the library", "Add the game (%016llX) to the library first.",
                (unsigned long long)nsp_base_id(n->title_id));
        return;
    }
    Game *g = &U.lib.games[gi];
    const char *why = lib_dlc_blocker(&U.lib, gi);
    if (why) { message(C_WARN, "Not possible right now", "%s", why); return; }
    U.act_arg = gi;
    snprintf(U.act_path, sizeof(U.act_path), "%s", n->path);
    U.dlg = DLG_CONFIRM;
    if (lib_dlc_built_in(g, n->title_id)) {
        if (!g->dlc_removable) {
            message(C_INFO, "Already added", "%s is part of %s and can't be removed here: there's no copy of the game "
                    "without it on the SD card.", n->name, g->name);
            return;
        }
        U.act = ACT_DLC_REMOVE;
        U.dlg_color = C_WARN;
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Remove DLC from %s?", g->name);
        if (dlc_count(g) > 3)
            snprintf(U.dlg_body, sizeof(U.dlg_body), "This removes all of %s's DLC (%d add-ons). Your save isn't touched.",
                     g->name, dlc_count(g));
        else
            snprintf(U.dlg_body, sizeof(U.dlg_body), "This removes all of %s's DLC (%s). Your save isn't touched.", g->name,
                     g->dlc_names[0] ? g->dlc_names : n->name);
        return;
    }
    if (!U.keys_path[0] && !nup_is_name(n->path)) {   // a .nup needs no keys
        U.dlg = DLG_NONE;
        message(C_WARN, "prod.keys is missing", "Put your console's prod.keys at SD:/switch/prod.keys.");
        return;
    }
    U.act = ACT_DLC_ADD;
    U.dlg_color = C_ACCENT;
    U.dlc_all = false;
    U.dlc_all_n = 0;  // this game's dumps on the card that are not built in yet, this one too
    for (int i = 0; i < U.nsp_count; i++)
        if (U.nsps[i].kind == NSP_DLC && nsp_base_id(U.nsps[i].title_id) == nsp_base_id(n->title_id) &&
            !lib_dlc_built_in(g, U.nsps[i].title_id))
            U.dlc_all_n++;
    snprintf(U.dlg_title, sizeof(U.dlg_title), "Add DLC to %s?", g->name);
    snprintf(U.dlg_body, sizeof(U.dlg_body), "%s will be added to %s. You can remove it again later.", n->name, g->name);
    if (U.dlc_all_n > 1)
        snprintf(U.dlg_body + strlen(U.dlg_body), sizeof(U.dlg_body) - strlen(U.dlg_body),
                 "\n\nOr press X to add all %d of its DLC on the SD card at once.", U.dlc_all_n);
    if (g->host >= 0)
        snprintf(U.dlg_body + strlen(U.dlg_body), sizeof(U.dlg_body) - strlen(U.dlg_body),
                 "\n\nDon't do this while its host game is running.");
}

// ---- Saves
static void draw_saves(void) {
    Library *L = &U.lib;
    Rect c = {LEFT_X, LIST_Y, LEFT_W, LIST_H - 8};
    panel(c);
    int x = c.x + 20, w = c.w - 40, y = c.y + 20;
    char v[160], b[32];
    snprintf(v, sizeof(v), "%s save", lib_host(L)->name);
    gfx_text_ellipsis(FONT_TITLE, x, y, w, C_TEXT, v);
    y += 50;
    info_row(x, y, w, "Play user", L->play_user_set ? L->play_user_name : "Not chosen (press Y)",
             L->play_user_set ? C_TEXT : C_WARN);
    y += INFO_H;
    if (L->play_user_set)
        snprintf(v, sizeof(v), "%.8s\xe2\x80\xa6%s", L->play_user_hex, L->play_user_hex + 24);
    else snprintf(v, sizeof(v), "-");
    info_row(x, y, w, "User ID", v, C_DIM);
    y += INFO_H;
    if (!L->play_user_has_save) snprintf(v, sizeof(v), "No save yet");
    else if (!L->current_save_ok) snprintf(v, sizeof(v), "Could not read it");
    else {
        fmt_bytes(L->current_save.bytes, b, sizeof(b));
        snprintf(v, sizeof(v), "%d file%s, %s", L->current_save.files, L->current_save.files == 1 ? "" : "s", b);
    }
    info_row(x, y, w, "Now holds", v, L->current_save_ok ? C_TEXT : C_WARN);
    y += INFO_H;
    int a = lib_active(L);
    info_row(x, y, w, "Belongs to", a >= 0 ? L->games[a].name : "-", C_TEXT);
    y += INFO_H + 18;
    gfx_text(FONT_BODY_BOLD, x, y, C_TEXT, "Kept game saves");
    y += 38;
    int shown = 0;
    for (int i = 0; i < L->count && y < c.y + c.h - 120; i++) {
        const Game *g = &L->games[i];
        if (!g->slot) continue;
        fmt_bytes(g->slot_stats.bytes, b, sizeof(b));
        snprintf(v, sizeof(v), "%d file%s, %s", g->slot_stats.files, g->slot_stats.files == 1 ? "" : "s", b);
        int vw = gfx_text_width(FONT_SMALL, v);
        gfx_circle(x + 5, y + 15, 4, C_ACCENT);
        gfx_text_ellipsis(FONT_BODY, x + 20, y, w - 20 - vw - 16, C_TEXT, g->name);
        gfx_text(FONT_SMALL, x + w - vw, y + 3, C_DIM, v);
        y += 34;
        shown++;
    }
    if (!shown) gfx_text(FONT_SMALL, x, y, C_DIM, "None yet.");
    if (!L->play_user_set)
        notice_bottom(c.x + 20, c.y + c.h - 20, c.w - 40, C_WARN, NULL, "Press Y to choose who plays.");

    // backups
    Rect d = {RIGHT_X, LIST_Y, RIGHT_W, LIST_H - 8};
    panel(d);
    snprintf(v, sizeof(v), "Backups (%d)", L->backup_count);
    gfx_text(FONT_TITLE, d.x + 20, d.y + 20, C_TEXT, v);
    gfx_text(FONT_SMALL, d.x + 20, d.y + 60, C_DIM, "Made before every switch. The last 30 are kept.");
    const int rowh = 72, per = (d.h - 112) / rowh;
    ensure_visible(TAB_SAVES, L->backup_count, per);
    Rect area = {d.x + 10, d.y + 96, d.w - 20 - 10, per * rowh};
    if (!L->backup_count) gfx_text_wrap(FONT_BODY, area.x + 10, area.y + 8, area.w - 16, 3, C_DIM, "No backups yet. Press X to make one now.");
    list_rows(area, rowh, U.scroll[TAB_SAVES], L->backup_count, per, U.sel[TAB_SAVES]);
    for (int k = 0; k < per && U.scroll[TAB_SAVES] + k < L->backup_count; k++) {
        int i = U.scroll[TAB_SAVES] + k;
        const Backup *bk = &L->backups[i];
        Rect r = {area.x, area.y + k * rowh, area.w, rowh};
        int gi = find_game(bk->game);
        gfx_text(FONT_BODY, r.x + 18, r.y + 10, C_TEXT, bk->when);
        fmt_bytes(bk->st.bytes, b, sizeof(b));
        snprintf(v, sizeof(v), "%s  \xe2\x80\xa2  %d file%s, %s", gi >= 0 ? L->games[gi].name : bk->game, bk->st.files,
                 bk->st.files == 1 ? "" : "s", b);
        gfx_text_ellipsis(FONT_SMALL, r.x + 18, r.y + 42, r.w - 36, C_DIM, v);

    }
    scrollbar(area, U.scroll[TAB_SAVES], L->backup_count, per);
}

// ---- Mods
static void load_mods(void) {
    Library *L = &U.lib;
    U.mod_row_count = 0;
    for (int i = 0; i < L->count; i++) {
        ModSet *s = &U.mod_sets[i];
        if (lib_mods_scan(L, i, s) < 0) continue;
        for (int k = 0; k < s->count; k++) U.mod_rows[U.mod_row_count++] = (ModRow){i, k};
        if (!s->count && (s->applied || s->partial)) U.mod_rows[U.mod_row_count++] = (ModRow){i, -1};
    }
    U.ktitle_count = lib_kaihen_titles(L, U.ktitles, KAIHEN_TITLES_MAX);
    for (int i = 0; i < U.ktitle_count; i++) {
        const KaihenTitle *t = &U.ktitles[i];
        ModSet *s = &U.mod_sets[MAX_GAMES + i];
        Game *g = &U.kgames[i];
        memset(g, 0, sizeof(*g));
        snprintf(g->id, sizeof(g->id), "%016llx", (unsigned long long)t->id);
        snprintf(g->name, sizeof(g->name), "%s", t->name);
        g->title_id = t->id;
        mods_scan(t->id, t->rec, s);
        for (int k = 0; k < s->count; k++) U.mod_rows[U.mod_row_count++] = (ModRow){MAX_GAMES + i, k};
        if (!s->count && s->applied) U.mod_rows[U.mod_row_count++] = (ModRow){MAX_GAMES + i, -1};
    }
    U.mods_loaded = true;
}

// a mod's state: the tag on its row and a line for the details
static void mod_state(const ModSet *s, int k, const char **tag, Color *c, const char **line) {
    if (k < 0) { *tag = "Built in"; *c = C_WARN; *line = "Its folder is gone. Press X to take it off."; return; }
    const ModInfo *m = &s->mods[k];
    if (m->problem[0]) { *tag = "Can't use"; *c = C_BAD; *line = m->problem; }
    else if (m->on && m->applied) { *tag = "Built in"; *c = C_GOOD; *line = NULL; }
    else if (m->on) { *tag = "On"; *c = C_WARN; *line = "Not built in yet. Press X."; }
    else if (m->applied) { *tag = "Off"; *c = C_WARN; *line = "Still built in. Press X to take it out."; }
    else { *tag = "Off"; *c = C_FAINT; *line = NULL; }
}

static void draw_mods(void) {
    Library *L = &U.lib;
    if (!U.mods_loaded) load_mods();
    Rect d = {RIGHT_X, LIST_Y, RIGHT_W, LIST_H - 8};
    if (!U.mod_row_count) {
        Rect c = {LEFT_X, LIST_Y, EDGE_X + EDGE_W - LEFT_X, LIST_H - 8};
        panel(c);
        int x = c.x + 28, w = c.w - 56, y = c.y + 28;
        gfx_text(FONT_TITLE, x, y, C_TEXT, "No mods yet");
        y += 56;
        char where[320];
        snprintf(where, sizeof(where), "Put each mod in its own folder under SD:%s/<title ID>/, laid out as for "
                 "LayeredFS: romfs/ for game files, exefs/ for code, exefs_patches/ for IPS and pchtxt patches.", MODS_DIR);
        y += gfx_text_wrap(FONT_BODY, x, y, w, 4, C_DIM, where) + 18;
        gfx_text_wrap(FONT_BODY, x, y, w, 4, C_DIM,
                      "SeedSwap builds them into the game's files, so they work in any host, for Switch 1 and "
                      "Switch 2 games. The title ID is on the game's Library page.");
        return;
    }
    const int rowh = 76, per = LIST_H / rowh;
    ensure_visible(TAB_MODS, U.mod_row_count, per);
    Rect area = {LEFT_X, LIST_Y, LEFT_W, per * rowh};
    list_rows(area, rowh, U.scroll[TAB_MODS], U.mod_row_count, per, U.sel[TAB_MODS]);
    for (int k = 0; k < per && U.scroll[TAB_MODS] + k < U.mod_row_count; k++) {
        const ModRow *mr = &U.mod_rows[U.scroll[TAB_MODS] + k];
        const Game *g = row_game(mr->game);
        const ModSet *s = &U.mod_sets[mr->game];
        Rect r = {area.x, area.y + k * rowh, area.w, rowh};
        game_icon(g, (Rect){r.x + 14, r.y + 14, 48, 48}, false);
        const char *tag, *line;
        Color c;
        mod_state(s, mr->mod, &tag, &c, &line);
        int tw = gfx_text_width(FONT_SMALL, tag) + 22, bx = r.x + r.w - 16 - tw;
        pill(bx, r.y + 12, tag, tint(c, 45), c);
        gfx_text_ellipsis(FONT_BODY, r.x + 78, r.y + 12, bx - (r.x + 78) - 10, C_TEXT,
                          mr->mod >= 0 ? s->mods[mr->mod].name : "Mods built in");
        gfx_text_ellipsis(FONT_SMALL, r.x + 78, r.y + 44, r.w - 94, C_DIM, g->name);
    }
    scrollbar(area, U.scroll[TAB_MODS], U.mod_row_count, per);

    // detail
    panel(d);
    const ModRow *mr = &U.mod_rows[U.sel[TAB_MODS]];
    const Game *g = row_game(mr->game);
    const ModSet *s = &U.mod_sets[mr->game];
    const ModInfo *m = mr->mod >= 0 ? &s->mods[mr->mod] : NULL;
    bool kai = row_kaihen(mr->game) != NULL;
    int x = d.x + 20, w = d.w - 40, y = d.y + 20;
    y += gfx_text_wrap(FONT_TITLE, x, y, w, 2, C_TEXT, m ? m->name : "Mods built in");
    gfx_text_ellipsis(FONT_BODY, x, y + 2, w, C_DIM, g->name);
    y += gfx_line_height(FONT_BODY) + 12;
    const char *tag, *line;
    Color c;
    mod_state(s, mr->mod, &tag, &c, &line);
    pill(x, y, tag, tint(c, 45), c);
    y += 28 + 18;
    char v[200], a[32];
    if (m) {
        if (m->romfs_files) {
            fmt_bytes(m->romfs_bytes, a, sizeof(a));
            snprintf(v, sizeof(v), "%d file%s, %s", m->romfs_files, m->romfs_files == 1 ? "" : "s", a);
        } else snprintf(v, sizeof(v), "None");
        info_row(x, y, w, "Game files", v, m->romfs_files ? C_TEXT : C_DIM);
        y += INFO_H;
        v[0] = 0;
        if (m->patches) snprintf(v, sizeof(v), "%d patch%s", m->patches, m->patches == 1 ? "" : "es");
        if (m->modules)
            snprintf(v + strlen(v), sizeof(v) - strlen(v), "%s%d module%s", v[0] ? ", " : "", m->modules,
                     m->modules == 1 ? "" : "s");
        info_row(x, y, w, "Code", v[0] ? v : "None", v[0] ? C_TEXT : C_DIM);
        y += INFO_H;
    }
    int usable = 0;
    for (int i = 0; i < s->count; i++) usable += !s->mods[i].problem[0];
    snprintf(v, sizeof(v), "%d of %d %s", s->applied, usable, kai ? "in kaiHEN's folder" : "built in");
    info_row(x, y, w, "This game", v, C_TEXT);
    y += INFO_H;
    snprintf(v, sizeof(v), "%016llX", (unsigned long long)g->title_id);
    info_row(x, y, w, "Folder", v, C_DIM);
    y += INFO_H;
    // what X does, or why it can't yet
    const char *why = row_blocker(mr->game), *nt = NULL, *nb = NULL;
    char body[300];
    Color nc = C_INFO;
    int on = mods_on(s);
    if (why) nt = kai ? "Can't copy yet" : "Can't build in yet", nb = why, nc = C_WARN;
    else if (s->partial) nt = "Stopped part way", nb = "Press X to build the mods in again.", nc = C_WARN;
    else if (m && m->problem[0]) nt = "Can't use this mod", nb = m->problem, nc = C_BAD;
    else if (s->pending) {
        if (on && kai)
            snprintf(body, sizeof(body), "Press X to copy %d mod%s into kaiHEN's folder for %s.", on, on == 1 ? "" : "s",
                     g->name);
        else if (on) snprintf(body, sizeof(body), "Press X to build %d mod%s into %s.", on, on == 1 ? "" : "s", g->name);
        else snprintf(body, sizeof(body), "Press X to take the mods off %s.", g->name);
        nt = "Changes waiting", nb = body;
    }
    int note_bottom = d.y + d.h - 20;
    if (nb) {
        notice_bottom(x, note_bottom, w, nc, nt, nb);
        note_bottom -= notice_height(w, nt, nb) + 12;
    }
    if (line && !nb && note_bottom - y > 30)
        gfx_text_wrap(FONT_SMALL, x, y + 8, w, 2, c == C_FAINT ? C_DIM : c, line);
    else if (kai && !nb && note_bottom - y > 60)
        gfx_text_wrap(FONT_SMALL, x, y + 8, w, 3, C_DIM,
                      "This game runs as itself: kaiHEN reads its mods when it starts. kaiHEN can't patch code "
                      "stored with ZBIC, as most Switch 2 games have it.");
    else if (ADD_TO_HOME && !kai && !lib_self_hosted(L, g) && home_is_ours(g->title_id) && note_bottom - y > 60)
        gfx_text_wrap(FONT_SMALL, x, y + 8, w, 3, C_DIM,
                      "From HOME the game reads its installed files. For mods there, make it a host (-) and switch "
                      "this copy into it.");
}

static void mods_toggle(void) {
    if (!U.mod_row_count) return;
    const ModRow *mr = &U.mod_rows[U.sel[TAB_MODS]];
    if (mr->mod < 0) return;
    ModSet *s = &U.mod_sets[mr->game];
    ModInfo *m = &s->mods[mr->mod];
    if (m->problem[0]) { message(C_WARN, m->name, "%s", m->problem); return; }
    const KaihenTitle *kt = row_kaihen(mr->game);
    if (kt ? !mods_set_on(kt->rec, m->name, !m->on) : !lib_mods_set_on(&U.lib, mr->game, m->name, !m->on)) {
        message(C_BAD, "Not changed", "mods.ini could not be written.");
        return;
    }
    m->on = !m->on;
    mods_update_pending(s);
}

static void mods_confirm(void) {
    if (!U.mod_row_count) return;
    Library *L = &U.lib;
    int gi = U.mod_rows[U.sel[TAB_MODS]].game;
    const Game *g = row_game(gi);
    const ModSet *s = &U.mod_sets[gi];
    const char *why = row_blocker(gi);
    bool kai = row_kaihen(gi) != NULL;
    (void)L;
    if (why) { message(C_WARN, kai ? "Can't copy yet" : "Can't build in yet", "%s", why); return; }
    int on = mods_on(s);
    if (!on && !s->applied && !s->partial) {
        message(C_INFO, "Nothing to build in", "Turn a mod on with A first.");
        return;
    }
    int64_t bytes = 0;
    for (int i = 0; i < s->count; i++)
        if (s->mods[i].on && !s->mods[i].problem[0]) bytes += s->mods[i].romfs_bytes;
    char size[32];
    fmt_bytes(bytes, size, sizeof(size));
    U.dlg = DLG_CONFIRM;
    U.act = ACT_MODS_APPLY;
    U.act_arg = gi;
    U.dlg_color = C_ACCENT;
    if (on && kai) {
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Copy mods for %s?", g->name);
        snprintf(U.dlg_body, sizeof(U.dlg_body), "%d mod%s go%s into kaiHEN's folder for the game%s%s%s. kaiHEN loads "
                 "them when the game starts. Mods that are off come out again.\n\nB stops it.", on, on == 1 ? "" : "s",
                 on == 1 ? "es" : "", bytes ? " (" : "", bytes ? size : "", bytes ? " to copy)" : "");
    } else if (on) {
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Build mods into %s?", g->name);
        snprintf(U.dlg_body, sizeof(U.dlg_body), "%d mod%s go%s into the game's files on the SD card%s%s%s. Mods that "
                 "are off come out again.\n\nB stops it.", on, on == 1 ? "" : "s", on == 1 ? "es" : "",
                 bytes ? " (" : "", bytes ? size : "", bytes ? " to copy)" : "");
    } else {
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Take the mods off %s?", g->name);
        snprintf(U.dlg_body, sizeof(U.dlg_body), kai ? "SeedSwap's copies come out of kaiHEN's folder."
                                                     : "The game goes back to its own files.");
    }
}

// ---- Log
static void draw_log(void) {
    Rect d = {LEFT_X, LIST_Y, EDGE_X + EDGE_W - LEFT_X, LIST_H - 8};
    panel(d);
    if (!U.log) load_log();
    char where[SS_PATH_MAX + 4];
    snprintf(where, sizeof(where), "SD:%s", LOG_PATH);
    gfx_text(FONT_SMALL, d.x + 24, d.y + 14, C_FAINT, where);
    const char *kai = lib_kaihen_text();
    gfx_text(FONT_SMALL, d.x + d.w - 24 - gfx_text_width(FONT_SMALL, kai), d.y + 14, C_DIM, kai);
    gfx_fill((Rect){d.x + 24, d.y + 44, d.w - 48, 1}, C_LINE);
    int lh = gfx_line_height(FONT_SMALL), per = (d.h - 74) / lh;
    int max_scroll = U.log_lines > per ? U.log_lines - per : 0;
    if (U.log_scroll > max_scroll) U.log_scroll = max_scroll;
    int first = U.log_lines - per - U.log_scroll;
    if (first < 0) first = 0;
    int line = 0, y = d.y + 54;
    for (char *p = U.log; *p && y < d.y + d.h - lh;) {
        char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (line >= first) {
            char buf[300];
            snprintf(buf, sizeof(buf), "%.*s", (int)(len < 299 ? len : 299), p);
            Color c = strstr(buf, "ERROR") ? C_BAD : strstr(buf, "] switch") ? C_ACCENT : C_DIM;
            gfx_text_ellipsis(FONT_SMALL, d.x + 24, y, d.w - 48, c, buf);
            y += lh;
        }
        line++;
        if (!nl) break;
        p = nl + 1;
    }
    if (!U.log_lines) gfx_text(FONT_BODY, d.x + 24, d.y + 24, C_DIM, "Nothing logged yet.");
    scrollbar((Rect){d.x + d.w - 20, d.y + 54, 0, d.h - 74}, max_scroll - U.log_scroll, U.log_lines, per);
}

// ---- frame
static void redraw(void) {
    Canvas *c = plat_frame_begin();
    gfx_begin(c);
    ui_draw();
    plat_frame_end();
}

void ui_draw(void) {
    if (U.dlg == DLG_NONE && lib_cleanup_note()[0]) {   // once, after the start that cleaned up
        message(C_ACCENT, "Old loader cleaned up", "%s%s", lib_cleanup_note(),
                U.lib.old_loader_gone ? "\n\nRestart the console to turn kaiHEN's LayeredFS on." : "");
        lib_cleanup_note_clear();
    }
    gfx_clear_gradient(C_BG_TOP, C_BG);

    draw_header();
    const char *st;
    Color sc;
    loader_status(&st, &sc);
    draw_sidebar(st, sc);
    switch (U.tab) {
    case TAB_LIBRARY: {
        draw_library();
        // Y deletes here (B is what people press to close things); Convert's Y reloads the library too
        bool add = U.lib.count && U.lib.games[U.sel[TAB_LIBRARY]].unknown;
        Hint h[] = {{"A", add ? "Add" : "Switch"}, {"X", "Patches"}, {"Y", "Delete"}, {"-", "Hosts"}, {"LR", "Pages"},
                    {"+", "Exit"}};
        draw_footer(h, 6);
        break;
    }
    case TAB_CONVERT: {
        draw_convert();
        bool dlc = U.nsp_count && U.nsps[U.sel[TAB_CONVERT]].kind == NSP_DLC;
        Hint h[] = {{"A", dlc ? "Add / remove DLC" : "Convert"}, {"Y", "Refresh"}, {"LR", "Pages"}, {"+", "Exit"}};
        draw_footer(U.nsp_count ? h : h + 1, U.nsp_count ? 4 : 3);
        break;
    }
    case TAB_HOME: {
        draw_home();
        const char *a = U.sel[TAB_HOME] >= U.home_count ? "Add" : "Choose";
        if (U.vl_hidden) {
            Hint h[] = {{"A", a}, {"Y", "Show update notices"}, {"LR", "Pages"}, {"+", "Exit"}};
            draw_footer(h, 4);
        } else {
            Hint h[] = {{"A", a}, {"LR", "Pages"}, {"+", "Exit"}};
            draw_footer(h, 3);
        }
        break;
    }
    case TAB_SAVES: {
        draw_saves();
        Hint h[] = {{"A", "Restore"}, {"X", "Back up now"}, {"Y", "Play user"}, {"LR", "Pages"}, {"+", "Exit"}};
        draw_footer(h, 5);
        break;
    }
    case TAB_MODS: {
        draw_mods();
        const ModRow *mr = U.mod_row_count ? &U.mod_rows[U.sel[TAB_MODS]] : NULL;
        bool on = mr && mr->mod >= 0 && U.mod_sets[mr->game].mods[mr->mod].on;
        Hint h[] = {{"A", on ? "Turn off" : "Turn on"}, {"X", mr && row_kaihen(mr->game) ? "Copy" : "Build in"},
                    {"Y", "Refresh"}, {"LR", "Pages"},
                    {"+", "Exit"}};
        bool a = mr && mr->mod >= 0 && !U.mod_sets[mr->game].mods[mr->mod].problem[0];
        draw_footer(!mr ? h + 2 : a ? h : h + 1, !mr ? 3 : a ? 5 : 4);
        break;
    }
    case TAB_LOG: {
        draw_log();
        Hint h[] = {{"Y", "Reload"}, {"LR", "Pages"}, {"+", "Exit"}};
        draw_footer(h, 3);
        break;
    }
    }

    draw_dialog();
}

bool ui_input(uint64_t b) {
    if (U.dlg == DLG_MESSAGE) {
        if (b & (BTN_A | BTN_B)) U.dlg = DLG_NONE;
        return true;
    }
    if (U.dlg == DLG_CHOOSE) {
        int dy = (b & BTN_DOWN ? 1 : 0) - (b & BTN_UP ? 1 : 0);
        if (dy && U.plan.count) U.choose_sel = (U.choose_sel + dy + U.plan.count) % U.plan.count;
        if (b & BTN_A) {
            U.dlg = DLG_NONE;
            convert_confirm(U.choose_sel);
        } else if (b & BTN_B) U.dlg = DLG_NONE;
        return true;
    }
    if (U.dlg == DLG_HOMESTYLE) {
        int dy = (b & BTN_DOWN ? 1 : 0) - (b & BTN_UP ? 1 : 0);
        if (dy) U.hs_sel = (U.hs_sel + dy + hs_rows()) % hs_rows();
        int row = hs_row(U.hs_sel);
        if (b & BTN_A) {
            if (row == 0) home_style_download();
            else if (row == 1) home_style_type_name();
            else if (row == 2) home_style_icons_open();
            else {
                if (U.hs_icon_only && U.hs_icon && !titleinfo_icon_fit(&U.hs_icon, &U.hs_icon_n, HOME_ICON_MAX)) {
                    app_log("HOME: the chosen icon is over %u KB even saved smaller; the dump's is used",
                            HOME_ICON_MAX / 1024);
                    hs_icon_clear();
                }
                U.dlg = DLG_NONE;
                U.sel[TAB_CONVERT] = U.hs_nsp;
                home_offer_go();
            }
        } else if (b & BTN_X) {
            if (row == 1) U.hs_name[0] = 0;
            if (row == 2) hs_icon_clear();
        } else if (b & BTN_B) {
            U.dlg = DLG_NONE;
        }
        return true;
    }
    if (U.dlg == DLG_ICONS) {
        int dy = (b & BTN_DOWN ? 1 : 0) - (b & BTN_UP ? 1 : 0);
        if (dy && U.icon_count) U.icon_sel = (U.icon_sel + dy + U.icon_count) % U.icon_count;
        if (U.icon_sel < U.icon_top) U.icon_top = U.icon_sel;
        if (U.icon_sel >= U.icon_top + HOST_ROWS) U.icon_top = U.icon_sel - HOST_ROWS + 1;
        if ((b & BTN_A) && U.icon_count) home_style_icon_pick();
        else if (b & BTN_B) home_style_show();
        return true;
    }
    if (U.dlg == DLG_HOSTS) {
        int dy = (b & BTN_DOWN ? 1 : 0) - (b & BTN_UP ? 1 : 0), rows = U.host_row_count;
        if (dy && rows) U.host_sel = (U.host_sel + dy + rows) % rows;
        if (U.host_sel < U.host_top) U.host_top = U.host_sel;
        if (U.host_sel >= U.host_top + HOST_ROWS) U.host_top = U.host_sel - HOST_ROWS + 1;
        if (b & BTN_A) hosts_choose();
        else if (b & BTN_B) U.dlg = DLG_NONE;
        return true;
    }
    if (U.dlg == DLG_USERS) {
        int dy = (b & BTN_DOWN ? 1 : 0) - (b & BTN_UP ? 1 : 0);
        if (dy && U.user_count) U.user_sel = (U.user_sel + dy + U.user_count) % U.user_count;
        if (b & BTN_A) users_choose();
        else if (b & BTN_Y) users_keep_out();
        else if (b & BTN_B) U.dlg = DLG_NONE;
        return true;
    }
    if (U.dlg == DLG_HOME_PICK) {
        int dy = (b & BTN_DOWN ? 1 : 0) - (b & BTN_UP ? 1 : 0);
        if (dy && U.home_pick_count) U.home_pick_sel = (U.home_pick_sel + dy + U.home_pick_count) % U.home_pick_count;
        if (U.home_pick_sel < U.home_pick_top) U.home_pick_top = U.home_pick_sel;
        if (U.home_pick_sel >= U.home_pick_top + HOST_ROWS) U.home_pick_top = U.home_pick_sel - HOST_ROWS + 1;
        if ((b & BTN_A) && U.home_pick_count) {
            U.dlg = DLG_NONE;
            U.sel[TAB_CONVERT] = U.home_pick[U.home_pick_sel];
            home_offer();
        } else if (b & BTN_B) U.dlg = DLG_NONE;
        return true;
    }
    if (U.dlg == DLG_HOME_ACTION) {
        int dy = (b & BTN_DOWN ? 1 : 0) - (b & BTN_UP ? 1 : 0);
        if (dy) U.home_action_sel = (U.home_action_sel + dy + 2) % 2;
        if (b & BTN_A) {
            bool rm = U.home_action_sel == 0;
            U.act = rm ? ACT_HOME_REMOVE : ACT_HOME_UPDATE_PROMPT;
            U.dlg = DLG_CONFIRM;
            U.dlg_color = rm ? C_WARN : C_ACCENT;
            if (rm) {
                snprintf(U.dlg_title, sizeof(U.dlg_title), "Remove %s from HOME?", U.home.name);
                snprintf(U.dlg_body, sizeof(U.dlg_body), "Its save there is kept.%s",
                         hosts_find(&U.lib.hs, U.home.app_id) >= 0 ? " Its files go back to the library." : "");
            } else {
                snprintf(U.dlg_title, sizeof(U.dlg_title), "Hide the update notice of %s?", U.home.name);
                snprintf(U.dlg_body, sizeof(U.dlg_body), "The console then takes version %u as the newest, so HOME "
                         "stops asking to update it. Y on the HOME page undoes it.", U.home.version);
            }
        } else if (b & BTN_B) U.dlg = DLG_NONE;
        return true;
    }
    if (U.dlg == DLG_CONFIRM) {
        if (b & BTN_A) run_action();
        else if ((b & BTN_X) && U.act == ACT_DLC_ADD && U.dlc_all_n > 1) {
            U.dlc_all = true;
            run_action();
        } else if ((b & BTN_X) && U.act == ACT_HOME_ADD && U.home_ours) {
            U.act = ACT_HOME_REMOVE;
            run_action();
        } else if ((b & BTN_X) && U.act == ACT_DELETE_GAME && U.del_saves_offer) {
            U.del_saves = true;
            run_action();
        } else if ((b & BTN_Y) && U.act == ACT_HOME_ADD) {
            U.home_remove_prompt = !U.home_remove_prompt;
            U.dlg_body[U.home_confirm_len] = 0;
            home_add_checkbox();
        } else if (b & BTN_B) {
            bool back = U.act == ACT_SET_USER, back_hosts = U.act == ACT_ADD_HOST;   // back to the list
            int sel = U.host_sel, top = U.host_top;
            U.dlg = DLG_NONE;
            if (U.act == ACT_HOME_ADD) {
                home_stub_drop();
                U.home_nup[0] = 0;
            }
            U.act = ACT_NONE;
            if (back) open_users_at(U.users[U.user_sel].hex);
            if (back_hosts) { open_hosts(); U.host_sel = sel; U.host_top = top; }
        }
        return true;
    }
    if (U.auto_compat) {
        // Once, at start: the active game gets its look (and its patches) without being asked.
        U.auto_compat = false;
        int a = lib_active(&U.lib);
        if (a >= 0 && lib_compat_wanted(&U.lib, a)) {
            U.act = ACT_COMPAT;
            U.act_arg = a;
            U.compat_auto_run = true;
            run_action();
            return true;
        }
    }
    if (b & BTN_PLUS) return false;
    if (b & (BTN_L | BTN_ZL)) {
        U.tab = (U.tab + TAB_COUNT - 1) % TAB_COUNT;
        if (!ADD_TO_HOME && U.tab == TAB_HOME) U.tab--;
        if (U.tab == TAB_LOG) load_log();
    }
    if (b & (BTN_R | BTN_ZR)) {
        U.tab = (U.tab + 1) % TAB_COUNT;
        if (!ADD_TO_HOME && U.tab == TAB_HOME) U.tab++;
        if (U.tab == TAB_LOG) load_log();
    }
    if ((b & (BTN_L | BTN_ZL | BTN_R | BTN_ZR)) && U.tab == TAB_MODS) U.mods_loaded = false;
    int dy = (b & BTN_DOWN ? 1 : 0) - (b & BTN_UP ? 1 : 0);
    if (U.tab == TAB_LOG) {
        U.log_scroll -= dy * 3;
        if (U.log_scroll < 0) U.log_scroll = 0;
        if (b & BTN_Y) load_log();
        return true;
    }
    int count = U.tab == TAB_LIBRARY ? U.lib.count : U.tab == TAB_CONVERT ? U.nsp_count
              : U.tab == TAB_HOME ? U.home_count + 1
              : U.tab == TAB_MODS ? U.mod_row_count : U.lib.backup_count;
    if (dy && count) U.sel[U.tab] = (U.sel[U.tab] + dy + count) % count;
    if ((b & BTN_Y) && U.tab == TAB_SAVES) {
        reload();
        open_users();
        return true;
    }
    if ((b & BTN_Y) && U.tab == TAB_LIBRARY) {
        library_delete();
        return true;
    }
    if (b & BTN_Y) reload();
    if (U.tab == TAB_LIBRARY && (b & BTN_A)) library_activate();
    else if (U.tab == TAB_LIBRARY && (b & BTN_X)) library_compat();
    else if (U.tab == TAB_LIBRARY && (b & BTN_MINUS)) open_hosts();
    if (U.tab == TAB_CONVERT && (b & BTN_A) && U.nsp_count) convert_activate();
    if (U.tab == TAB_HOME && (b & BTN_A)) home_choose();
    if (U.tab == TAB_HOME && (b & BTN_Y) && U.vl_hidden) {
        U.dlg = DLG_CONFIRM;
        U.act = ACT_HOME_RESTORE_LIST;
        U.dlg_color = C_WARN;
        snprintf(U.dlg_title, sizeof(U.dlg_title), "Show update notices again?");
        snprintf(U.dlg_body, sizeof(U.dlg_body), "HOME offers updates again for the games SeedSwap hid them for.");
        return true;
    }
    if (U.tab == TAB_MODS && (b & BTN_A)) mods_toggle();
    else if (U.tab == TAB_MODS && (b & BTN_X)) mods_confirm();
    if (U.tab == TAB_SAVES) {
        if ((b & BTN_X) && U.lib.play_user_has_save) {
            U.act = ACT_BACKUP;
            run_action();
        } else if ((b & BTN_X) && !U.lib.play_user_set) {
            message(C_WARN, "No play user", "Press Y to choose who plays first.");
        } else if ((b & BTN_X)) {
            message(C_WARN, "Nothing to back up", "%s has no %s save yet.", U.lib.play_user_name, lib_host(&U.lib)->name);
        } else if ((b & BTN_A) && U.lib.backup_count && !U.lib.play_user_set) {
            message(C_WARN, "No play user", "Press Y to choose who plays first.");
        } else if ((b & BTN_A) && U.lib.backup_count) {
            const Backup *bk = &U.lib.backups[U.sel[TAB_SAVES]];
            U.dlg = DLG_CONFIRM;
            U.act = ACT_RESTORE;
            U.act_arg = U.sel[TAB_SAVES];
            U.dlg_color = C_WARN;
            snprintf(U.dlg_title, sizeof(U.dlg_title), "Restore the backup from %s?", bk->when);
            snprintf(U.dlg_body, sizeof(U.dlg_body), "This replaces the current save with the backup (%d file%s). The "
                     "current save is backed up first.\n\nOnly restore a backup of the game that's active now.",
                     bk->st.files, bk->st.files == 1 ? "" : "s");
        }
    }
    return true;
}
