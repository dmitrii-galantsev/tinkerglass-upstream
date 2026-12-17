// SPDX-License-Identifier: AGPL-3.0-or-later
/* The day-one finder: no calibration, no patterns. Total power binned by the head's yaw, 72 bins; the first harmonic of the
 * ring points at the transmitter once the head has turned through enough of the circle. Also the minimap's rim. */
#ifndef FH_RING_H
#define FH_RING_H
#include <string.h>
#include "fh_math.h"

#define FH_RING_N 72

typedef struct {
    float db[FH_RING_N];            /* smoothed total power per bin of world yaw (right positive) */
    uint8_t seen[FH_RING_N];
    float forget;                   /* per block */
} fh_ring;

typedef struct { double az_deg, quality, depth_db; int bins_seen; } fh_ring_fix;

static inline void fh_ring_init(fh_ring *r) { memset(r, 0, sizeof *r); r->forget = 0.01f; }

static inline double fh_yaw_of(const fh_r3 *R) { return fh_m_atan2(R->m[3], R->m[0]); }

/* total_db: the four antennas' power added, noise off, gain off */
static inline void fh_ring_push(fh_ring *r, double total_db, const fh_r3 *R) {
    double y = fh_yaw_of(R);
    if (y < 0) y += 2 * FH_PI;
    const int b = (int)(y / (2 * FH_PI) * FH_RING_N) % FH_RING_N;
    r->db[b] = r->seen[b] ? (float)((1 - r->forget * 10) * r->db[b] + r->forget * 10 * total_db) : (float)total_db;
    r->seen[b] = 1;
}

static inline fh_ring_fix fh_ring_estimate(const fh_ring *r) {
    fh_ring_fix f = { 0, 0, 0, 0 };
    double mean = 0, mx = -1e9, mn = 1e9;
    for (int b = 0; b < FH_RING_N; b++) if (r->seen[b]) { mean += r->db[b]; f.bins_seen++; if (r->db[b] > mx) mx = r->db[b]; if (r->db[b] < mn) mn = r->db[b]; }
    if (f.bins_seen < FH_RING_N / 4) return f;
    mean /= f.bins_seen;
    double sx = 0, sy = 0, res = 0;
    for (int b = 0; b < FH_RING_N; b++) if (r->seen[b]) {
        const double ang = (b + 0.5) * 2 * FH_PI / FH_RING_N, d = r->db[b] - mean;
        sx += d * fh_m_cos(ang); sy += d * fh_m_sin(ang);
    }
    const double amp = 2 * sqrt(sx * sx + sy * sy) / f.bins_seen;
    for (int b = 0; b < FH_RING_N; b++) if (r->seen[b]) {
        const double ang = (b + 0.5) * 2 * FH_PI / FH_RING_N, d = r->db[b] - mean;
        const double fit = amp * fh_m_cos(ang - fh_m_atan2(sy, sx));
        res += (d - fit) * (d - fit);
    }
    f.az_deg = fh_m_atan2(sy, sx) * 180 / FH_PI;
    f.depth_db = mx - mn;
    f.quality = amp / (sqrt(res / f.bins_seen) + 0.5) * fmin(1.0, f.bins_seen / (FH_RING_N * 0.75));
    return f;
}
#endif
