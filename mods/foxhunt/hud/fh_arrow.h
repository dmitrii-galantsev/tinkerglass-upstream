// SPDX-License-Identifier: AGPL-3.0-or-later
/* The 3D arrow (mesh, basis, projection, culling, shading, rim, halo) and the flat ring arrow; hud/proto arrow.js. */
#ifndef FH_ARROW_H
#define FH_ARROW_H
#include <stdint.h>
#include "fh_raster.h"
#include "tg_ui.h"

#define FH_ARROW_BOX_X 700
#define FH_ARROW_BOX_Y 150
#define FH_ARROW_BOX_W 520
#define FH_ARROW_BOX_H 360
#define FH_ARROW_VERTS 14
#define FH_ARROW_FACES 9

/* SOLID: halo, shaded body, rim. OUTLINE: the rim alone, 3.5 px (conf under 20, TURN). DASHED: OUTLINE in dashes
 * (LOST; the ambiguous second arrow, drawn first with size times 0.8 and fade 0.7). FLAT_RING: the outline in the
 * screen plane at (960, 330), turned to the target's azimuth relative to the head; filled when conf is 20 or more,
 * else a dashed outline (NOCAL). */
enum { FH_ARROW_SOLID, FH_ARROW_OUTLINE, FH_ARROW_DASHED, FH_ARROW_FLAT_RING };
enum { FH_COL_CYAN, FH_COL_GREEN, FH_COL_AMBER, FH_COL_GREY };

/* The halo's reach in pixels (0: no halo). The rim is two layers (app-plan 4.2): colour with its glow, and the 1.3 px
 * white core (FH_ARROW_RIM_PASSES 1 drops the core). FH_ARROW_SWAY 0: no sway (below 30 Hz). */
#define FH_ARROW_HALO_PX 32
#define FH_ARROW_RIM_PASSES 2
#define FH_ARROW_SWAY 1

typedef struct {
    float q_head[4];        /* head to world, now (w, x, y, z) */
    float u[3];             /* target direction, world frame, smoothed (and swayed: fh_arrow_sway) */
    float conf;             /* 0..100 */
    int style;              /* FH_ARROW_* */
    float colour[2][3];     /* body and rim, eased by the HUD (fh_arrow_palette gives the targets) */
    float size;             /* 1.3 times the on-target pulse */
    float bob_px;
    float fade;             /* 0..1, scales every alpha */
    int halo;               /* 0 off, 1 on, 2 doubled (target entry) */
} fh_arrow_in;

/* Scratch layers over the arrow's box: the nearest visible face per pixel, the rim's colour and its white core. */
typedef struct {
    uint8_t face[FH_ARROW_BOX_W * FH_ARROW_BOX_H], rim[FH_ARROW_BOX_W * FH_ARROW_BOX_H],
        core[FH_ARROW_BOX_W * FH_ARROW_BOX_H], halo[FH_ARROW_BOX_W * FH_ARROW_BOX_H];
    int16_t ext[4][FH_ARROW_BOX_H][2];
    /* the halo at half resolution (a sample per 2 x 2 pixels, a border of one), and its rows' written columns */
    uint8_t halo2[(FH_ARROW_BOX_H / 2 + 2) * (FH_ARROW_BOX_W / 2 + 2)];
    int16_t ext2[FH_ARROW_BOX_H / 2 + 2][2];
    tg_ui_box drawn;                        /* what the draws since the caller zeroed it covered (w 0: nothing) */
    fh_dirty tiles;                         /* the tiles holding the pixels those draws wrote (the caller clears it with drawn) */      /* per layer (face, rim, core, halo) and row: the columns written, end exclusive */
} fh_arrow;

void fh_arrow_init(fh_arrow *a);
/* Draws inside (FH_ARROW_BOX_X, FH_ARROW_BOX_Y, FH_ARROW_BOX_W, FH_ARROW_BOX_H), shrinking a steep arrow about the
 * anchor until it fits; marks what it drew. */
void fh_arrow_draw(fh_arrow *a, fh_canvas *c, const fh_arrow_in *in);
/* The mesh's vertices in screen pixels as drawn (tests). Returns the number of front-facing faces. */
int fh_arrow_project(const fh_arrow_in *in, float xy[FH_ARROW_VERTS][2]);
/* Body and rim colour of an FH_COL_* (0..255). */
void fh_arrow_palette(int col, float out[2][3]);
/* The sway: the world azimuth of u moved by sigma (clamped to 60 degrees) times sin(2 pi 0.5 t). */
void fh_arrow_sway(const float u[3], float sigma_deg, double t_s, float out[3]);

#endif
