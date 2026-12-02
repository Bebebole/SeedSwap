// SPDX-License-Identifier: GPL-2.0-only
// Mods: game files and code patches the user puts in SD:/seedswap/mods/<title id>/<mod>/, laid out as for
// Atmosphere's LayeredFS (romfs/, exefs/, exefs_patches/; also inside atmosphere/contents/<title id>/ or
// contents/<title id>/, as mods are often zipped). SeedSwap builds them into the game's own romfs.bin and
// exefs.nsp, which kaiHEN serves whole, so they work for Switch 1 and Switch 2 games in any host:
// - romfs/: each file replaces the game's file of that path, or is added (with any new folders). The data
//   and new copies of the RomFS tables are appended to romfs.bin and its header points at them, as for
//   built-in DLC; the old header is kept in mods.ini, so taking the mods off is writing it back.
// - exefs/: whole modules (main, rtld, sdk, subsdk0-9) replace the game's; <name>.stub takes one out.
// - IPS, IPS32 and IPSwitch .pchtxt patches, named for (or naming, @nsobid) a module's build ID, in exefs/ or
//   exefs_patches/ (any depth): offsets count the 0x100-byte NSO header, as Atmosphere's do.
// Mods apply in folder-name order; a later mod wins a file both change. Changed modules' originals are kept
// in the game's folder (mods-code/), so the code goes back module by module and a host's NPDM stays.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util.h"

// MODS_DIR (util.h): SS_ROOT/mods
#define MODS_MAX 32

typedef struct {
    char name[64];          // the folder's name
    char root[256];         // the folder holding romfs/, exefs/ and exefs_patches/
    int romfs_files;
    int64_t romfs_bytes;
    int modules;            // whole modules and stubs in exefs/
    int patches;            // IPS, IPS32 and pchtxt files
    uint32_t fingerprint;   // of every file's path and size: an applied mod that changed since is redone
    bool on;                // not listed off in mods.ini
    bool applied;           // in mods.ini's applied list, unchanged since
    char problem[160];      // why it can't be used; empty when it can
} ModInfo;

typedef struct {
    ModInfo mods[MODS_MAX];
    int count;
    int applied;            // the number of mods mods.ini says are built in
    bool pending;           // the mods that are on differ from those built in
    bool partial;           // a previous apply stopped half way (mods.ini says so)
} ModSet;

typedef struct {
    int replaced, added;    // RomFS files
    int64_t bytes;          // RomFS data appended
    int modules;            // modules replaced, added, taken out or patched
    int patches, unmatched; // patch files applied; patch files for none of the game's modules
    char note[300];         // what was left out, for the result dialog
} ModResult;

// The mods for a title, with their state for the game whose records are in game_dir. Returns the count.
int mods_scan(uint64_t title_id, const char *game_dir, ModSet *out);
// Turns a mod on or off for the next apply (mods.ini off=); nothing in the game changes.
bool mods_set_on(const char *game_dir, const char *name, bool on);
// ModSet.pending again, after a mod's `on` changed in memory.
void mods_update_pending(ModSet *set);
// Builds the mods that are on into the game in folder (its own or its host's): takes the ones built in off
// first, then builds the set again from the game as it was without mods. With none on, only takes them off.
bool mods_apply(const char *folder, const char *game_dir, uint64_t title_id, const ModSet *set, ProgressFn cb,
                ModResult *res, char *err, size_t errn);
// Takes every mod off again: romfs.bin's header and the changed modules back.
bool mods_remove(const char *folder, const char *game_dir, char *err, size_t errn);
// Whether mods are built in (or half built in) now.
bool mods_built_in(const char *game_dir);
// Only the code part, for work that changes the game's code (Nintendo's patches): off, then back on with the
// same mods. code_on is a no-op when code_off took nothing off.
bool mods_code_off(const char *folder, const char *game_dir, bool *was_on, char *err, size_t errn);
bool mods_code_on(const char *folder, const char *game_dir, uint64_t title_id, char *err, size_t errn);
// Around other work on the game's whole files (add-on content): every mod off, then the same mods back on.
// names gets the mods that were built in ("" when none); resume with "" does nothing.
bool mods_suspend(const char *folder, const char *game_dir, char *names, size_t n, char *err, size_t errn);
bool mods_resume(const char *folder, const char *game_dir, uint64_t title_id, const char *names, ProgressFn cb,
                 char *err, size_t errn);
// After the game's files were made anew (converted again): the records no longer apply.
void mods_forget(const char *game_dir);

// ---- a game that runs as itself with kaiHEN's LayeredFS (klfs.h): an installed game with a 04 ID
// Nothing is built into game files here: the mods that are on are copied into the game's kaiHEN folder
// (dir: romfs/ and exefs/ there) and their patches into SD:/kaihen/exefs_patches/seedswap-<id>-NN/ (.ips and
// .ips32 by build ID as they are, a .pchtxt written out as .ips32). kaiHEN reads them at the game's next
// launch. rec_dir keeps mods.ini (off=, applied=) and the list of files SeedSwap put there, so only those are
// removed again; a file already in the folder under the same name is the user's and stays (res->note says).
// kaiHEN does not patch code stored with ZBIC, which most Switch 2 games use: such patches go in unused.
bool mods_kaihen_apply(const char *dir, const char *rec_dir, uint64_t title_id, const ModSet *set, ProgressFn cb,
                       ModResult *res, char *err, size_t errn);
bool mods_kaihen_remove(const char *rec_dir, uint64_t title_id, char *err, size_t errn);

// ---- parts, for the tests
typedef struct {
    uint32_t offset;        // as in the patch file: from the start of the NSO header
    uint32_t size;
    const uint8_t *data;    // NULL for a run of `fill`
    uint8_t fill;
} IpsRecord;

typedef struct {
    IpsRecord *rec;
    int count, cap;
    uint8_t *store;         // the bytes the records point into
    uint8_t build_id[32];   // pchtxt only (@nsobid)
    bool have_id;
} IpsPatch;

// IPS ("PATCH"…"EOF") or IPS32 ("IPS32"…"EEOF").
bool ips_parse(const uint8_t *d, size_t n, IpsPatch *out, char *err, size_t errn);
// IPSwitch text, as the ns2jb-modloader compiles it: @nsobid-, @enabled/@disabled, @flag offset_shift, @stop.
bool pchtxt_parse(const char *text, size_t n, IpsPatch *out, char *err, size_t errn);
void ips_free(IpsPatch *p);
