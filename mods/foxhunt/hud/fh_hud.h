// SPDX-License-Identifier: AGPL-3.0-or-later
/* The hunt HUD: smoothing, peak hold, state derivation, colours and every element, drawn into the tg_ui canvas with
 * the dirty tiles turned into boxes for tg_ui_present_rects. Constants and layout from hud/proto (theme.js, app-plan
 * 4.4). fh_hud is large (the arrow's layers, the map's tables): keep it static. */
#ifndef FH_HUD_H
#define FH_HUD_H
#include <stdint.h>
#include "tg_ui.h"
#include "fh_raster.h"
#include "fh_dirty.h"
#include "fh_arrow.h"
#include "fh_map.h"
#include "fh_panel.h"
#include "../engine/fh_cfg.h"
#include "../engine/fh_engine.h"

#define FH_SAFE_X0 160
#define FH_SAFE_Y0 90
#define FH_SAFE_X1 1760
#define FH_SAFE_Y1 990
#define FH_F 2726
#define FH_CAM_F 1080
#define FH_CAM_TILT_DEG 25
#define FH_CAM_Z0 6
#define FH_CAM_CX 960
#define FH_CAM_CY 330
#define FH_RANGE_LO_DBM (-95)
#define FH_RANGE_HI_DBM (-30)
#define FH_HUD_BOXES 64

/* the elements; fixed ones do not overlap, the stage (y 150 to 600) is one */
enum { FH_EL_CHAN, FH_EL_STATE, FH_EL_STAGE, FH_EL_DIST, FH_EL_LEVEL, FH_EL_MAP, FH_EL_BARS, FH_EL_LADDER,
       FH_EL_MARK, FH_EL_PANEL, FH_EL_CAL, FH_EL_COUNT };

typedef struct { uint32_t key; fh_dirty last; double t_drawn; } fh_hud_el;

typedef struct {
    tg_ui *ui;
    fh_cfg cfg;
    fh_canvas cv;
    fh_dirty frame;
    fh_hud_el el[FH_EL_COUNT];
    fh_arrow arrow;
    fh_map map;
    fh_panel panel;
    uint32_t heat_ramp[256];
    float u_s[3], u_last[3];                /* smoothed and last good target direction, world */
    float ant_s[4], level_s, peak_db, peak_t;
    float colour[2][3], fade;
    int state, prev_state;
    float zero_yaw_deg;
    double t_last, t_state, t_target;
    uint32_t frame_no;
} fh_hud;

typedef struct { uint32_t draw_us, px; int nboxes; tg_ui_box boxes[FH_HUD_BOXES]; } fh_hud_out;   /* nboxes -1: full */

void fh_hud_init(fh_hud *h, tg_ui *ui, const fh_cfg *c);
void fh_hud_config(fh_hud *h, const fh_cfg *c);
void fh_hud_rezero(fh_hud *h, const float q_now[4]);
void fh_hud_frame(fh_hud *h, const fh_hud_in *in, const float q_now[4], double t_s, fh_hud_out *out);

#endif
