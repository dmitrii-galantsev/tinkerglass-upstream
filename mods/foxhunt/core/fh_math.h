// SPDX-License-Identifier: AGPL-3.0-or-later
/* Small vector and rotation helpers, in the head tracker's frames (tg_hub.h). Head frame: x forward, y right, z down.
 * World frame: the same axes, gravity aligned, yaw zero where the tracker started (it drifts). Yaw is positive turning
 * right, pitch positive looking up, roll positive with the right ear down: R = Rz(yaw) Ry(pitch) Rx(roll), head to world. */
#ifndef FH_MATH_H
#define FH_MATH_H
#include <math.h>
#include <stdint.h>
#include "fh_dmath.h"

#define FH_PI 3.14159265358979323846

typedef struct { double x, y, z; } fh_v3;
typedef struct { double m[9]; } fh_r3;      /* row major, body to world */

static inline fh_v3 fh_v(double x, double y, double z) { fh_v3 v = { x, y, z }; return v; }
static inline double fh_dot(fh_v3 a, fh_v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline fh_v3 fh_add(fh_v3 a, fh_v3 b) { return fh_v(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline fh_v3 fh_scale(fh_v3 a, double s) { return fh_v(a.x * s, a.y * s, a.z * s); }
static inline double fh_norm(fh_v3 a) { return sqrt(fh_dot(a, a)); }
static inline fh_v3 fh_unit(fh_v3 a) { const double n = fh_norm(a); return n > 0 ? fh_scale(a, 1 / n) : fh_v(1, 0, 0); }

static inline fh_v3 fh_rot(const fh_r3 *r, fh_v3 v) {
    return fh_v(r->m[0] * v.x + r->m[1] * v.y + r->m[2] * v.z,
                r->m[3] * v.x + r->m[4] * v.y + r->m[5] * v.z,
                r->m[6] * v.x + r->m[7] * v.y + r->m[8] * v.z);
}
static inline fh_v3 fh_unrot(const fh_r3 *r, fh_v3 v) {       /* world to body */
    return fh_v(r->m[0] * v.x + r->m[3] * v.y + r->m[6] * v.z,
                r->m[1] * v.x + r->m[4] * v.y + r->m[7] * v.z,
                r->m[2] * v.x + r->m[5] * v.y + r->m[8] * v.z);
}
static inline fh_r3 fh_ypr(double yaw, double pitch, double roll) {
    const double cy = fh_m_cos(yaw), sy = fh_m_sin(yaw), cp = fh_m_cos(pitch), sp = fh_m_sin(pitch), cr = fh_m_cos(roll), sr = fh_m_sin(roll);
    fh_r3 r = { { cy * cp, cy * sp * sr - sy * cr, cy * sp * cr + sy * sr,
                  sy * cp, sy * sp * sr + cy * cr, sy * sp * cr - cy * sr,
                  -sp,     cp * sr,                cp * cr } };
    return r;
}
static inline fh_v3 fh_dir(double az, double el) {           /* az right of forward, el up */
    return fh_v(fh_m_cos(el) * fh_m_cos(az), fh_m_cos(el) * fh_m_sin(az), -fh_m_sin(el));
}
static inline double fh_az(fh_v3 v) { return fh_m_atan2(v.y, v.x); }
static inline double fh_el(fh_v3 v) { return fh_m_atan2(-v.z, sqrt(v.x * v.x + v.y * v.y)); }
static inline double fh_angle(fh_v3 a, fh_v3 b) {
    double c = fh_dot(fh_unit(a), fh_unit(b));
    return fh_m_acos(c > 1 ? 1 : c < -1 ? -1 : c);
}

static inline float fh_db2lin(float db) { return (float)fh_m_exp10(db / 10.0); }
static inline float fh_lin2db(float lin) { return (float)(10 * fh_m_log10(lin)); }
#endif
