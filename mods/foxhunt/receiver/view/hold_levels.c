// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hold_levels.h"
#include <errno.h>
#include <string.h>
#include <sys/stat.h>

static uint32_t rd24(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16; }

int hold_frame_powers(const radio_frame_t *f, uint32_t p16[4], uint8_t *flags) {
    if (!f || !f->u.h.n) return 0;
    const uint8_t fmt = f->u.h.fmt & IQP_FMT_MASK;
    const uint8_t *src = f->u.bytes + sizeof f->u.h;
    if (fmt == IQP_FMT_IQ8_MRC4) {
        /* The CP's p[a] is an EMA of the sum over 64 every-64th 8-bit samples (cp_mrc4.h, CP_W_STEP 64, CP_W_BLOCK
         * 4096): mean byte^2 = p / 64, and 16-bit power = byte^2 * 256, so p16 = 4 * p. */
        for (int a = 0; a < 4; a++) p16[a] = rd24(src + 4 * a) * 4u;
        if (flags) *flags = HOLD_LEVEL_FLAG_CP;
        return 1;
    }
    if (fmt == IQP_FMT_IQ8X4) {
        /* Fallback without the CP hook: [I0 Q0 I1 Q1 I2 Q2 I3 Q3] int8 per sample, 16-bit value = byte << 4. */
        const uint32_t n = f->u.h.n;
        const uint32_t step = n >= 512 ? 8u : 1u;
        uint64_t sum[4] = { 0, 0, 0, 0 };
        uint32_t count = 0;
        for (uint32_t k = 0; k < n; k += step) {
            const int8_t *s = (const int8_t *)(src + (size_t)k * 8u);
            for (int a = 0; a < 4; a++) {
                const int32_t i = s[2 * a], q = s[2 * a + 1];
                sum[a] += (uint64_t)(i * i + q * q);
            }
            count++;
        }
        if (!count) return 0;
        for (int a = 0; a < 4; a++) p16[a] = (uint32_t)((sum[a] * 256u) / count);
        if (flags) *flags = HOLD_LEVEL_FLAG_RAW;
        return 1;
    }
    return 0;
}

int hold_levels_make_fifo(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) return S_ISFIFO(st.st_mode) ? 0 : -1;
    if (mkfifo(path, 0644) == 0) return 0;
    return errno == EEXIST ? 0 : -1;
}

void hold_level_fill(hold_level_rec *r, uint32_t seq, uint64_t t_mono_us, uint16_t mhz, uint8_t bw, int32_t gain,
                     uint8_t flags, const uint32_t p16[4]) {
    memset(r, 0, sizeof *r);
    r->magic = HOLD_LEVEL_MAGIC;
    r->seq = seq;
    r->t_mono_us = t_mono_us;
    for (int a = 0; a < 4; a++) r->p[a] = p16[a];
    r->gain = gain;
    r->mhz = mhz;
    r->flags = flags;
    r->bw = bw;
    r->version = HOLD_LEVEL_VERSION;
}

void hold_frame_cov(const radio_frame_t *f, cov4_sums *s, uint32_t p[4]) {
    const int8_t *x = (const int8_t *)(f->u.bytes + sizeof f->u.h);
    const uint32_t n = f->u.h.n;
    int64_t before[4];
    memcpy(before, s->pw, sizeof before);
    cov4_acc(COV4_IMPL_MULL, x, n, s);
    for (int i = 0; i < 4; i++) p[i] = hold_power16(s->pw[i] - before[i], n);
}
