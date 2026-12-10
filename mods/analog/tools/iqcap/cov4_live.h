// SPDX-License-Identifier: AGPL-3.0-or-later
/* cov4 --live: the windows of the last 100 ms summed for a viewer (README.md, "cov4", "--live"). The processing thread
 * adds each WIN record; the live thread takes the sums and clears them. Host-tested in test/cov4_test.c. */
#ifndef COV4_LIVE_H
#define COV4_LIVE_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "cov4_fmt.h"

typedef struct {
    int64_t pw[4], re[3], im[3];        /* pairs 01 02 03 */
    uint64_t samples, clip;
    uint32_t windows;
} cov4_live_acc;

static inline void cov4_live_add(cov4_live_acc *a, const cov4_win *w)
{
    for (int c = 0; c < 4; c++) { a->pw[c] += w->pw[c]; a->clip += w->clip[c]; }
    for (int q = 0; q < 3; q++) { a->re[q] += w->re[q]; a->im[q] += w->im[q]; }
    a->samples += w->n;
    a->windows++;
}

/* p: dB x 10 per chain (10 log10 of the mean power per sample, minus the gain); ph: chain 1..3 against chain 0 in
 * degrees (arg C_0j is chain 0 minus chain j, so its negative); co: coherence x 100; clip: clipped components per
 * mille. 0 when the sums are empty. */
typedef struct { int p[4], ph[3], co[3], clip; } cov4_live_out;

static inline int cov4_live_get(const cov4_live_acc *a, int gain, cov4_live_out *o)
{
    memset(o, 0, sizeof *o);
    if (!a->samples) return 0;
    const double n = (double)a->samples;
    for (int c = 0; c < 4; c++) {
        const double m = (double)a->pw[c] / n;
        o->p[c] = (int)lrint((m > 0 ? 10 * log10(m) : -100.0) * 10 - gain * 10);
    }
    for (int q = 0; q < 3; q++) {
        const double re = (double)a->re[q], im = (double)a->im[q], d = sqrt((double)a->pw[0] * (double)a->pw[q + 1]);
        o->ph[q] = (int)lrint(atan2(-im, re) * 180 / M_PI);
        o->co[q] = d > 0 ? (int)lrint(hypot(re, im) / d * 100) : 0;
    }
    o->clip = (int)(a->clip * 1000 / (8 * a->samples));
    return 1;
}
#endif
