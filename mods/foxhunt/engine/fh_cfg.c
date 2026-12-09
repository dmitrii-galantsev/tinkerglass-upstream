// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_cfg.h"

void fh_cfg_defaults(fh_cfg *out) {
    *out = (fh_cfg){ .arrow = FH_ARROW_3D, .minimap = FH_MAP_HEADING_UP, .peak_hold_s = 30, .bars = 1,
                     .target = FH_TARGET_STILL, .environment = FH_ENV_OPEN, .tx_power_mw = 0, .units = FH_UNITS_M,
                     .profile = 1, .expert = 0, .log = 1, .log_raw = 1, .log_cap_gb = 8, .align_ms = 0,
                     .noise_dbm = -95, .horizon = 0 };
}

int fh_cfg_parse(const char *text, fh_cfg *out) { fh_cfg_defaults(out); return 0; }
