// SPDX-License-Identifier: AGPL-3.0-or-later
/* The 3D arrow (mesh, basis, projection, culling, shading, rim, halo) and the flat ring arrow; hud/proto arrow.js. */
#ifndef FH_ARROW_H
#define FH_ARROW_H
#include <stdint.h>
#include "fh_raster.h"

#define FH_ARROW_BOX_X 700
#define FH_ARROW_BOX_Y 150
#define FH_ARROW_BOX_W 520
#define FH_ARROW_BOX_H 360
#define FH_ARROW_VERTS 14

enum { FH_ARROW_SOLID, FH_ARROW_OUTLINE, FH_ARROW_DASHED, FH_ARROW_FLAT_RING };
enum { FH_COL_CYAN, FH_COL_GREEN, FH_COL_AMBER, FH_COL_GREY };

typedef struct {
    float q_head[4];        /* head to world, now */
    float u[3];             /* target direction, world frame, smoothed */
    float conf;             /* 0..100 */
    int style;              /* FH_ARROW_* */
    float colour[2][3];     /* body and rim, eased by the HUD */
    float size;             /* 1.3 times the on-target pulse */
    float bob_px;
    float fade;             /* 0..1 */
    int halo;               /* 0 off, 1 on, 2 doubled (target entry) */
} fh_arrow_in;

typedef struct {
    uint8_t body[FH_ARROW_BOX_W * FH_ARROW_BOX_H], rim[FH_ARROW_BOX_W * FH_ARROW_BOX_H];
} fh_arrow;

void fh_arrow_init(fh_arrow *a);
/* Draws inside (FH_ARROW_BOX_X, FH_ARROW_BOX_Y, FH_ARROW_BOX_W, FH_ARROW_BOX_H); marks what it drew. */
void fh_arrow_draw(fh_arrow *a, fh_canvas *c, const fh_arrow_in *in);
/* The mesh's vertices in screen pixels (tests). Returns the number of front-facing faces. */
int fh_arrow_project(const fh_arrow_in *in, float xy[FH_ARROW_VERTS][2]);

#endif
