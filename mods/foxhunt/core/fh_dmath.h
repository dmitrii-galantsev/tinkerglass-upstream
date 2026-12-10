// SPDX-License-Identifier: AGPL-3.0-or-later
/* exp, log, sin, cos and atan for the engine, from + - * / sqrt and exact bit operations only. libm's versions differ
 * in the last bit between the goggles' Android 9 (FreeBSD msun) and glibc, and the estimator carries that into EST, so a
 * replay on a PC differed from the live session. Built without contraction (mod.json), these round alike everywhere.
 * Within a few ulp; the arguments the engine passes are finite. */
#ifndef FH_DMATH_H
#define FH_DMATH_H
#include <math.h>
#include <stdint.h>
#include <string.h>

#define FH_DM_LN2_HI 6.93147180369123816490e-01     /* low bits zero: k * FH_DM_LN2_HI is exact */
#define FH_DM_LN2_LO 1.90821492927058770002e-10
#define FH_DM_PIO2_1 1.57079632673412561417e+00
#define FH_DM_PIO2_2 6.07710050630396597660e-11
#define FH_DM_PIO2_3 2.02226624871116645580e-21
#define FH_DM_PI 3.14159265358979311600e+00
#define FH_DM_PIO2 1.57079632679489655800e+00

static inline int fh_dm_round(double t) {                    /* nearest integer, ties up; |t| < 2^31 */
    int k = (int)(t + 0.5);
    if (k > t + 0.5) k--;
    return k;
}

static inline double fh_dm_scale2(double x, int k) {        /* x * 2^k for x in [0.5, 2] and a normal result */
    if (k < -1020 || k > 1020) return ldexp(x, k);
    uint64_t u = (uint64_t)(k + 1023) << 52;
    double s;
    memcpy(&s, &u, sizeof s);
    return x * s;
}

static inline double fh_m_exp(double x) {
    if (x < -745.2) return 0;
    if (x > 709.7) return HUGE_VAL;
    const int ki = fh_dm_round(x * 1.44269504088896338700);
    const double k = ki;
    const double r = (x - k * FH_DM_LN2_HI) - k * FH_DM_LN2_LO;
    double p = 1.0 / 6227020800;
    p = p * r + 1.0 / 479001600; p = p * r + 1.0 / 39916800; p = p * r + 1.0 / 3628800; p = p * r + 1.0 / 362880;
    p = p * r + 1.0 / 40320; p = p * r + 1.0 / 5040; p = p * r + 1.0 / 720; p = p * r + 1.0 / 120;
    p = p * r + 1.0 / 24; p = p * r + 1.0 / 6; p = p * r + 0.5; p = p * r + 1; p = p * r + 1;
    return fh_dm_scale2(p, ki);
}

static inline double fh_m_log(double x) {
    if (!(x > 0)) return x == 0 ? -HUGE_VAL : NAN;
    if (x == HUGE_VAL) return x;
    int e = 0;
    if (x < 0x1p-1000) { x *= 0x1p100; e = -100; }
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    e += (int)(u >> 52) - 1022;
    u = (u & 0x000fffffffffffffull) | 0x3fe0000000000000ull;
    double m;
    memcpy(&m, &u, sizeof m);
    if (m < 0.70710678118654752440) { m *= 2; e--; }
    const double s = (m - 1) / (m + 1), z = s * s;
    double p = 1.0 / 21;
    p = p * z + 1.0 / 19; p = p * z + 1.0 / 17; p = p * z + 1.0 / 15;
    p = p * z + 1.0 / 13; p = p * z + 1.0 / 11; p = p * z + 1.0 / 9; p = p * z + 1.0 / 7; p = p * z + 1.0 / 5;
    p = p * z + 1.0 / 3; p = p * z + 1;
    return e * FH_DM_LN2_HI + (e * FH_DM_LN2_LO + 2 * s * p);
}

/* The same arithmetic as fh_m_log and fh_m_exp, without their guards: for a normal positive x, and for |x| <= 700.
 * Without branches, independent calls interleave on an in-order core (the guards end the basic block); the caller
 * checks the range (FH_DM_LOG_OK, FH_DM_EXP_OK) and falls back to the guarded versions. */
