// SPDX-License-Identifier: GPL-2.0-only
// The play user (DESIGN.md "Users"): the one console user whose host save SeedSwap swaps game saves in and
// out of. Chosen on the console (Saves tab, Y) and kept in SD:/seedswap/config.ini as play_user=<uid>. Users
// that can never be the play user, and whose saves are never opened:
//  * config.ini exploit_user=<uid>[,<uid>], the users whose save has the exploit; while it names none,
//    SeedSwap looks for the kaiHEN chain's files in each user's Seedsow save (read-only), and every run
//    for ns2jb's bootstrap in each user's SmileBASIC 4 save (hosting swaps saves into a host's slot on the
//    play user, which would replace the bootstrap), and adds the users found there;
//  * users kept out by hand (Y in the list; config.ini protected_users=<uid>,<uid>).
// Nothing but this keeps a hosted game away from the exploit save: there is no save guard, so a game in
// Seedsow must only be started on the play user.
// The system is not asked which user runs the exploit: under kaiHEN the account service reports whoever
// last started a game, which is usually the play user. No save but the play user's is ever opened (the
// platform layer refuses the others too).
#pragma once
#include "model.h"

#define USERS_MAX 12

typedef struct {
    Uid uid;
    char hex[33], name[64];
    bool exploit;    // config.ini exploit_user: its Seedsow save has the exploit
    bool kept_out;   // kept out by hand (config.ini protected_users)
    bool play;       // the play user now
    bool no_save;
} UserRow;

// Works out the play user (L->play_user, play_user_set, names) from config.ini and tells the platform
// layer which save may be opened. lib_load calls it before anything opens a save.
void users_load(Library *L);
// A user that can never be the play user (see above).
bool users_protected(const Uid *u);
// Nothing tells SeedSwap which user has the exploit save (no exploit_user).
bool users_exploit_unknown(void);
// Every exploit user found is ns2jb's (SmileBASIC 4 bootstrap), none Seedsow's.
bool users_ns2jb_route(void);
// A file from a SmileBASIC 4 save is ns2jb's bootstrap (a platform.h SaveFileCheck).
bool users_is_ns2jb_bootstrap(const char *path, const uint8_t *data, size_t n, void *ctx);
// The users that have a Seedsow save, for the list.
int users_rows(const Library *L, UserRow *out, int max);
// NULL when row may become the play user now; otherwise why not, as a sentence.
const char *users_change_blocker(const Library *L, const UserRow *row);
bool users_set_play(Library *L, const UserRow *row, char *err, size_t errn);
// Keeps a user out (or lets it in again). The play user and the always-protected users cannot change.
bool users_toggle_kept_out(Library *L, const UserRow *row, char *err, size_t errn);
