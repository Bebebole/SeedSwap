// SPDX-License-Identifier: GPL-2.0-only
// Write-behind for the big copies (Convert's romfs.bin, Add to HOME's game data): the copy loop hands each
// filled buffer to a writer thread and goes on reading, decrypting and checking the next piece while the last
// one is written. Writes keep their order. Without a thread (none could be started) each write happens at once,
// in the caller's thread.
//
// Samples: with wb_sample on, a digest of a few bytes at every `every` bytes of the output (and of its end) is
// kept as the data goes out; wb_check reads those bytes back from the card and compares. Together with the
// checks the callers make in memory before handing data over, this replaces reading the whole file back.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// the card spot-check: a sample (or a hash block) every 64 MiB, samples 64 KiB long
#define WB_SPOT_EVERY (64ull << 20)
#define WB_SPOT_LEN (64u << 10)

typedef int (*WbWriteFn)(void *user, uint64_t off, const void *buf, size_t n);   // 0 = written
typedef int (*WbReadFn)(void *user, uint64_t off, void *buf, size_t n);          // 0 = read in full
typedef const char *(*WbErrFn)(void);                                              // why the last write failed

typedef struct Wb Wb;

// size: bytes per buffer. NULL: not enough memory.
Wb *wb_start(WbWriteFn write, void *user, WbErrFn why, size_t size);
size_t wb_size(const Wb *w);
bool wb_threaded(const Wb *w);   // a writer thread was started (still known after wb_finish)
// A free buffer of wb_size bytes (waits while all are being written). The same one until wb_put.
uint8_t *wb_buf(Wb *w);
// Writes the first n bytes of the wb_buf buffer at off. false once a write has failed (wb_error says why).
bool wb_put(Wb *w, uint64_t off, size_t n);
// The same for data of any size, copied.
bool wb_write(Wb *w, uint64_t off, const void *data, size_t n);
void wb_sample(Wb *w, uint64_t every, size_t len);
// Waits for every write. false if one failed. The buffers are freed; samples stay for wb_check.
bool wb_finish(Wb *w);
bool wb_failed(const Wb *w);
const char *wb_error(const Wb *w);
// After wb_finish: 0 = every sample reads back as written, 1 = one differs (*bad_at: where), -1 = a read failed.
int wb_check(const Wb *w, WbReadFn read, void *user, uint64_t *bad_at);
int wb_samples(const Wb *w);
uint64_t wb_bytes(const Wb *w);     // bytes written
uint64_t wb_wait_ms(const Wb *w);   // time the caller spent waiting for a free buffer (the card was the slower side)
// Stops (queued writes are dropped), waits for the writer, frees. NULL is fine.
void wb_free(Wb *w);

// WbWriteFn / WbReadFn for a VfsFile
int wb_vfs_write(void *file, uint64_t off, const void *buf, size_t n);
int wb_vfs_read(void *file, uint64_t off, void *buf, size_t n);
