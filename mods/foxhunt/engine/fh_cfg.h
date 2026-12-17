// SPDX-License-Identifier: AGPL-3.0-or-later
/* The settings of mod.json `config`, parsed from the config file text (key=value lines). Enum fields hold the index
 * of the option in mod.json's order. */
#ifndef FH_CFG_H
#define FH_CFG_H

enum { FH_ARROW_3D, FH_ARROW_FLAT, FH_ARROW_OFF };
enum { FH_MAP_HEADING_UP, FH_MAP_NORTH_UP, FH_MAP_OFF };
enum { FH_TARGET_STILL, FH_TARGET_MOVING };
enum { FH_ENV_OPEN, FH_ENV_TREES, FH_ENV_INDOOR };
enum { FH_UNITS_M, FH_UNITS_FT };

typedef struct {
    int arrow;          /* FH_ARROW_* (3D) */
    int minimap;        /* FH_MAP_* (Heading up) */
    int peak_hold_s;    /* 0, 5, 30, 60 (30) */
    int bars;           /* 1 */
    int target;         /* FH_TARGET_* (Still) */
    int environment;    /* FH_ENV_* (Open) */
    int tx_power_mw;    /* 0 = unknown ("?"), 25, 200, 400, 800, 1600 (0) */
    int units;          /* FH_UNITS_* (m) */
    int profile;        /* 1..3; Default is 1 (1) */
    int expert;         /* 0 */
    int log;            /* 1 */
    int log_raw;        /* 1 */
    int log_cap_gb;     /* 1..32 (8) */
    int align_ms;       /* -3000..3000, step 5 (40: what the fan sweeps of 2026-12-10 measured) */
    int noise_dbm;      /* -110..-70 (-90) */
    int horizon;        /* 0 */
    int freq_mhz;       /* the last channel taken, 5470..5969; 0 none (0) */
    int width;          /* receive filter, 10 or 20 MHz (10) */
    int headband;       /* radio switches while held: 0 fold-outs, 1 left, 2 right, 3 both headband, 4 time-share (0) */
    int fps;            /* HUD frames a second: 30, 60 (60) */
} fh_cfg;

void fh_cfg_defaults(fh_cfg *out);
int fh_cfg_parse(const char *text, fh_cfg *out);   /* unknown keys ignored, bad values = default; returns the known keys found */

#endif
