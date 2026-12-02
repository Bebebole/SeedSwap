// SPDX-License-Identifier: GPL-2.0-only
// kaiHEN's own LayeredFS (kaiHEN 20261128 and newer) serves every host's folder. HEN puts it into FS when it
// starts; a title's files come from SD:/kaihen/contents/<folder>/ (romfs.bin, exefs.nsp, romfs/, exefs/), read
// at every launch. What SeedSwap has to know about it (kaiHEN's layeredfs/README.md):
//  * 20261128 serves only programs whose ID starts with 04: Switch 2 games and Switch 1 games with a Switch 2
//    Edition. From 20261128.1 Switch 1 games (01 IDs) are served too, from the folder Atmosphere would use.
//  * SeedSwap's old loader patched the same FS code, so a boot with it has no LayeredFS. plat_layeredfs asks HEN.
//  * Up to 20261128.1 (levels 1 and 2): romfs.bin is laid over the host's own RomFS (the host's files stay
//    visible), must be one file, HEN's memory holds only so many files, and the host's own main.npdm is used.
//  * Level 3, kaiHEN 20261201 and newer (or the HEN of ouncebrew/kaihen#34): romfs.bin may be a folder of parts
//    (romfs.bin/00, 01, ...), the empty file romfs.replace makes the image the whole RomFS, and exefs/main.npdm
//    is used when it has the host's ACID and ACI0 (so a game keeps its own stack size and address space).
//    Signature patches, which Add to HOME needs, come from #34's HEN (code_verification.bin, signature_data) or
//    from SeedSwap's plugin (plugin/, plat_signature_source).
//  * With exefs.nsp present, none of the host's own code files is served.
#pragma once
#include "util.h"

#define KLFS_CONTENTS "/kaihen/contents"
// KLFS_HOSTS_INI (util.h): SS_ROOT/kaihen-hosts.ini
#define KLFS_FILES_WARN 12000
#define KLFS_OWN_SUFFIX ".host"
#define KLFS_NPDM_MARK "exefs.seedswap"

// The program is a game (kaiHEN's isApplicationProgramId): a 01 or 04 ID above the system range.
bool klfs_covers(uint64_t program);
// What this boot's kaiHEN serves (plat_layeredfs): 0 nothing, 1 the 04 IDs, 2 Switch 1 games too, 3 with
// parts, romfs.replace and exefs/main.npdm as well.
void klfs_set_level(int level);
int klfs_level(void);
// kaiHEN's LayeredFS serves the program this boot.
bool klfs_serves(uint64_t program);
// Its folder: KLFS_CONTENTS/<id with the last three digits 000>.
void klfs_dir(uint64_t program, char *out, size_t n);
// The file is stored in parts (a FAT32 card): kaiHEN before level 3 reads romfs.bin as one file only.
bool klfs_split(const char *path);
// A game in a host replaces the host's RomFS: the empty file romfs.replace beside romfs.bin (on), or none.
bool klfs_set_replace(const char *dir, bool on);
// exefs/main.npdm in a host's folder: the host's signed NPDM with the game's process fields. n 0 takes
// SeedSwap's one away again (KLFS_NPDM_MARK beside exefs/ says it is SeedSwap's). True when nothing changed.
bool klfs_set_npdm(const char *dir, const uint8_t *npdm, size_t n);
// kaiHEN writes a program's own code verification data and main.npdm into this file when the program starts
// with signature patches on (0x1a4 bytes at 0, u32 NPDM size at 0x1a4, the NPDM at 0x1a8). SeedSwap makes
// it with KLFS_SIGNATURE_DATA_BYTES zero bytes.
#define KLFS_SIGNATURE_DATA_BYTES 0x4000
void klfs_signature_data_path(uint64_t program, char *out, size_t n);
// The records Loader's check needs for an installed program whose NCA header was changed: each the SHA-256 of
// the header's bytes 0x200-0x400 as installed, then the 0x1a4 bytes for the header as it was signed.
#define KLFS_VERIFICATION_RECORD (0x20 + 0x1a4)
#define KLFS_VERIFICATION_MAX 16
void klfs_code_verification_path(uint64_t program, char *out, size_t n);
// The number of files in a RomFS image on the card; -1 when it can't be read.
int klfs_romfs_files(const char *romfs_path);

// SeedSwap's list of hosts (KLFS_HOSTS_INI, host=<id> lines).
int klfs_hosts_read(uint64_t *ids, int max);
bool klfs_hosts_add(uint64_t id);
bool klfs_hosts_remove(uint64_t id);   // true also when it wasn't listed

// A host's own loose mods (romfs/ and exefs/ in its folder) would be laid over the game put into it. park:
// they are renamed aside (romfs.host, exefs.host) while a game is in; otherwise put back.
bool klfs_park_own(const char *dir, bool park, char *err, size_t errn);
