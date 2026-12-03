// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "platform.h"

#define OVERLAY_DIR "/ns2jb-modloader/contents/0100ee5021c9e000"

// Where SeedSwap keeps its files (issue 18). A card whose SD:/seedswap already holds something keeps everything
// there, unless SeedSwap already used the new places on it (SD:/config/seedswap is there). Otherwise the data (dumps, games, saves, hosts, ...) goes in SD:/switch/seedswap, beside the NRO, and
// config.ini and log.txt in SD:/config/seedswap. ss_paths_init() decides once at start (main.c, after plat_init);
// until it runs the paths are the old ones, which the PC tools and tests rely on.
#define SS_ROOT_OLD "/seedswap"
#define SS_ROOT_NEW "/switch/seedswap"
#define SS_CONFIG_NEW "/config/seedswap"
#define SS_PATH_MAX 64
extern char SS_ROOT[SS_PATH_MAX], SS_CONFIG[SS_PATH_MAX];
// Paths under them, set with them
extern char NSP_DIR[SS_PATH_MAX], HOME_DIR[SS_PATH_MAX], HOSTS_DIR[SS_PATH_MAX], MODS_DIR[SS_PATH_MAX],
    NUPKG_DIR[SS_PATH_MAX], KLFS_HOSTS_INI[SS_PATH_MAX], COMPAT_PATCHER[SS_PATH_MAX], COMPAT_PATCHER_TRY[SS_PATH_MAX],
    LEGACY_HOST_NPDM[SS_PATH_MAX], CONFIG_INI[SS_PATH_MAX], LOG_PATH[SS_PATH_MAX], GAMES_DIR[SS_PATH_MAX],
    SAVES_DIR[SS_PATH_MAX], BACKUPS_DIR[SS_PATH_MAX], SYSTEM_DIR[SS_PATH_MAX], STATE_INI[SS_PATH_MAX],
    JOURNAL_INI[SS_PATH_MAX];
void ss_paths_init(void);
// The paths for a root and a config folder (ss_paths_init's choice, or a test's).
void ss_paths_set(const char *root, const char *config);

// progress callback: frac 0..1 (negative = indeterminate), short status text; return false to abort
typedef bool (*ProgressFn)(float frac, const char *text);

bool ini_get(const char *text, const char *key, char *out, size_t n);
void ini_text_set(char **text, const char *key, const char *value);   // sets or adds key=value; NULL removes it
int64_t ini_get_i64(const char *text, const char *key, int64_t def);

char *read_text(VfsRoot r, const char *path, size_t max);           // malloc'd, NUL-terminated
bool write_text(VfsRoot r, const char *path, const char *text);     // replace file
bool read_blob(VfsRoot r, const char *path, size_t max, void **out, size_t *len);

// The keys text for reading dumps: prod.keys (keys_path), then title.keys when the card has one. title.keys
// holds "rights ID = title key" lines, the key still encrypted with the title KEK as in a common ticket (as
// Eden, yuzu and hactool keep it), so keys_get(text, rights ID in hex) finds the title key of a dump with no
// usable ticket. NULL when prod.keys can't be read. malloc'd; wipe it before freeing.
char *keys_read(const char *keys_path);
// Where title.keys is: SD:/switch/title.keys or SS_ROOT/title.keys (the first there), else NULL.
const char *title_keys_path(void);

void app_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *app_log_tail(void);  // in-memory copy of this session's log

void uid_hex(const Uid *u, char out[33]);
bool uid_parse(const char *hex, Uid *u);
void fmt_bytes(int64_t n, char *out, size_t sz);
bool mkdirs(VfsRoot r, const char *path);

typedef struct { int files, dirs; int64_t bytes; } TreeStats;
bool tree_stats(VfsRoot r, const char *path, TreeStats *st);
// copy a directory tree between roots (dst created); progress over total bytes
bool copy_tree(VfsRoot sr, const char *src, VfsRoot dr, const char *dst, int64_t total, int64_t *done, ProgressFn cb);
bool clear_dir(VfsRoot r, const char *path);  // delete everything inside, keep the directory
// copy_tree into a save, calling commit() whenever the next file would take what was written since the
// last commit past budget bytes (files counted in whole 16 KiB blocks). budget <= 0: no commits.
bool copy_tree_commit(VfsRoot sr, const char *src, VfsRoot dr, const char *dst, int64_t total, int64_t *done,
                      ProgressFn cb, int64_t budget, int (*commit)(void));
// What a tree takes in a save: all files in 16 KiB blocks (+ one per directory), and the largest file.
// Adds to *blocks and raises *largest.
bool tree_save_room(VfsRoot r, const char *path, int64_t *blocks, int64_t *largest);
