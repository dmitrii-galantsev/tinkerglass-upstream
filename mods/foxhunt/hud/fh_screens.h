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

/* in->cal.verdict: 0 still turning, 1 pass, 2 usable, -1 failed (design 3.1, step 5) */
enum { FH_CAL_FAILED = -1, FH_CAL_TURNING = 0, FH_CAL_PASS = 1, FH_CAL_USABLE = 2 };

/* Draws the calibration screen from in->cal, inside these boxes: the state chip (1344, 106, 400, 56); the coverage ring
 * with the head icon, the beacon and the forward line (636, 176, 648, 668); the turn chevrons (580, 480, 70, 80) or
 * (1270, 480, 110, 80); the band rows and the scores (1496, 372, 248, 530); the rate bar and its number
 * (660, 896, 700, 32). The channel chip is the HUD's. The caller has cleared what changed. Marks what it drew. */
void fh_screens_cal(fh_canvas *c, tg_ui *ui, const fh_hud_in *in, double t_s);
/* Radius of an elevation on the ring: up 70..140 for 90..15, level 140..250 for 15..-15, down 250..320 below. */
float fh_cal_el_to_r(float el_deg);
/* The hunt's state as Home and tg ui word it ("Searching", "Turn", "Fix", ..., "No radio log"). */
const char *fh_state_word(const fh_hud_in *in);

#endif
