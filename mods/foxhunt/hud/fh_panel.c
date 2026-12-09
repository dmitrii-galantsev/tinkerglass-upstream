// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_panel.h"

void fh_panel_open(fh_panel *p) {}
int fh_panel_key(fh_panel *p, fh_cfg *cfg, int key, int *row) { return FH_PANEL_NONE; }
void fh_panel_draw(const fh_panel *p, fh_canvas *c, tg_ui *ui, const fh_cfg *cfg, const fh_hud_in *in) {}
