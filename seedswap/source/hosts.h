// SPDX-License-Identifier: GPL-2.0-only
// Host titles (DESIGN.md "Hosts"): the installed games whose identity SeedSwap's games run under. kaiHEN's
// LayeredFS (klfs.h) serves each host's folder, SD:/kaihen/contents/<id>/{exefs.nsp,romfs.bin}; a host with
// an empty folder runs as itself. SeedSwap's own loader, its install image and its save guard are gone.
//
//  * Which titles are hosts: SD:/seedswap/kaihen-hosts.ini, and the hosts an older SeedSwap listed in its
//    loader's install image. With neither, Seedsow Lullaby is the only host.
//  * Loader checks the code against the host's signed main.npdm, so the host's own is the one in force.
//    Under a kaiHEN of level 3 SeedSwap puts the host's NPDM with the game's process fields in
//    exefs/main.npdm (same ACID and ACI0, so kaiHEN uses it). For that, and to sign Switch 2 dumps for HOME,
//    it keeps each host's NPDM and code verification data in SD:/seedswap/hosts/<id>/ once they check out
//    (ACID signature, program ID, the code data verifies under the NPDM's own key). They come from the
//    console itself, or from kaiHEN's signature data file once the host has started with signature patches on.
//  * The system patches a Switch 1 program by the ID it runs as (cmptldr), so a host that has
//    patches of its own would have them put into the hosted game; hosts_patch_check runs the patcher
//    with the host's ID on the game's code and refuses the pair when it would change anything.
// Plain C over the platform's file calls, so the PC tests run the same code.
#pragma once
#include "klfs.h"
#include "util.h"

#define HOSTS_MAX 16
#define LEGACY_HOSTS_INI "/kaihen/ml/install/hosts.ini"
#define LEGACY_HOST_DIRS "/ns2jb-modloader/contents"   // where the old loader's hosts kept their game
#define OLD_LOADER "/kaihen/s2_ml.lua"                 // the launcher starts the old loader while this is there
// HOSTS_DIR, LEGACY_HOST_NPDM (util.h): SS_ROOT/hosts, SS_ROOT/system/seedsow-main.npdm

typedef struct {
    uint64_t id;
    char hex[17];
    char name[64];
    char dir[64];          // its folder (klfs_dir)
    bool npdm;             // its main.npdm (and code data) is on the SD card (hosts_npdm checks them when read)
    // filled by lib_load (model.c)
    char active_id[24];    // state.ini: the game in its folder
    bool overlay_present;
    int64_t overlay_romfs, overlay_exefs;
    bool user_save;        // the play user has an account save for it
    bool klfs;             // kaiHEN's LayeredFS serves it this boot
} Host;

typedef struct {
    Host list[HOSTS_MAX];
    int count;
    bool ini;              // a list of hosts was found (else Seedsow alone)
    bool klfs_on;          // kaiHEN's LayeredFS is on this boot (plat_layeredfs)
    bool klfs_s1;          // and it serves Switch 1 games too (kaiHEN 20261128.1 and newer)
    char note[160];        // what hosts_load or hosts_import had to say ("" = nothing)
} HostSet;

// Reads the host lists (else Seedsow alone), the hosts' names (SD:/seedswap/hosts/<id>/host.ini, else
// the console's list of installed games) and whether their NPDM is known.
void hosts_load(HostSet *s);
int hosts_find(const HostSet *s, uint64_t id);
// Display name for a program ID: a host's name, else "0100…" in hex.
void hosts_hex(uint64_t id, char out[17]);

// ---- NPDM
// Both shapes are read: a Switch 1 (0x01) NPDM, whose ACID header is at acid+0x200 with a 256-byte
// RSA-2048 key, and a Switch 2 (0x04) one, at acid+0x300 with a 384-byte RSA-3072 key.
uint64_t npdm_program(const uint8_t *npdm, size_t n);            // ACI0 program ID, 0 when not an NPDM
unsigned npdm_acid_key_bits(const uint8_t *npdm, size_t n);      // 2048, 3072, or 0 when not an NPDM
// Nintendo's ACID signature checks out. Only the retail RSA-2048 keys are known here, so this is
// always false for a Switch 2 NPDM -- not a verdict on it, just that it cannot be checked.
bool npdm_acid_signed(const uint8_t *npdm, size_t n);
// The code verification data (0x1a4 bytes: PSS signature from 0, SHA-256 at 0x180, flag at 0x1a0)
// verifies under the key the NPDM's own ACID carries.
bool npdm_code_info_ok(const uint8_t *npdm, size_t n, const uint8_t *info, size_t in);
// A host's own NPDM: names `id`, its ACID allows `id`, and (info != NULL) its code data verifies.
// A Switch 1 host's ACID signature must check out; a Switch 2 host's cannot be checked here, so its
// code data is required instead and has to verify under the key its ACID carries. The console's
// Loader checks the ACID itself when the game starts either way.
bool npdm_host_ok(const uint8_t *npdm, size_t n, uint64_t id, const uint8_t *info, size_t in, char *why, size_t whyn);
// The host's NPDM with the game's process fields (META 0x0C-0x20) from `game`. *out: malloc'd, hn bytes.
bool npdm_for_game(const uint8_t *host, size_t hn, const uint8_t *game, size_t gn, uint8_t **out);

// The host's signed main.npdm (malloc'd). Seedsow: also the file older SeedSwap versions kept
// (LEGACY_HOST_NPDM) or one found in a game image built for it (hosts_load counts those as known).
bool hosts_npdm(const Host *h, uint8_t **out, size_t *n, char *err, size_t errn);
// Stores what the console and kaiHEN's signature data files give for the hosts (see above). Returns how
// many hosts were stored.
int hosts_import(HostSet *s);
// Leaves a zero-filled signature data file for a host whose NPDM isn't known, while signature patches are on
// and kaiHEN serves the host: kaiHEN fills it the next time the host starts.
bool hosts_request(const Host *h);

// ---- ExeFS images
// main.npdm of an exefs.nsp on the SD card (malloc'd).
bool exefs_read_npdm(const char *path, uint8_t **npdm, size_t *n);

// ---- Nintendo's patches under the host's ID
// Would the console's patcher change the game's code when it runs as `host`? *changes: instructions
// (0 = safe). Remembered per game and host in game_dir/hostcheck.ini (keyed by main's hash). False
// when it can't tell (no patcher on the SD card, unreadable image); err says why.
bool hosts_patch_check(const char *exefs_path, const char *game_dir, uint64_t host, int *changes, ProgressFn cb,
                       char *err, size_t errn);
