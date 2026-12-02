// SPDX-License-Identifier: GPL-2.0-only
// Per-game fixes a hosted game needs to run as Seedsow on Switch 2: the C port of the PC's
// pc/fixes/ (mk8_devicesave.py, smo_pretouch.py). A fix finds its sites by the shape of the code, so a
// build it has not seen is still patched when the same code is there, and reports when it is not.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compat/nsofile.h"

#define FIX_MAX_CHANGES 16

typedef struct {
    char module[16];
    uint32_t addr, old_word, new_word;
    char what[120];
} FixChange;

enum { FIX_APPLIED, FIX_NOT_PLACED };

typedef struct {
    char id[32], title[120];
    int status;
    char reason[220];            // why it was not placed
    FixChange changes[FIX_MAX_CHANGES];
    int count;
    uint32_t cave_start, cave_size;   // code added after main's text (0 = none)
    char build[33];              // main's build ID (first 16 bytes, hex)
    char build_note[160];        // what is known about this build ("" = not seen before)
    char note[200];
    bool any_game;               // a fix for every game that has the code it looks for, not for one title
} FixRecord;

typedef struct {
    char name[32];
    NsoImage *nso;               // loaded; a fix changes nso->image (and main's text size) in place
} FixModule;

// Applies every fix for the program to the modules (main, sdk, and the others for symbol lookups).
// other_saves: the owners of other games' saves the game's own NPDM lets it open (a demo's), which a host's
// permissions don't (convert.c reads them with npdm_save_owners); with any, the fix for checks of such saves is
// tried too. Returns the number of records written to out (fixes known for the program, applied or not; a fix
// for every game only when it found its code). A module a fix changed is marked in *changed (bit i = modules[i]).
int fixes_apply(uint64_t program_id, const uint64_t *other_saves, int nother, FixModule *modules, int count,
                FixRecord *out, int max, unsigned *changed);
// nn::fs::IsSaveDataExisting for another game's save (the overloads that take an ApplicationId)
#define FIX_SAVE_EXISTING "_ZN2nn2fs18IsSaveDataExistingE"
// Whether main calls one of them (for the warning when the fix can't be placed).
bool fixes_checks_other_saves(const NsoImage *main);
// Where a module defines a symbol (its offset), -1 when it does not (compat_words.c).
long long fixes_defined(const NsoImage *nso, const char *name);
// Whether main imports a symbol (for the permission sentences).
bool fixes_imports(const NsoImage *nso, const char *name);
