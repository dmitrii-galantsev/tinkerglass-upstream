// SPDX-License-Identifier: AGPL-3.0-or-later
/* Distance from the received level, honestly: free space plus an exponent, an assumed transmit power that a range
 * reference replaces, and an interval from the errors that add (design section 2.6). Levels are z units: dBm at the
 * port of an antenna of the mean gain. */
#ifndef FH_RANGE_H
#define FH_RANGE_H
#include "fh_math.h"

typedef struct {
    double ptx_dbm;                 /* conducted power plus transmit antenna gain; 14 dBm = a 25 mW VTX */
    double sigma_ptx_db;            /* 6 unknown, 2 picked, 0 after a range reference */
    double n;                       /* path loss exponent: 2.0 open, 2.7 trees, 3.3 indoors */
    double sigma_shadow_db, sigma_n;
    double ref_d_m, ref_level;      /* a range reference: the level read at that distance (ref_d_m 0: none) */
    double f_ghz;
} fh_range_cfg;

typedef struct { double d_m, factor; int honest; int band; } fh_range;     /* band: 0 very near, 1 near, 2 mid, 3 far */

static inline fh_range_cfg fh_range_default(void) {
    fh_range_cfg c = { 14, 6, 2.0, 4, 0.3, 0, 0, 5.8 };
    return c;
}

static inline fh_range fh_range_of(const fh_range_cfg *c, double level_z, double clipped_low_gain) {
    fh_range r;
    double x, var;
    const double nn = c->n;
    if (c->ref_d_m > 0) {
        x = fh_m_log10(c->ref_d_m) + (c->ref_level - level_z) / (10 * nn);
        var = 2.0 * 2.0 + 3.0 * 3.0 + c->sigma_shadow_db * c->sigma_shadow_db;
    } else {
        const double fspl1m = 20 * fh_m_log10(4 * FH_PI / (0.2998 / c->f_ghz));
        x = (c->ptx_dbm - fspl1m - level_z) / (10 * nn);
        var = c->sigma_ptx_db * c->sigma_ptx_db + c->sigma_shadow_db * c->sigma_shadow_db + 3 * 3;
    }
    const double sx = sqrt(var) / (10 * nn);
    r.d_m = fh_m_exp10(x); r.factor = fh_m_exp10(sx);
    r.honest = r.factor <= 3;
    r.band = clipped_low_gain ? 0 : r.d_m < 30 ? 1 : r.d_m < 300 ? 2 : 3;
    return r;
}
#endif
