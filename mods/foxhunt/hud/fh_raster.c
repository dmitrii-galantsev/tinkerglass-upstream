// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_raster.h"

void fh_cv_init(fh_canvas *c, uint32_t *px, int w, int h, fh_dirty *d) {}
void fh_cv_init_a8(fh_canvas *c, uint8_t *a8, int ox, int oy, int w, int h) {}
void fh_cv_clip(fh_canvas *c, int x, int y, int w, int h) {}
void fh_cv_unclip(fh_canvas *c) {}
void fh_cv_mark(fh_canvas *c, int x, int y, int w, int h) {}
void fh_cv_clear(fh_canvas *c, int x, int y, int w, int h, uint32_t argb) {}
void fh_blend_px(fh_canvas *c, int x, int y, uint32_t argb) {}
void fh_fill_rect(fh_canvas *c, int x, int y, int w, int h, uint32_t argb) {}
void fh_fill_rrect(fh_canvas *c, int x, int y, int w, int h, int r, uint32_t argb) {}
void fh_hline(fh_canvas *c, int x, int y, int w, uint32_t argb) {}
void fh_vline(fh_canvas *c, int x, int y, int h, uint32_t argb) {}
void fh_line_aa(fh_canvas *c, int x0_q4, int y0_q4, int x1_q4, int y1_q4, int width_q4, uint32_t argb) {}
void fh_fill_tri(fh_canvas *c, int x0_q4, int y0_q4, int x1_q4, int y1_q4, int x2_q4, int y2_q4, uint32_t argb) {}
void fh_fill_poly(fh_canvas *c, const int32_t *xy_q4, int n, uint32_t argb) {}
void fh_fill_disc(fh_canvas *c, int cx, int cy, int r, uint32_t argb) {}
void fh_ring(fh_canvas *c, int cx, int cy, int r0, int r1, uint32_t argb) {}
void fh_arc(fh_canvas *c, int cx, int cy, int r0, int r1, int a0, int a1, uint32_t argb) {}
void fh_blit_a8(fh_canvas *c, const fh_canvas *layer, uint32_t rgb, int alpha) {}
int fh_atan2_ang(int dx, int dy) { return 0; }