#define FH_DM_LOG_OK(x) ((x) > 1e-290 && (x) < 1e300)
#define FH_DM_EXP_OK(x) ((x) >= -700 && (x) <= 700)
static inline double fh_dm_log_nb(double x) {
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    int e = (int)(u >> 52) - 1022;
    u = (u & 0x000fffffffffffffull) | 0x3fe0000000000000ull;
    double m;
    memcpy(&m, &u, sizeof m);
    if (m < 0.70710678118654752440) { m *= 2; e--; }
    const double s = (m - 1) / (m + 1), z = s * s;
    double p = 1.0 / 21;
    p = p * z + 1.0 / 19; p = p * z + 1.0 / 17; p = p * z + 1.0 / 15;
    p = p * z + 1.0 / 13; p = p * z + 1.0 / 11; p = p * z + 1.0 / 9; p = p * z + 1.0 / 7; p = p * z + 1.0 / 5;
    p = p * z + 1.0 / 3; p = p * z + 1;
    return e * FH_DM_LN2_HI + (e * FH_DM_LN2_LO + 2 * s * p);
}
static inline double fh_dm_exp_nb(double x) {
    const int ki = fh_dm_round(x * 1.44269504088896338700);
    const double k = ki;
    const double r = (x - k * FH_DM_LN2_HI) - k * FH_DM_LN2_LO;
    double p = 1.0 / 6227020800;
    p = p * r + 1.0 / 479001600; p = p * r + 1.0 / 39916800; p = p * r + 1.0 / 3628800; p = p * r + 1.0 / 362880;
    p = p * r + 1.0 / 40320; p = p * r + 1.0 / 5040; p = p * r + 1.0 / 720; p = p * r + 1.0 / 120;
    p = p * r + 1.0 / 24; p = p * r + 1.0 / 6; p = p * r + 0.5; p = p * r + 1; p = p * r + 1;
    const uint64_t u = (uint64_t)(ki + 1023) << 52;
    double sc;
    memcpy(&sc, &u, sizeof sc);
    return p * sc;
}

static inline double fh_m_log10(double x) { return fh_m_log(x) * 0.43429448190325182765; }
static inline double fh_m_exp10(double x) { return fh_m_exp(x * 2.30258509299404568402); }

static inline double fh_dm_sin(double r) {
    const double z = r * r;
    double p = -1.0 / 121645100408832000;
    p = p * z + 1.0 / 355687428096000; p = p * z - 1.0 / 1307674368000; p = p * z + 1.0 / 6227020800;
    p = p * z - 1.0 / 39916800; p = p * z + 1.0 / 362880; p = p * z - 1.0 / 5040; p = p * z + 1.0 / 120;
    p = p * z - 1.0 / 6;
    return r + r * z * p;
}
static inline double fh_dm_cos(double r) {
    const double z = r * r;
    double p = 1.0 / 2432902008176640000;
    p = p * z - 1.0 / 6402373705728000; p = p * z + 1.0 / 20922789888000; p = p * z - 1.0 / 87178291200;
    p = p * z + 1.0 / 479001600; p = p * z - 1.0 / 3628800; p = p * z + 1.0 / 40320; p = p * z - 1.0 / 720;
    p = p * z + 1.0 / 24; p = p * z - 0.5;
    return 1 + z * p;
}
static inline void fh_m_sincos(double x, double *s, double *c) {
    const int ki = fh_dm_round(x * 0.63661977236758134308);
    const double k = ki;
    const double r = ((x - k * FH_DM_PIO2_1) - k * FH_DM_PIO2_2) - k * FH_DM_PIO2_3;
    const double a = fh_dm_sin(r), b = fh_dm_cos(r);
    switch (ki & 3) {
    case 0: *s = a; *c = b; break;
    case 1: *s = b; *c = -a; break;
    case 2: *s = -a; *c = -b; break;
    default: *s = -b; *c = a; break;
    }
}
static inline double fh_m_sin(double x) { double s, c; fh_m_sincos(x, &s, &c); return s; }
static inline double fh_m_cos(double x) { double s, c; fh_m_sincos(x, &s, &c); return c; }

static inline double fh_m_atan(double x) {
    const int neg = x < 0, inv = fabs(x) > 1;
    double a = fabs(x), off = 0;
    if (inv) a = 1 / a;
    if (a > 0.26794919243112270) {
        a = (a * 1.73205080756887719318 - 1) / (a + 1.73205080756887719318);
        off = 0.52359877559829881566;
    }
    const double z = a * a;
    double p = -1.0 / 31;
    p = p * z + 1.0 / 29; p = p * z - 1.0 / 27; p = p * z + 1.0 / 25; p = p * z - 1.0 / 23; p = p * z + 1.0 / 21;
    p = p * z - 1.0 / 19; p = p * z + 1.0 / 17; p = p * z - 1.0 / 15; p = p * z + 1.0 / 13; p = p * z - 1.0 / 11;
    p = p * z + 1.0 / 9; p = p * z - 1.0 / 7; p = p * z + 1.0 / 5; p = p * z - 1.0 / 3; p = p * z + 1;
    double r = off + a * p;
    if (inv) r = FH_DM_PIO2 - r;
    return neg ? -r : r;
}
static inline double fh_m_atan2(double y, double x) {
    if (x > 0) return fh_m_atan(y / x);
    if (x < 0) return signbit(y) ? fh_m_atan(y / x) - FH_DM_PI : fh_m_atan(y / x) + FH_DM_PI;
    return y > 0 ? FH_DM_PIO2 : y < 0 ? -FH_DM_PIO2 : 0;
}
static inline double fh_m_acos(double x) { return fh_m_atan2(sqrt((1 - x) * (1 + x)), x); }

#endif
