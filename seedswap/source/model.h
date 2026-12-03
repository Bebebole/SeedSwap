// SPDX-License-Identifier: GPL-2.0-only
// SeedSwap library: games on the SD card, the hosts' folders (hosts.h), per-game saves.
// The library is shown for one host at a time (L->host, state.ini host=): "active" is the game in
// that host's folder, the save is that host's, and the host itself is the built-in entry.
#pragma once
#include "compat_game.h"
#include "dlc_game.h"
#include "gfx.h"
#include "hosts.h"
#include "mods.h"
#include "util.h"

#define MAX_GAMES 48
#define MAX_BACKUPS 40
#define SEEDSOW_ID "seedsow"
#define HOST_ID_PREFIX "host-"   // the built-in entry of another host: "host-<program id>"

typedef struct {
    char id[24], name[128], publisher[96], version[32], status[24], notes[320], source[200], added[32];
    char prev_version[32];  // the version an update replaced ("" = never updated)
    int64_t version_code;   // the package's version number (0 = base game, 65536 per update); -1 unknown
    uint64_t title_id;      // 0 when game.ini has none
    int64_t romfs_size, exefs_size;
    bool active, parked, builtin, unknown;
    int host;               // the host whose folder holds its files (-1: none); built-in: the host it is
    Image icon_small, icon_big;
    bool slot;              // a per-game save slot exists for the play user
    TreeStats slot_stats;
    CompatInfo compat;      // Nintendo's compatibility patches for this game (compat_game.h)
    char dlc[DLC_IDS_TEXT], dlc_names[DLC_NAMES_TEXT];  // add-on content built in: IDs and names (game.ini dlc, dlc_names)
    uint64_t compat_words[4];  // Nintendo's settings put in (game.ini compat_words: graphics, movie, audio, misc)
    bool has_compat_words;
    bool dlc_removable;     // the image without it is kept (exefs-nodlc.nsp)
    // the account save the game may grow to, data and journal in bytes (game.ini save_size, save_journal;
    // 0 = not recorded): the play user's save is made at least this big before the game is switched in
    int64_t save_need, journal_need;
} Game;

typedef struct { char dir[128], when[32], game[24]; TreeStats st; } Backup;

typedef struct {
    Game games[MAX_GAMES];
    int count;
    Backup backups[MAX_BACKUPS];
    int backup_count;
    HostSet hs;             // the hosts and their folders (hosts.h)
    int host;               // the host shown (index into hs.list)
    bool host_chosen;       // a host was picked (state.ini host=, or one holds a game); else SeedSwap asks
    char active_id[24];     // the shown host's game (state.ini)
    bool overlay_present;   // the shown host's folder holds a game
    int64_t overlay_romfs, overlay_exefs;
    bool old_loader;        // SeedSwap's old loader was on the card at start (OLD_LOADER): it keeps LayeredFS off
    bool old_loader_gone;   // and SeedSwap deleted it: LayeredFS comes on after a restart
    bool journal_pending;
    int64_t sd_free;
    Uid play_user;          // valid when play_user_set (users.h)
    char play_user_hex[33], play_user_name[64];
    bool play_user_set;
    bool play_user_has_save, current_save_ok;
    TreeStats current_save;
    bool patcher_present;   // the console's patcher file is on the SD card
    char switch_note[240];  // what the last switch did about Nintendo's patches ("" = nothing to say)
    bool switch_backed_up;  // the last switch got as far as backing up the save
} Library;

// Updates (DESIGN.md "Updates"): one library entry per game; an update replaces its files in place.
// How a candidate version number relates to the one the library holds.
typedef enum {
    VER_UNKNOWN,  // one of the two has no version number: nothing can be said
    VER_NEWER,    // an update: allowed
    VER_SAME,     // the same version again (e.g. new fixes): allowed
    VER_OLDER,    // a downgrade: refused unless the user insists, because saves may not load
} VersionRelation;
// "v1507328", "1507328", "update v1507328" -> 1507328; a display version ("v1.0.0") or "" -> -1
int64_t version_code_from_text(const char *text);
VersionRelation lib_version_relation(const Game *g, int64_t candidate);

