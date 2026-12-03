// SPDX-License-Identifier: GPL-2.0-only
// A game dump installed as a real console title, with its own HOME menu icon. The dump's NCAs go to
// the SD card through ncm as they are, except the header of an NCA that has a title key (moved into
// its key area, as a standard-crypto NCA) or the cartridge mark, and control data given another icon (made
// again in clear); content lists go to ncm's database and the record to ns. FS's header signature check has
// to be off: kaiHEN's signature patches (klfs.h, level 3), which SeedSwap turns on when it installs a game.
// Loader gets the original header's signature from code_verification.bin in the game's kaiHEN folder.
// SeedSwap never installs over a title it did not install; its own installs are listed in
// SD:/seedswap/home/<app>.ini, which is what home_remove undoes.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "util.h"

// HOME_DIR (util.h): SS_ROOT/home
#define HOME_OLD_CODEINFO_DIR "/ns2jb-modloader/codeinfo"   // where SeedSwap's old loader read them
#define HOME_MAX_INSTALLS 64
#define HOME_ICON_MAX 0x20000   // the icon space of a Switch 1 game's control data

typedef struct {
    uint64_t app_id;
    uint32_t version;          // the newest installed (the update's when there is one)
    char name[128];
    char display_version[32];   // the game's own version text ("1.4.1"); may be empty
    int contents;              // NCAs installed
    int64_t bytes;
    int converted;             // NCAs whose title key was put into the key area
    int code_infos;            // Program NCAs Loader needs the original signature for
    bool complete;             // false: an install that stopped part way (remove it)
    char signer[64];           // a Switch 2 game dumped in clear: the Switch 2 host whose signature it starts with
    int icon;                  // home_install's icon: 1 put in, -1 the dump's kept (it couldn't be), 0 none given
} HomeInstall;

// What installing would take, without writing anything. False with a sentence in err when it cannot be done.
bool home_check(const char *base_path, const char *update_path, const char *keys_path, HomeInstall *out, char *err,
                size_t errn);
// Installs a base game dump (and its update, may be NULL or "") as a console title. Stops when cb returns
// false; everything written so far is then removed again. icon (a JPEG, at most HOME_ICON_MAX bytes; NULL: the
// dump's) replaces every icon in its control data; the dump's stays where it can't (out->icon says).
bool home_install(const char *base_path, const char *update_path, const char *keys_path, const uint8_t *icon,
                  size_t icon_n, ProgressFn cb, HomeInstall *out, char *err, size_t errn);
// SeedSwap's own installs (from SD:/seedswap/home), at most max.
int home_list(HomeInstall *out, int max);
// Once a run, under a kaiHEN with signature patches: the games an older SeedSwap put on HOME for its loader
// get their code_verification.bin, and the patches are turned on when SeedSwap has games on HOME.
void home_adopt(void);
// Whether SD:/ns2jb-modloader/codeinfo may still be needed: until home_adopt has run (kaiHEN level 3) and made
// every old HOME entry's code_verification.bin.
bool home_old_codeinfo_needed(void);
bool home_is_ours(uint64_t app);
// Removes one of SeedSwap's installs: record, content lists, NCAs, code verification files.
bool home_remove(uint64_t app, char *err, size_t errn);
// The console's version list says `version` is the newest for app, so HOME offers no update. The list is backed
// up (SS_CONFIG/version-list/) and what changed is kept, so home_show_updates can undo it.
bool home_hide_update(uint64_t app, uint32_t version, char *err, size_t errn);
// Undoes SeedSwap's changes to the list (entries changed since stay): how many, -1 with err on failure.
int home_show_updates(char *err, size_t errn);
bool home_updates_hidden(void);
