// SPDX-License-Identifier: AGPL-3.0-or-later
/* Full screens other than the hunt: Learn antennas (steps, coverage ring, result). */
#ifndef FH_SCREENS_H
#define FH_SCREENS_H
#include "tg_ui.h"
#include "fh_raster.h"
#include "../engine/fh_engine.h"
#include "../app/fh_plog.h"

#define FH_CAL_CX 960
#define FH_CAL_CY 520
#define FH_CAL_SECTORS 24

/* Draws the Learn antennas screen from in->cal (the three phases: ready, turning, result), inside these boxes: the
 * steps (168, 100, 468, 500); the chip (1344, 106, 400, 56); the coverage ring with the head icon, the beacon and the
 * forward line (636, 176, 648, 668); the turn chevrons or the tick (580, 460, 70, 120) and (1270, 460, 120, 120); the
 * numbers (1496, 372, 248, 240); the rate bar (660, 850, 600, 24); what to do now and what comes next
 * (260, 886, 1400, 104). The caller has cleared what changed. Marks what it drew. */
void fh_screens_cal(fh_canvas *c, tg_ui *ui, const fh_hud_in *in, double t_s);
/* The screen's words, for the report: the line that says what to do now, the step in hand (0 the drone, 1 face it,
 * 2.. the turns, 9 done, -1 failed), and the words of a grade, a hint and a failure. */
const char *fh_cal_now_text(const fh_hud_in *in);
void fh_cal_next_text(const fh_hud_in *in, char *next, int n);
int fh_cal_step(const fh_hud_in *in);
const char *fh_cal_grade_word(int grade);
const char *fh_cal_hint_text(int hint);
const char *fh_cal_why_word(int why);
const char *fh_cal_why_fix(int why);
/* Radius of an elevation on the Full ring: up 70..140 for 90..12, level 140..250 for 12..-12, down 250..320 below. */
float fh_cal_el_to_r(float el_deg);
/* The hunt's state as Home and tg ui word it ("Searching", "Turn", "Fix", ..., "No radio log", "Radio log full"). */
const char *fh_state_word(const fh_hud_in *in);
/* What the user can do about a radio log that is full ("Restart goggles") or stopped; NULL otherwise. */
const char *fh_src_fix(const fh_hud_in *in);

/* Phase log (app/fh_plog.h), in parts that redraw on their own: each stays inside its box (fh_screens_plog_box), and
 * fh_screens_plog_key hashes what it shows, so the caller redraws a part only when that changes. */
enum { FH_PL_TITLE, FH_PL_CHIP, FH_PL_FACTS, FH_PL_MAP, FH_PL_ROW, FH_PL_DIALS, FH_PL_YAW, FH_PL_PITCH, FH_PL_ROLL, FH_PL_KEYS,
       FH_PL_PARTS };
void fh_screens_plog(fh_canvas *c, tg_ui *ui, const fh_plog_view *v, int part, double t_s);
void fh_screens_plog_box(int part, tg_ui_box *b);
uint32_t fh_screens_plog_key(const fh_plog_view *v, int part, double t_s);
/* the big line (the state) and the line under it (what to do) */
void fh_screens_plog_lines(const fh_plog_view *v, char *now, int nn, char *hint, int nh);

/* Layout tests: every text drawn from now on, with its box (out NULL: off) */
typedef struct { tg_ui_box box; int font; char s[128]; } fh_screens_text;
void fh_screens_text_log(fh_screens_text *out, int max, int *n);

#endif
