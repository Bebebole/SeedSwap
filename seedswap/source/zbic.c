// SPDX-License-Identifier: GPL-2.0-only
// ZBIC: how Switch 2 code files compress their segments (NSO flag 0x80): zstd frames with the magic "ZBIC" whose
// entropy tables are written with binary interpolative coding. Decoded with Atmosphere's zstd (vendor/zstd-zbic).
// The build makes every symbol here local except zbic_decompress, so it does not clash with the stock zstd that
// .nsz files use.
#define __EMSCRIPTEN__ 1   // in zstd.inc this only turns multithreading off
#define ZSTD_ZBIC_SUPPORT 1
#define NDEBUG 1
#include "vendor/zstd-zbic/zstd.inc"

long zbic_decompress(const uint8_t *src, size_t src_size, uint8_t *dst, size_t dst_size);

long zbic_decompress(const uint8_t *src, size_t src_size, uint8_t *dst, size_t dst_size) {
    size_t r = ZSTD_decompress(dst, dst_size, src, src_size);
    return ZSTD_isError(r) ? -1 : (long)r;
}
