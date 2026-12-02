// SPDX-License-Identifier: GPL-2.0-only
// The commands of SeedSwap's signature patch plugin (plugin/, seedswap-sig.nso in SD:/kaihen/plugins), which HEN
// lists as "seedswap-sig": henOpenPlugin, then these on the session. Shared by the plugin (plugin/build.sh copies
// it) and SeedSwap.
#pragma once
#include <stdint.h>

#define SIGCMD_PLUGIN_NAME "seedswap-sig"
#define SIGCMD_PLUGIN_FILE "/kaihen/plugins/seedswap-sig.nso"
#define SIGCMD_VERSION 3   // 2: the plugin asks HEN for FS's process (kaiHEN 20261201.1), SIGCMD_OLD_HEN;
                           // 3: SIGCMD_CODEINFO (2's bit 3 only cleared the code verification flag, which
                           // retail Loader doesn't accept)
// "on" or "off": what the plugin applies once it has FS's process. SeedSwap's choice, kept across restarts.
#define SIGCMD_SETTING "/kaihen/config/seedswap-sig.txt"
// What the plugin last did, for people: one line per field.
#define SIGCMD_STATUS_FILE "/kaihen/seedswap-sig-status.txt"

enum {
    SIGCMD_GET_STATUS = 0,        // out SigCmdStatus
    SIGCMD_SET = 1,               // in u32 on (0 or 1): keeps the choice, applies it when FS's process is there
    SIGCMD_GIVE_FS_PROCESS = 2,   // a copy of FS's process handle: the Seedsow launcher sends it after kaiHEN starts,
                                  // for kaiHEN 20261201, whose HEN doesn't give it (20261201.1 and newer do)
};

// The plugin's features (its sig.h SIG_*), in SigCmdStatus found and on.
enum {
    SIGCMD_HDR1 = 1 << 0,     // FS opens an NCA whose header fails its fixed-key signature (two checks)
    SIGCMD_HDR2 = 1 << 1,
    SIGCMD_SAVE = 1 << 2,     // a Switch 2 program's save without a signed block mounts
    SIGCMD_CODEINFO = 1 << 3, // FS gives Loader the signature and hash a marked header carries (SIGCMD_CV_*)
    SIGCMD_READER = 1 << 4,   // a Switch 2 game dumped in the Switch 1 format opens as Switch 2 content
    // what games on HOME can't do without
    SIGCMD_NEEDED = SIGCMD_HDR1 | SIGCMD_HDR2 | SIGCMD_CODEINFO,
};

enum {
    SIGCMD_HAS_FS = 1 << 0,       // the plugin has FS's process (from HEN, or the launcher gave it)
    SIGCMD_WANTED = 1 << 1,       // the kept choice is on
    SIGCMD_OLD_HEN = 1 << 2,      // no FS process: this kaiHEN is older than 20261201.1 and no launcher gave it
};

typedef struct {
    uint32_t version;   // SIGCMD_VERSION
    uint32_t flags;     // SIGCMD_*
    uint32_t found;     // features found in FS (sig.h SIG_*)
    uint32_t on;        // features installed now
    uint32_t result;    // the last failure, 0 if none
    uint32_t reserved;
} SigCmdStatus;

// The mark SeedSwap writes into the first bytes of a program NCA's header before it installs it (the header's
// fixed-key signature, which no longer holds anyway), for SIGCMD_CODEINFO: Loader checks a program's header
// signature with the key in main.npdm, and FS hands it the header's own. With the mark, FS hands it the
// signature at SIGCMD_CV_PLACE in this header and the hash at SIGCMD_CV_HASH instead (a host game's, or the
// dump's original header's). FS only does so for the header the mark was written for: SIGCMD_CV_BOUND holds
// SHA-256 of this header's 0x200..0x3ff, and the signature must be at most 0x180 bytes inside the first 0xc00.
#define SIGCMD_CV_MAGIC "SeedSwCV"   // 8 bytes, no NUL
enum {
    SIGCMD_CV_PLACE = 0x08,   // u32 offset, u32 size of the signature in the header
    SIGCMD_CV_BOUND = 0x10,   // 32 bytes
    SIGCMD_CV_HASH = 0x30,    // 32 bytes: the header hash Loader gets
    SIGCMD_CV_END = 0x50,
};
