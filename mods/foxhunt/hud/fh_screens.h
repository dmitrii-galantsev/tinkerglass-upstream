// SPDX-License-Identifier: AGPL-3.0-or-later
/* Full screens other than the hunt: Learn antennas (aim, turns, coverage ring, scores); hud/proto screens.js CAL. */
#ifndef FH_SCREENS_H
#define FH_SCREENS_H
#include "tg_ui.h"
#include "fh_raster.h"
#include "../engine/fh_engine.h"

#define FH_CAL_CX 960
#define FH_CAL_CY 520
#define FH_CAL_SECTORS 24

/* Draws the calibration screen from in->cal; the caller has cleared what changed. Marks what it drew. */
void fh_screens_cal(fh_canvas *c, tg_ui *ui, const fh_hud_in *in, double t_s);

#endif
