/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SETTINGS_TEST_FRAME_HASH_H
#define SETTINGS_TEST_FRAME_HASH_H
#include <stddef.h>
#include <stdint.h>

/* What style.test.ts compares frames by: FNV-1a 64 over each pixel's 24-bit RGB, the bytes a PPM dump holds. */
static uint64_t frame_hash(const uint32_t *px, size_t n) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < n; i++) h = (h ^ (px[i] & 0xffffffu)) * 1099511628211ull;
    return h;
}
#endif
