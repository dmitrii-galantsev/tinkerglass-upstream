// SPDX-License-Identifier: AGPL-3.0-or-later
/* The minimap: heat disc from per-pixel lookup tables, ring rim, rings, wedge and markers; hud/proto map.js. */
#ifndef FH_MAP_H
#define FH_MAP_H
#include <stdint.h>
#include "fh_raster.h"
#include "../engine/fh_engine.h"

#define FH_MAP_BOX 280                      /* 2 x rim radius at k = 1 */
#define FH_MAP_BINS 72
#define FH_MAP_CELLS 24

typedef struct {
    float k;
    int cx, cy;
    uint16_t ang[FH_MAP_BOX * FH_MAP_BOX];  /* angle from up, FH_ANG_TURN units, per pixel of the box */
    uint16_t cell[FH_MAP_BOX * FH_MAP_BOX]; /* radial cell in 1/256, 0xffff outside the disc */
    float heat_hold[FH_MAP_BINS * FH_MAP_CELLS], ring_hold[FH_MAP_BINS];
    double t_last;
} fh_map;

void fh_map_init(fh_map *m, float k);
/* yaw_deg: head yaw; zero_deg: the re-zero yaw; north_up: FH_MAP_NORTH_UP. peak_hold_s 0: no hold. */
void fh_map_draw(fh_map *m, fh_canvas *c, const fh_hud_in *in, float yaw_deg, float zero_deg, int north_up,
                 int peak_hold_s, double t_s);

#endif
