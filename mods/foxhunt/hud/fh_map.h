// SPDX-License-Identifier: AGPL-3.0-or-later
/* The minimap: heat disc from per-pixel lookup tables, ring rim, rings, wedge and markers; hud/proto map.js. */
#ifndef FH_MAP_H
#define FH_MAP_H
#include <stdint.h>
#include "tg_ui.h"
#include "fh_raster.h"
#include "../engine/fh_engine.h"

#define FH_MAP_BOX 280                      /* 2 x rim radius at k = 1 */
#define FH_MAP_BINS 72
#define FH_MAP_CELLS 24

/* what a pixel's distance from the centre alone decides, per 1/64 pixel (fh_map.cell): the disc's base, the rings, and
 * the edge's fade and rim lines, each as p * m + c on premultiplied colour */
#define FH_MAP_RMAX ((FH_MAP_BOX / 2 + 1) * 64)
typedef struct {
    float r, base[4], m1, c1[4], m2, c2[4], fj;
    int16_t j0;
    uint8_t zone, heat_ok;                  /* zone 0: disc, 1: between disc and rim, 2: rim */
} fh_map_r;

typedef struct {
    float k;                                /* 0.5..1 (the box is sized for 1) */
    int cx, cy;
    tg_ui *ui;                              /* set by the caller for the ring labels; NULL: none */
    uint16_t ang[FH_MAP_BOX * FH_MAP_BOX];  /* angle from up, clockwise, 1/65536 of a turn, per pixel of the box */
    uint16_t cell[FH_MAP_BOX * FH_MAP_BOX]; /* distance from the centre in 1/64 pixel, 0xffff outside the rim */
    float heat_hold[FH_MAP_BINS * FH_MAP_CELLS], ring_hold[FH_MAP_BINS];   /* ring_hold < 0: never seen */
    double t_last, t_lost;
    float zero_last, lost_conf;
    int last_state, peak_cell;              /* peak_cell: bin * FH_MAP_CELLS + cell of the strongest heat, -1 none */
    float peak_level;
    fh_map_r rt[FH_MAP_RMAX];
} fh_map;

void fh_map_init(fh_map *m, float k);
/* The box the map draws in, in screen pixels. */
void fh_map_box(const fh_map *m, int *x, int *y, int *w, int *h);
/* yaw_deg: head yaw; zero_deg: the re-zero yaw (a change clears the holds and the peak); north_up: FH_MAP_NORTH_UP.
 * peak_hold_s 0: no hold. Draws over what is in the box (the caller erases it). */
void fh_map_draw(fh_map *m, fh_canvas *c, const fh_hud_in *in, float yaw_deg, float zero_deg, int north_up,
                 int peak_hold_s, double t_s);

#endif
