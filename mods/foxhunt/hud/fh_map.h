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
#define FH_MAP_BG 0xff03060bu

#define FH_MAP_RMAX ((FH_MAP_BOX / 2 + 1) * FH_Q4)
typedef struct {
    uint32_t ring, edge;
    int16_t radial_q8;
    uint8_t zone, fade;
} fh_map_r;

typedef struct {
    float k;                                /* 0.5..1 (the box is sized for 1) */
    int cx, cy;
    tg_ui *ui;                              /* set by the caller for the ring labels; NULL: none */
    uint16_t bin_q8[FH_MAP_BOX * FH_MAP_BOX];
    uint16_t radius_q4[FH_MAP_BOX * FH_MAP_BOX];
    uint32_t unlit[FH_MAP_BOX * FH_MAP_BOX];
    float heat_hold[FH_MAP_BINS * FH_MAP_CELLS], ring_hold[FH_MAP_BINS];   /* ring_hold < 0: never seen */
    double t_last, t_lost;
    float zero_last, lost_conf;
    int mhz, phase;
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
