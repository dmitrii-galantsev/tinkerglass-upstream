// SPDX-License-Identifier: AGPL-3.0-or-later
/* Integer drawing on the 0xAARRGGBB canvas or on an 8 bit coverage layer: every primitive is clipped and marks the
 * tiles it touches. Coordinates are screen pixels; the _q4 ones are in 1/16 pixel. Angles are 1/1024 of a turn,
 * 0 up, clockwise (the minimap's theta = atan2(dx, -dy)). After tg_ui_text the caller calls fh_cv_mark itself. */
#ifndef FH_RASTER_H
#define FH_RASTER_H
#include <stdint.h>
#include "fh_dirty.h"

#define FH_Q4 16
#define FH_ANG_TURN 1024

/* The ARGB canvas is opaque (the HUD owns a black background). A canvas: ARGB pixels (px) or, for the arrow's layers, coverage bytes (a8: argb's alpha sets the coverage, the
 * colour is ignored). ox, oy: the screen position of the buffer's first pixel. */
typedef struct {
    uint32_t *px;
    uint8_t *a8;
    int ox, oy, w, h, stride;               /* stride in elements */
    int cx0, cy0, cx1, cy1;                 /* clip in screen pixels, end exclusive */
    fh_dirty *dirty;                        /* NULL: not tracked (layers) */
} fh_canvas;

void fh_cv_init(fh_canvas *c, uint32_t *px, int w, int h, fh_dirty *d);
void fh_cv_init_a8(fh_canvas *c, uint8_t *a8, int ox, int oy, int w, int h);
void fh_cv_clip(fh_canvas *c, int x, int y, int w, int h);          /* intersected with the buffer */
void fh_cv_unclip(fh_canvas *c);
void fh_cv_mark(fh_canvas *c, int x, int y, int w, int h);
void fh_cv_clear(fh_canvas *c, int x, int y, int w, int h, uint32_t argb);   /* sets, does not blend */

void fh_blend_px(fh_canvas *c, int x, int y, uint32_t argb);
void fh_fill_rect(fh_canvas *c, int x, int y, int w, int h, uint32_t argb);
void fh_fill_rrect(fh_canvas *c, int x, int y, int w, int h, int r, uint32_t argb);
void fh_stroke_rrect(fh_canvas *c, int x, int y, int w, int h, int r, int t, uint32_t argb);   /* inside the box */
void fh_hline(fh_canvas *c, int x, int y, int w, uint32_t argb);
void fh_vline(fh_canvas *c, int x, int y, int h, uint32_t argb);
void fh_line_aa(fh_canvas *c, int x0_q4, int y0_q4, int x1_q4, int y1_q4, int width_q4, uint32_t argb);
void fh_fill_tri(fh_canvas *c, int x0_q4, int y0_q4, int x1_q4, int y1_q4, int x2_q4, int y2_q4, uint32_t argb);
void fh_fill_poly(fh_canvas *c, const int32_t *xy_q4, int n, uint32_t argb);         /* convex, n points */
void fh_fill_disc(fh_canvas *c, int cx, int cy, int r, uint32_t argb);
void fh_ring(fh_canvas *c, int cx, int cy, int r0, int r1, uint32_t argb);
void fh_arc(fh_canvas *c, int cx, int cy, int r0, int r1, int a0, int a1, uint32_t argb);   /* a0 to a1 clockwise */
/* Blends a coverage layer in one colour; alpha scales the coverage (255 = as drawn). */
void fh_blit_a8(fh_canvas *c, const fh_canvas *layer, uint32_t rgb, int alpha);

int fh_atan2_ang(int dx, int dy);           /* FH_ANG_TURN units, 0 up (dy < 0), clockwise */

#endif
