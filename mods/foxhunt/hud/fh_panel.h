// SPDX-License-Identifier: AGPL-3.0-or-later
/* The panel OK opens over the hunt (app-plan 2.5): its rows, keys and drawing. */
#ifndef FH_PANEL_H
#define FH_PANEL_H
#include "tg_ui.h"
#include "fh_raster.h"
#include "../engine/fh_cfg.h"
#include "../engine/fh_engine.h"

enum { FH_ROW_CHANNEL, FH_ROW_WIDTH, FH_ROW_LEARN, FH_ROW_PLOG, FH_ROW_LAG, FH_ROW_ARROW, FH_ROW_MINIMAP, FH_ROW_TARGET, FH_ROW_LOGGING,
       FH_ROW_VIEW, FH_ROW_ANALOG, FH_ROW_CLOSE, FH_PANEL_ROWS };
/* what a key did */
enum { FH_PANEL_NONE, FH_PANEL_CLOSED, FH_PANEL_RUN, FH_PANEL_CHANGED, FH_PANEL_EXIT };

#define FH_PANEL_BX 560
#define FH_PANEL_BY 180
#define FH_PANEL_BW 800
#define FH_PANEL_BH 780

enum { FH_VIEW_OFF, FH_VIEW_START, FH_VIEW_ON, FH_VIEW_FAILED };
typedef struct { int open, sel, analog, view; char plog[24]; } fh_panel;
const char *fh_view_label(int view);

void fh_panel_open(fh_panel *p);
/* A tg_ui key while open. FH_PANEL_RUN: *row is the row to run (Channel, Learn, Phase log, Lag) and the panel has closed;
 * FH_PANEL_CHANGED: cfg was changed (Width, Arrow, Minimap, Target, Logging) and *row says which; FH_PANEL_CLOSED: Back or
 * the Close row; FH_PANEL_EXIT: the EXIT key. Anything else is FH_PANEL_NONE. */
int fh_panel_key(fh_panel *p, fh_cfg *cfg, int key, int *row);
/* Draws the whole card (opaque, FH_PANEL_BX..) and marks it dirty. */
void fh_panel_draw(const fh_panel *p, fh_canvas *c, tg_ui *ui, const fh_cfg *cfg, const fh_hud_in *in);
/* The Learn antennas row's value: "None", or the mode and grade of the calibration in use ("Quick, Rough"). */
void fh_panel_cal_text(const fh_hud_in *in, char *out, size_t n);

#endif
