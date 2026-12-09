// SPDX-License-Identifier: AGPL-3.0-or-later
/* The panel OK opens over the hunt (app-plan 2.5): its rows, keys and drawing. */
#ifndef FH_PANEL_H
#define FH_PANEL_H
#include "tg_ui.h"
#include "fh_raster.h"
#include "../engine/fh_cfg.h"
#include "../engine/fh_engine.h"

enum { FH_ROW_LEARN, FH_ROW_WIGGLE, FH_ROW_LAG, FH_ROW_ARROW, FH_ROW_MINIMAP, FH_ROW_TARGET, FH_ROW_LOGGING,
       FH_ROW_CLOSE, FH_PANEL_ROWS };
/* what a key did */
enum { FH_PANEL_NONE, FH_PANEL_CLOSED, FH_PANEL_RUN, FH_PANEL_CHANGED, FH_PANEL_EXIT };

typedef struct { int open, sel; } fh_panel;

void fh_panel_open(fh_panel *p);
/* A tg_ui key while open. FH_PANEL_RUN: *row is the row to run (Learn, Wiggle, Lag); FH_PANEL_CHANGED: cfg was
 * changed (Arrow, Minimap, Target) and *row says which. */
int fh_panel_key(fh_panel *p, fh_cfg *cfg, int key, int *row);
void fh_panel_draw(const fh_panel *p, fh_canvas *c, tg_ui *ui, const fh_cfg *cfg, const fh_hud_in *in);

#endif
