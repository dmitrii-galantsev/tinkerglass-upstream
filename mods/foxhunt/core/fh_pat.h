// SPDX-License-Identifier: AGPL-3.0-or-later
/* The four antennas' gain towards every direction in the head frame, as the calibration learned it (or a prior):
 * an equirectangular table, 5 degree cells, dB relative to the mean of the four. gl is the same in linear power. */
#ifndef FH_PAT_H
#define FH_PAT_H
#include <stdlib.h>
#include <string.h>
#include "fh_math.h"

#define FH_ANT 4
#define FH_PAT_AZ 73            /* -180 .. 180 */
#define FH_PAT_EL 37            /* -90 .. 90 */
#define FH_PAT_STEP (5.0 * FH_PI / 180)

typedef struct {
    float g[FH_ANT][FH_PAT_EL][FH_PAT_AZ];      /* dB */
    float gl[FH_ANT][FH_PAT_EL][FH_PAT_AZ];     /* linear */
    float gbar[FH_ANT];                         /* mean linear gain over |el| <= 30 degrees */
    uint8_t mask[FH_PAT_EL][FH_PAT_AZ];         /* 1: the calibration looked there */
} fh_pattern;

static inline void fh_pat_finish(fh_pattern *p) {
    for (int i = 0; i < FH_ANT; i++) {
        double sum = 0; int n = 0;
        for (int ie = 0; ie < FH_PAT_EL; ie++)
            for (int ia = 0; ia < FH_PAT_AZ; ia++) {
                p->gl[i][ie][ia] = (float)fh_m_exp10(p->g[i][ie][ia] / 10);
                if (abs(ie * 5 - 90) <= 30) { sum += p->gl[i][ie][ia]; n++; }
            }
        p->gbar[i] = (float)(sum / n);
    }
}

/* Bilinear lookup of one table in direction v of the head frame */
static inline float fh_pat_lookup(const float t[FH_PAT_EL][FH_PAT_AZ], fh_v3 v) {
    const double fa = (fh_az(v) + FH_PI) / FH_PAT_STEP, fe = (fh_el(v) + FH_PI / 2) / FH_PAT_STEP;
    int ia = (int)fa, ie = (int)fe;
    if (ia > FH_PAT_AZ - 2) ia = FH_PAT_AZ - 2;
    if (ie > FH_PAT_EL - 2) ie = FH_PAT_EL - 2;
    const float wa = (float)(fa - ia), we = (float)(fe - ie);
    return (1 - we) * ((1 - wa) * t[ie][ia] + wa * t[ie][ia + 1]) + we * ((1 - wa) * t[ie + 1][ia] + wa * t[ie + 1][ia + 1]);
}
#endif
