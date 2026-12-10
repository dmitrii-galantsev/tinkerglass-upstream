// SPDX-License-Identifier: AGPL-3.0-or-later
/* The row blends of fh_raster (NEON on the goggles) against fh_blend_px, pixel by pixel, on random rows. Built for the
 * host and, under qemu, for the goggles' CPU. Prints PASS/FAIL lines, exits nonzero on any FAIL. */
#include <stdio.h>
#include <string.h>
#include "../hud/fh_raster.h"

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8 ^ rng << 13; }

#define W 203

int main(void) {
    static uint32_t a[W], b[W];
    static uint8_t cov[W];
    int bad = 0, rows = 0;
    for (int it = 0; it < 4000; it++) {
        for (int i = 0; i < W; i++) {
            a[i] = b[i] = rnd() | (it & 1 ? 0xff000000u : 0);
            cov[i] = rnd() % 3 == 0 ? 0 : (uint8_t)rnd();
            if (it % 5 == 0 && i % 16 < 9) cov[i] = 0;
        }
        const int off = (int)(rnd() % 7), n = W - off - (int)(rnd() % 9);
        const uint32_t rgb = rnd() & 0xffffffu;
        const int alpha = it % 7 == 0 ? 255 : it % 11 == 0 ? 0 : (int)(rnd() % 256);
        fh_canvas c;
        fh_cv_init(&c, b, W, 1, NULL);
        if (it % 2) {
            fh_blend_row_a8(a + off, cov + off, n, rgb, alpha);
            for (int i = off; i < off + n; i++) {
                const unsigned al = (unsigned)DIV255(cov[i] * alpha);
                if (al) fh_blend_px(&c, i, 0, rgb | al << 24);
            }
        } else {
            uint32_t pal[16];
            for (int k = 0; k < 16; k++) pal[k] = k ? rnd() : 0;
            for (int i = 0; i < W; i++) cov[i] = cov[i] % 3 == 0 ? 0 : (uint8_t)(cov[i] % 16);
            fh_blend_row_ids(a + off, cov + off, n, pal);
            for (int i = off; i < off + n; i++) if (cov[i]) fh_blend_px(&c, i, 0, pal[cov[i]]);
        }
        rows++;
        if (memcmp(a, b, sizeof a)) {
            int i = 0;
            while (a[i] == b[i]) i++;
            if (bad++ < 5) printf("FAIL: row %d (%s) pixel %d: %08x, fh_blend_px gives %08x\n", it, it % 2 ? "a8" : "ids", i, a[i], b[i]);
        }
    }
    if (!bad) printf("PASS: %d random rows blend as fh_blend_px does\n", rows);
    return bad != 0;
}
