// SPDX-License-Identifier: AGPL-3.0-or-later
/* The hunt HUD: smoothing, peak hold, state derivation, colours and every element, drawn into the tg_ui canvas with
 * the dirty tiles turned into boxes for tg_ui_present_rects. Constants and layout from hud/proto (theme.js, app-plan
 * 4.4). fh_hud is large (the arrow's layers, the map's tables): keep it static. */
#ifndef FH_HUD_H
#define FH_HUD_H
#include <pthread.h>
#include <stdint.h>
#include "tg_ui.h"
#include "fh_raster.h"
#include "fh_dirty.h"
#include "fh_arrow.h"
#include "fh_map.h"
#include "fh_panel.h"
#include "../engine/fh_cfg.h"
#include "../engine/fh_engine.h"
#include "../app/fh_plog.h"

#define FH_SAFE_X0 160
#define FH_SAFE_Y0 90
#define FH_SAFE_X1 1760
#define FH_SAFE_Y1 990
/* DJI's type-1 virtual screen measured about 678x372 at the top-left; the HUD keeps clear of 700x390 in Real View. */
#define FH_RV_AVOID_W 700
#define FH_RV_AVOID_H 390
#define FH_RV_CHAN_X 1324
#define FH_RV_CHAN_Y 176
#define FH_RV_NOTE_Y 236
#define FH_F 2726
#define FH_CAM_F 1080
#define FH_CAM_TILT_DEG 25
#define FH_CAM_Z0 6
#define FH_CAM_CX 960
#define FH_CAM_CY 330
#define FH_RANGE_LO_DBM (-95)
#define FH_RANGE_HI_DBM (-30)
#define FH_HUD_BOXES 64

/* the elements; their pixel boxes never overlap, the stage (arrow, horizon, reticle, hints) is one */
enum { FH_EL_CHAN, FH_EL_STATE, FH_EL_NOTES, FH_EL_STAGE, FH_EL_MSG, FH_EL_DIST, FH_EL_LEVEL, FH_EL_MAP, FH_EL_BARS,
       FH_EL_LVLTXT, FH_EL_LADDER, FH_EL_EXPERT, FH_EL_PANEL, FH_EL_CAL, FH_EL_PLOG, FH_EL_COUNT };
/* the Phase log's parts (fh_screens.h FH_PL_*) follow the hunt's elements in fh_hud.el */
#define FH_EL_ALL (FH_EL_COUNT + 10)

#define FH_EL_RECTS 16
#define FH_EL_TEXTS 12
/* what an element drew last: its pixel boxes (erased exactly before it draws again) and its text boxes */
typedef struct {
    uint32_t key;
    int valid;
    double t_drawn;
    int nrect, ntext;
    tg_ui_box rect[FH_EL_RECTS], text[FH_EL_TEXTS];
} fh_hud_el;

#define FH_ICON_BUF 192

/* Draw time per element, then the text, arrow and map inside them, and the tile diff: sums and maxima in µs, and the
 * frames each ran in, since the caller last cleared it. */
enum { FH_PROF_TEXT = FH_EL_COUNT, FH_PROF_ARROW, FH_PROF_MAP, FH_PROF_DIFF, FH_PROF_MAP_AGE, FH_PROF_N };
typedef struct { uint32_t sum_us[FH_PROF_N], max_us[FH_PROF_N], n[FH_PROF_N]; } fh_hud_prof;

enum { FH_MAPW_IDLE, FH_MAPW_BUSY, FH_MAPW_DONE };
typedef struct {
    int on, quit, state;
    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    fh_hud_in in;
    float yaw, zero;
    int north_up, peak;
    double t;
    uint32_t key, us;
    uint32_t buf[FH_MAP_BOX * FH_MAP_BOX];
} fh_hud_mapw;

typedef struct {
    tg_ui *ui;
    fh_cfg cfg;
    fh_canvas cv;
    fh_dirty frame;
    fh_dirty arrow_prev;                    /* the tiles the arrow wrote last time */
    fh_dirty force, stale;                  /* tiles pushed without comparing them; tiles whose shadow is behind */
    fh_hud_el el[FH_EL_ALL];
    const fh_plog_view *plog;               /* the Phase log is up: what it shows (NULL: the hunt or Learn antennas) */
    fh_arrow arrow;
    fh_map map;
    fh_panel panel;
    uint32_t heat_ramp[256];
    float u_s[3], u_last[3];                /* smoothed and last good target direction, world */
    float ant_s[4], level_s, peak_db, conf_last;
    float colour[2][3], fade;
    int state, prev_state;                  /* the HUD's state (BEHIND, NEAR derived) and the engine's last */
    int behind, on_target, started, full, send_all, screen, panel_was_open, anim_ok;
    int picture;
    float zero_yaw_deg, yaw_deg, pitch_deg, rel_az, rel_el;
    double t_last, t_state, t_target, t_mark, peak_t;
    uint16_t mark_prev;
    uint8_t flash_prev;
    uint32_t frame_no;
    int cur;                                /* the element being drawn */
    int radio_mhz, radio_bw;                /* the radio's hold (analog.status); 0: searching */
    int throttled;                          /* throttled elements redrawn in this frame */
    fh_hud_prof prof;
    fh_hud_mapw mapw;
    uint8_t icon[FH_ICON_BUF * FH_ICON_BUF];
    uint32_t shadow[TG_UI_W * TG_UI_H];     /* what was last presented, to push only tiles that differ */
} fh_hud;

typedef struct { uint32_t draw_us, px; int nboxes; tg_ui_box boxes[FH_HUD_BOXES]; } fh_hud_out;   /* nboxes -1: full */

void fh_hud_init(fh_hud *h, tg_ui *ui, const fh_cfg *c);
void fh_hud_config(fh_hud *h, const fh_cfg *c);                       /* live settings; redraws what they change */
void fh_hud_rezero(fh_hud *h, const float q_now[4]);
/* on: the minimap is drawn on its own thread and shows one draw later; off (the default) stops the thread. */
void fh_hud_async(fh_hud *h, int on);
/* Draws what changed since the last frame and returns the boxes to present (nboxes 0: nothing changed). q_now is
 * (w, x, y, z), head to world, the hub's unit quaternion. */
void fh_hud_frame(fh_hud *h, const fh_hud_in *in, const float q_now[4], double t_s, fh_hud_out *out);
/* The next frame erases and draws everything (after a popup, a cfg change from outside, a lost present). */
void fh_hud_invalidate(fh_hud *h);
/* A world direction (unit, x north-ish forward, y right, z down) against the head q: azimuth right and elevation up,
 * degrees, as the hunt's arrow takes it */
void fh_hud_rel(const float q[4], const float u[3], float *az, float *el);
/* A tg_ui key while the panel is open: the panel's result (FH_PANEL_*), and cfg changes are applied. */
int fh_hud_panel_key(fh_hud *h, int key, int *row);
/* The text boxes drawn now, for layout tests. Returns the count. */
int fh_hud_text_boxes(const fh_hud *h, tg_ui_box *out, int max);
/* Another tg_ui for the same HUD (overlay to full screen): the next frame draws everything. */
void fh_hud_rebind(fh_hud *h, tg_ui *ui);
/* Path icons in hud/proto/icons.js syntax (24 units, NULL-ended, 4 at most) stroked at (x, y), size pixels;
 * buf: FH_ICON_BUF * FH_ICON_BUF bytes of scratch. For the screens beside the hunt. */
void fh_icon_paths(fh_canvas *c, uint8_t *buf, const char *const *strokes, int x, int y, int size, float lw, uint32_t argb);

#endif
