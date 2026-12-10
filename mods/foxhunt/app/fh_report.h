// SPDX-License-Identifier: AGPL-3.0-or-later
/* Fox Hunt for tg ui (tg_ui_report_*, docs/mods.md "Driving the UI"): every screen it draws, its rows and
 * values, and the hunt's live numbers, so a host drives it by meaning instead of a screenshot. */
#ifndef FH_REPORT_H
#define FH_REPORT_H
#include <stdint.h>
#include "tg_ui.h"
#include "../engine/fh_cfg.h"
#include "../engine/fh_engine.h"
#include "../hud/fh_hud.h"
#include "fh_flow.h"
#include "fh_plog.h"

/* Reports the screen that is up (from `f`, `h` and `in`: PICK, TAKE, the note, the panel, Learn antennas, the
 * hunt; the Phase log when `pl` is given, with what it shows in `pv`), once a frame; it does nothing while no host
 * asks. `fps` is what the app draws at. */
void fh_report(tg_ui *ui, fh_flow *f, const fh_hud *h, const fh_hud_in *in, const fh_cfg *c, int fps, const fh_plog *pl,
               const fh_plog_view *pv);

#endif
