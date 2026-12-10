// SPDX-License-Identifier: AGPL-3.0-or-later
/* Real orthonormal spherical harmonics up to degree FH_SH_L, polar axis z. Index j = l*l + l + m (m from -l to l). */
#ifndef FH_SH_H
#define FH_SH_H
#include "fh_math.h"

#define FH_SH_L 4
#define FH_SH_N ((FH_SH_L + 1) * (FH_SH_L + 1))

static inline void fh_sh_eval(fh_v3 v, double y[FH_SH_N]) {
    const double c = v.z, s = sqrt(fmax(0, 1 - c * c)), phi = fh_m_atan2(v.y, v.x);
    double p[FH_SH_L + 1][FH_SH_L + 1];
    p[0][0] = 1;
    for (int m = 1; m <= FH_SH_L; m++) p[m][m] = -(2 * m - 1) * s * p[m - 1][m - 1];
    for (int m = 0; m < FH_SH_L; m++) p[m + 1][m] = (2 * m + 1) * c * p[m][m];
    for (int m = 0; m <= FH_SH_L; m++)
        for (int l = m + 2; l <= FH_SH_L; l++) p[l][m] = ((2 * l - 1) * c * p[l - 1][m] - (l + m - 1) * p[l - 2][m]) / (l - m);
    for (int l = 0; l <= FH_SH_L; l++)
        for (int m = 0; m <= l; m++) {
            double f = 1;                           /* (l-m)! / (l+m)! */
            for (int k = l - m + 1; k <= l + m; k++) f /= k;
            const double k0 = sqrt((2 * l + 1) / (4 * FH_PI) * f);
            if (m == 0) y[l * l + l] = k0 * p[l][0];
            else {
                y[l * l + l + m] = sqrt(2.0) * k0 * fh_m_cos(m * phi) * p[l][m];
                y[l * l + l - m] = sqrt(2.0) * k0 * fh_m_sin(m * phi) * p[l][m];
            }
        }
}
#endif
