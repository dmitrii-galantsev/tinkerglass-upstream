// SPDX-License-Identifier: AGPL-3.0-or-later
/* Header-only writer of synthetic S2Whole records: the documented framing, made-up values (no real capture).
 * Levels are ints so tests can write values outside -127..0. */
#ifndef S2W_SYNTH_H
#define S2W_SYNTH_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t *d; size_t n, cap; } s2w_buf;

static inline void s2w_init(s2w_buf *b) { b->d = NULL; b->n = b->cap = 0; }
static inline void s2w_free(s2w_buf *b) { free(b->d); s2w_init(b); }
static inline void s2w_clear(s2w_buf *b) { b->n = 0; }

static inline void s2w_put(s2w_buf *b, const void *p, size_t n) {
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap : 1024;
        while (c < b->n + n) c *= 2;
        b->d = realloc(b->d, c);
        if (!b->d) abort();
        b->cap = c;
    }
    if (n) memcpy(b->d + b->n, p, n);
    b->n += n;
}

static inline void s2w_le16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void s2w_le32(uint8_t *p, int32_t v) {
    uint32_t u = (uint32_t)v;
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(u >> (8 * i));
}

/* One record: f6 64, length, tick, zero words, stream tag 80 b4, message id, payload length, payload. */
static inline void s2w_record(s2w_buf *b, unsigned tick, unsigned msg, const uint8_t *payload, int plen) {
    uint8_t h[24] = { 0xf6, 0x64 };
    s2w_le16(h + 2, (unsigned)(24 + plen));
    s2w_le16(h + 4, tick);
    h[14] = 0x80; h[15] = 0xb4;
    s2w_le16(h + 16, msg);
    s2w_le16(h + 18, (unsigned)plen);
    s2w_put(b, h, sizeof h);
    s2w_put(b, payload, (size_t)plen);
}

/* Filler bytes below 0xf6, so a payload never holds a magic. */
static inline void s2w_pattern(uint8_t *p, int n, unsigned seed) {
    for (int i = 0; i < n; i++) p[i] = (uint8_t)(0x11 + ((seed * 31u + (unsigned)i * 7u) % 0xd0));
}

/* 0x6085: 4 x s32 at payload +10 */
static inline void s2w_level_6085(s2w_buf *b, unsigned tick, const int dbm[4]) {
    uint8_t p[50];
    s2w_pattern(p, sizeof p, tick);
    for (int i = 0; i < 4; i++) s2w_le32(p + 10 + 4 * i, dbm[i]);
    s2w_le16(p + 26, 4);
    s2w_record(b, tick, 0x6085, p, sizeof p);
}

/* 0x6231: 4 x s32 at payload +4 */
static inline void s2w_level_6231(s2w_buf *b, unsigned tick, const int dbm[4]) {
    uint8_t p[58];
    s2w_pattern(p, sizeof p, tick + 1);
    s2w_le16(p, 4);
    for (int i = 0; i < 4; i++) s2w_le32(p + 4 + 4 * i, dbm[i]);
    s2w_record(b, tick, 0x6231, p, sizeof p);
}

/* 0x1020: 4 x u16 at payload +6, code = dBm + 96 */
static inline void s2w_level_1020(s2w_buf *b, unsigned tick, const int dbm[4]) {
    uint8_t p[62];
    s2w_pattern(p, sizeof p, tick + 2);
    for (int i = 0; i < 4; i++) s2w_le16(p + 6 + 2 * i, (unsigned)(dbm[i] + 96) & 0xffffu);
    s2w_record(b, tick, 0x1020, p, sizeof p);
}

/* 0x6041: nf = MHz - 3186 at payload +14 */
static inline void s2w_chan_6041(s2w_buf *b, unsigned tick, int mhz) {
    uint8_t p[58];
    s2w_pattern(p, sizeof p, tick + 3);
    s2w_le16(p + 14, (unsigned)(mhz - 3186));
    s2w_record(b, tick, 0x6041, p, sizeof p);
}

/* 0x6044: nf at payload +18 */
static inline void s2w_chan_6044(s2w_buf *b, unsigned tick, int mhz) {
    uint8_t p[22];
    s2w_pattern(p, sizeof p, tick + 4);
    s2w_le16(p + 18, (unsigned)(mhz - 3186));
    s2w_record(b, tick, 0x6044, p, sizeof p);
}

/* Any other message id (or a known one with a payload too short to decode). */
static inline void s2w_filler(s2w_buf *b, unsigned tick, unsigned msg, int plen) {
    uint8_t p[4096];
    s2w_pattern(p, plen, msg + tick);
    s2w_record(b, tick, msg, p, plen);
}

/* Bytes that contain no 0xf6, so none of them can start a record. */
static inline void s2w_garbage(s2w_buf *b, int n, unsigned seed) {
    for (int i = 0; i < n; i++) {
        uint8_t v = (uint8_t)((seed = seed * 1664525u + 1013904223u) >> 24);
        if (v == 0xf6) v = 0x00;
        s2w_put(b, &v, 1);
    }
}

/* A magic with a length outside 24..4096, then pad garbage bytes: 4 + pad bytes that must be skipped. */
static inline void s2w_badlen(s2w_buf *b, unsigned len, int pad, unsigned seed) {
    uint8_t h[4] = { 0xf6, 0x64 };
    s2w_le16(h + 2, len);
    s2w_put(b, h, 4);
    s2w_garbage(b, pad, seed);
}

/* The first keep bytes of a record: the cut tail a rotation leaves. */
static inline void s2w_cut(s2w_buf *b, unsigned tick, unsigned msg, int plen, int keep) {
    s2w_buf t;
    s2w_init(&t);
    s2w_filler(&t, tick, msg, plen);
    s2w_put(b, t.d, (size_t)(keep < (int)t.n ? keep : (int)t.n));
    s2w_free(&t);
}

static inline int s2w_write_file(const char *path, const s2w_buf *b) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (b->n && fwrite(b->d, 1, b->n, f) != b->n) { fclose(f); return -1; }
    return fclose(f);
}

#endif
