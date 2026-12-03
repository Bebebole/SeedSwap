// SPDX-License-Identifier: GPL-2.0-only
// .nup dumps (a55uka's NUP format, made by KaiDump on the console or nup pack on a PC): the base game's file tree
// and, when there is one, the update's full tree (not differences), each with an exefs and a romfs folder; a file
// both trees hold is stored once. No NCAs, no tickets, no keys needed. Layout (little endian):
//   header 0x80: "NUP" 1, u16 0x80, u16 1, u32 table offset (0x80), u32 0, u64 table size, SHA-256 of the table,
//     u64 where file data starts, u64 file size, u64 title count, 16 bytes of identity, zeros
//   table: "TOC" 1, u32 titles, u32 folders, u32 0, u64 files, u64 names offset, u64 names size (in the table), u64 0
//     titles, 0x40 each: u64 title ID, u32 root, exefs and romfs folder, u32 version, u8 kind (0 the game, 1 an
//       update, 2 add-on content), u8 flags, u16 0, u32 0, u64 offset and u32 size of its record: fields of u16
//       type, u16 0, u32 length and the value (1 = main.npdm, 2 = control.nacp, 4 = display version, 5 = the
//       game's name, 7 = the build ID, 8 = the dump's name, 9 = names by language)
//     add-on content (a Switch 2 Edition upgrade pack, DLC) has no code: exefs folder 0xFFFFFFFF
//     folders, 0x18 each: u32 name offset and length, u32 first child and child count, u64 0
//     files, 0x50 each: u32 name offset and length, u64 size, u64 offset in the dump, u64 stored size, SHA-256 (of
//       the file itself), u8 codec (0 stored as it is, 1 one zstd frame), 15 zero bytes
//     children, u32 each: < folders = a folder, else a file (minus the folder count); a folder's children are
//       [first, first + count)
//     names (not terminated)
// SeedSwap converts a .nup into a library game: the newest tree's exefs becomes the code image, its romfs folder a
// RomFS image (romfs.bin), every file checked against its SHA-256 when copied, then the card spot-checked. A .nup of
// add-on content is DLC (dlcpkg.h): its romfs folder becomes the pack's RomFS image, built into the game.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "stage.h"

typedef int (*NupReadFn)(void *user, uint64_t off, void *buf, size_t n);   // 0 = read all n bytes

typedef struct {
    uint64_t title_id;
    uint32_t version;
    bool update;
    bool addon;                    // add-on content: no exefs folder (NUP_NONE)
    uint32_t root, exefs, romfs;   // folder numbers
} NupTitle;

#define NUP_NONE 0xFFFFFFFFu

typedef struct Nup Nup;

bool nup_is_name(const char *path);   // ends with .nup
bool nup_is_header(const uint8_t *h, size_t n);
// Reads and checks the table (its SHA-256, every entry in bounds, no folder inside itself). A .nup holds a base
// game (with its update or not), or add-on content, or both.
Nup *nup_open(NupReadFn read, void *user, uint64_t size, char *err, size_t errn);
void nup_close(Nup *n);
// The file is read through read and user from now on (the same .nup opened again).
void nup_set_reader(Nup *n, NupReadFn read, void *user);
const NupTitle *nup_base(const Nup *n);     // the base game's tree; NULL when the .nup holds add-on content only
const NupTitle *nup_newest(const Nup *n);   // the update's tree when there is one, else the base game's (or NULL)
int nup_addon_count(const Nup *n);
const NupTitle *nup_addon(const Nup *n, int i);
// The game's name from the base game's record, else another title's ("" when none has one).
void nup_name(const Nup *n, char *out, size_t outn);
// The name in one title's record: field 5, else a localized name (field 9: American, British, any English, the
// first), else the names in its control data (field 2, pkg_nacp_names).
void nup_record_name(const uint8_t *rec, uint64_t size, char *out, size_t outn);
// The newest tree's display version: its record's field 4, else the numeric version as major.minor.patch.
void nup_display_version(const Nup *n, char *out, size_t outn);
// The publisher in the base or newest record's control data (field 2), "" when the dump has none.
void nup_publisher(const Nup *n, char *out, size_t outn);
// The code files of a tree, each checked against its SHA-256; main.npdm must name program_id.
bool nup_exefs(Nup *n, const NupTitle *t, uint64_t program_id, StageExefs *out, char *err, size_t errn);
// The RomFS image of a tree's romfs folder: its size (for the free-space check), and the image written to path on
// the SD card (written behind, each file checked as it is read), then 64 KiB in every 64 MiB and the end read back
// and compared. On failure (or when cb says stop) the file is deleted.
// A RomFS image's name hash and the number of buckets its hash tables get for a number of entries.
uint32_t nup_name_hash(uint32_t parent, const uint8_t *name, size_t len);
uint32_t nup_hash_count(uint32_t entries);
bool nup_romfs_size(Nup *n, const NupTitle *t, uint64_t *size, char *err, size_t errn);
bool nup_romfs(Nup *n, const NupTitle *t, const char *path, ProgressFn cb, RomfsResult *out, char *err, size_t errn);
// The same RomFS image written through write at [to, to + size), front to back, each file checked against its
// SHA-256 as it is read; sha_out gets the SHA-256 of the whole image. progress(puser, done, total) may say stop.
typedef int (*NupWriteFn)(void *user, uint64_t off, const void *buf, size_t n);   // 0 = written
typedef bool (*NupCopyFn)(void *user, uint64_t done, uint64_t total);
bool nup_romfs_write(Nup *n, const NupTitle *t, NupWriteFn write, void *wuser, uint64_t to, uint8_t sha_out[32],
                     NupCopyFn progress, void *puser, char *err, size_t errn);