void lib_load(Library *L);
// Why kaiHEN's LayeredFS serves no game now, and what to do about it.
const char *lib_klfs_off(const Library *L);
// What the old loader's cleanup deleted and kept this start ("" when it deleted nothing); cleared once shown.
const char *lib_cleanup_note(void);
void lib_cleanup_note_clear(void);
// The kaiHEN this boot runs, in a few words ("kaiHEN 20261201, signature patches on").
const char *lib_kaihen_text(void);
// The host shown and its name.
const Host *lib_host(const Library *L);
// Shows another host (kept in state.ini) and loads the library again.
void lib_set_host(Library *L, int host);
// kaiHEN's LayeredFS serves h this boot.
bool lib_host_served(const Library *L, const Host *h);
// The host whose folder holds game g (NULL: none).
const Host *lib_game_host(const Library *L, const Game *g);
// Installed games that could become a host (apps_list minus the hosts). -1: the console can't tell.
int lib_host_candidates(const Library *L, AppEntry *out, int max);
// Makes the installed game `id` a host (klfs.h klfs_hosts_add) and shows it.
bool lib_host_add(Library *L, uint64_t id, const char *name, char *err, size_t errn);
// Takes a host that holds no game off the list (klfs_hosts_remove) and loads the library again. True also when
// it wasn't a host.
bool lib_host_remove(Library *L, uint64_t id, char *err, size_t errn);
// Moving game idx, which is in another host, into the host shown, with its save: NULL when possible.
const char *lib_move_blocker(const Library *L, int idx);
// Nintendo's settings record of the host (filed under its ID) applies to every game it runs. True when
// it has words the game's own settings lack; desc: those words ("misc 0x20"). False when it adds none
// or the console's list can't be read (the PC preview without SEEDSWAP_COMPAT_INFO).
bool lib_host_adds_settings(const Game *g, const Host *H, char *desc, size_t n);
// Switches its host back to itself, then the host shown to the game. On failure the game may be out
// of both (its files in SeedSwap's folder, its save in its slot); err says so.
bool lib_move(Library *L, int idx, ProgressFn cb, char *err, size_t errn);
void lib_free(Library *L);
int lib_active(const Library *L);
const char *lib_switch_blocker(const Library *L, int idx);  // NULL when switching is possible
// The shown host's save can hold the launcher: nothing keeps a game in it away from that save, so the game
// must only be started on the play user.
bool lib_host_unguarded(const Library *L);
bool lib_switch(Library *L, int idx, ProgressFn cb, char *err, size_t errn);
// An "Unrecognised game" (a host's folder holds files SeedSwap doesn't know) added to the library as it is, as the
// host's active game.
bool lib_adopt_unknown(Library *L, int idx, char *err, size_t errn);
bool saves_backup_now(Library *L, const char *why, ProgressFn cb, char *err, size_t errn);
bool saves_restore(Library *L, int backup, ProgressFn cb, char *err, size_t errn);
bool uid_protected(const Uid *u);   // a user that can never be the play user (users.h)
// Nintendo's compatibility patches. lib_compat_wanted: the game has files, the patcher is there, and
// the game has not been looked at or still needs its patches. lib_compat inspects the game and, with
// apply, patches it; lib_compat_revert puts the image from before back.
bool lib_compat_wanted(const Library *L, int idx);
bool lib_compat(Library *L, int idx, bool apply, ProgressFn cb, char *err, size_t errn);
bool lib_compat_revert(Library *L, int idx, char *err, size_t errn);
// Add-on content (dlc_game.h). lib_dlc_blocker: NULL when the game's files may change now.
const char *lib_dlc_blocker(const Library *L, int idx);
bool lib_dlc_built_in(const Game *g, uint64_t dlc_title_id);
// siblings: the game's other DLC dumps on the card (dlc_game.h)
bool lib_dlc_add(Library *L, int idx, const char *nsp_path, const char *keys_path, const char *const *siblings,
                 int nsiblings, ProgressFn cb, DlcResult *res, char *err, size_t errn);
// all of a game's DLC dumps given at once (dlc_add_many)
bool lib_dlc_add_many(Library *L, int idx, const char *const *nsp_paths, int npaths, const char *keys_path,
                      const char *const *siblings, int nsiblings, ProgressFn cb, DlcResult *res, char *err, size_t errn);
bool lib_dlc_remove(Library *L, int idx, char *err, size_t errn);
// Deleting game idx from the library. lib_delete_blocker: NULL when it can be deleted now (not a host itself or
// an unknown game, not in a host's folder, no switch left unfinished). lib_delete_sizes: the bytes its folder
// SD:/seedswap/games/<id>/ takes, and its saves' in SD:/seedswap/saves/<id>/ (every play user's; -1: none).
// lib_delete deletes the folder, and with saves the saves too; backups and the user's mods stay. False when the
// game is still there; true with a sentence in err when only its saves couldn't be deleted.
const char *lib_delete_blocker(const Library *L, int idx);
void lib_delete_sizes(const Library *L, int idx, int64_t *game_bytes, int64_t *save_bytes);
bool lib_delete(Library *L, int idx, bool saves, char *err, size_t errn);
// Mods (mods.h), built into game idx's files wherever they are. lib_mods_scan: -1 when the entry has no
// files of its own. lib_mods_blocker: as lib_dlc_blocker (romfs.bin grows).
int lib_mods_scan(const Library *L, int idx, ModSet *out);
const char *lib_mods_blocker(const Library *L, int idx);
bool lib_mods_set_on(Library *L, int idx, const char *name, bool on);
bool lib_mods_apply(Library *L, int idx, const ModSet *set, ProgressFn cb, ModResult *res, char *err, size_t errn);
// Games that run as themselves with kaiHEN's LayeredFS (an installed game with a 04 ID): the title folders
// in SD:/seedswap/mods that aren't a library game's. Their mods are copied into kaiHEN's folder (dir) by
// mods_kaihen_apply; rec holds SeedSwap's records for them. lib_kaihen_blocker: NULL when that can be done.
#define KAIHEN_TITLES_MAX 8
typedef struct {
    uint64_t id;
    char name[64], dir[64], rec[64];
} KaihenTitle;
int lib_kaihen_titles(const Library *L, KaihenTitle *out, int max);
// The console's own name for a game, an update or one of its programs (from the game's record), "" when it has
// none. The console's list is read once a run.
const char *lib_console_name(uint64_t id);
// A name to show: valid UTF-8 text, not only a title ID.
bool lib_name_ok(const char *name);
const char *lib_kaihen_blocker(const Library *L, const KaihenTitle *t);
// A game in its own host (the host is the game itself, e.g. one added to HOME): its save stays where it is,
// and Nintendo's patches come from the console at launch, not from SeedSwap.
bool lib_self_hosted(const Library *L, const Game *g);
