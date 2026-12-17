// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef FH_ESTIMATE_H
#define FH_ESTIMATE_H
#include "cov4_dsp.h"
#include "options.h"

typedef struct { double x, y, weight; } phase_vector;
typedef struct {
    phase_vector sample[512][6], nose[512];
    uint64_t time_us[512];
    uint8_t scan[512];
    double origin_us;
    unsigned n, seg;
    int gain;
    uint64_t samples;
} phase_batch;
typedef struct {
    double angle[6], coherence[6], track[6];
    unsigned valid, seg;
    int gain;
} phase_result;

enum { PH_HISTORY = 256 };
typedef struct { cov4_imu samples[PH_HISTORY]; unsigned n; } phase_history;

static inline int phase_pose(const phase_history *h, uint64_t window_us, double q[4]) {
    uint64_t t = window_us + TG_PHASE_ALIGN_MS * 1000;
    unsigned lo = h->n > PH_HISTORY ? h->n - PH_HISTORY : 0, hi = h->n;
    if (lo + 2 > hi || t < h->samples[lo % PH_HISTORY].hub_t_us) return 0;
    while (hi - lo > 1) {
        unsigned mid = (hi + lo) / 2;
        if (h->samples[mid % PH_HISTORY].hub_t_us < t) lo = mid;
        else hi = mid;
    }
    if (hi == h->n) return 0;
    const cov4_imu *a = &h->samples[lo % PH_HISTORY], *b = &h->samples[hi % PH_HISTORY];
    uint64_t dt = b->hub_t_us - a->hub_t_us;
    if (!dt || dt > TG_PHASE_MAX_IMU_GAP_MS * 1000) return 0;
    double f = (double)(t - a->hub_t_us) / dt, dot = 0, norm = 0;
    for (int i = 0; i < 4; i++) dot += a->q[i] * b->q[i];
    for (int i = 0; i < 4; i++) {
        q[i] = (1 - f) * a->q[i] + (dot < 0 ? -f : f) * b->q[i];
        norm += q[i] * q[i];
    }
    if (!(norm > .5 && norm < 2)) return 0;
    for (int i = 0; i < 4; i++) q[i] /= sqrt(norm);
    return 1;
}

static inline void phase_ypr(const double q[4], double att[3]) {
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    att[0] = atan2(2 * (w*z + x*y), 1 - 2 * (y*y + z*z)) * 180 / M_PI;
    att[1] = asin(fmax(-1, fmin(1, 2 * (w*y - z*x)))) * 180 / M_PI;
    att[2] = atan2(2 * (w*x + y*z), 1 - 2 * (x*x + y*y)) * 180 / M_PI;
}

static inline void phase_add(phase_batch *b, const cov4_win *w) {
    if (w->seg != b->seg || w->gain != b->gain) {
        b->n = 0;
        b->seg = w->seg;
        b->gain = w->gain;
    }
    b->samples += w->n;
    if (!w->n || w->gaps || w->lost || w->flags || b->n >= sizeof b->sample / sizeof b->sample[0]) return;
    double origin = w->fr_t_us - w->fr_end / 15.36;
    if (!b->n || origin < b->origin_us) b->origin_us = origin;
    b->time_us[b->n] = (uint64_t)llround((w->stream + w->n * .5) / 15.36);
    b->scan[b->n] = w->seq % ((TG_PHASE_SAMPLE_MS * 15360u + w->n - 1) / w->n) == 0;
    double peak = 0;
    for (int i = 0; i < 4; i++) peak = fmax(peak, w->pw[i]);
    for (int k = 0; k < 6; k++) {
        const double d = sqrt((double)w->pw[COV4_PI[k]] * w->pw[COV4_PJ[k]]);
        const double a = hypot((double)w->re[k], (double)w->im[k]);
        const double coh = d > 0 ? fmin(1, a / d) : 0;
        const phase_vector pair = a > 0 ? (phase_vector){ w->re[k] / a, -w->im[k] / a, coh * coh } : (phase_vector){ 0 };
        if (!k) b->nose[b->n] = pair;
        b->sample[b->n][k] = fmin(w->pw[COV4_PI[k]], w->pw[COV4_PJ[k]]) * TG_PHASE_POWER_RATIO < peak ? (phase_vector){0} : pair;
    }
    b->n++;
}

static inline double phase_bias(const phase_options *o, int i) { return i ? o->v[PH_A1 + i - 1] * .01 : 0; }

static inline void phase_reduce(const phase_batch *b, const phase_options *o, double elapsed_ms, phase_result *r) {
    const double gate = cos(o->v[PH_GATE] * M_PI / 180.0), floor = o->v[PH_MIN_COH] * .01;
    const double alpha = o->v[PH_SMOOTH] ? -expm1(-elapsed_ms / o->v[PH_SMOOTH]) : 1;
    const unsigned prior = r->seg == b->seg && r->gain == b->gain ? r->valid : 0;
    r->valid = 0; r->seg = b->seg; r->gain = b->gain;
    for (int k = 0; k < 6; k++) {
        phase_vector v = { 0 };
        unsigned good = 0;
        for (int pass = 0; pass < 2; pass++) {
            const double limit = gate * hypot(v.x, v.y);
            phase_vector next = { 0 };
            good = 0;
            for (unsigned j = 0; j < b->n; j++) {
                const phase_vector a = b->sample[j][k];
                if (a.weight < floor * floor || (pass && a.x * v.x + a.y * v.y < limit)) continue;
                next.x += a.x * a.weight; next.y += a.y * a.weight;
                next.weight += sqrt(a.weight);
                good++;
            }
            v = next;
        }
        r->angle[k] = r->coherence[k] = 0;
        if (good < 3 || good * 2 <= b->n || hypot(v.x, v.y) < floor * v.weight) continue;
        const double angle = remainder(atan2(v.y, v.x) * 180 / M_PI - phase_bias(o, COV4_PJ[k]) + phase_bias(o, COV4_PI[k]), 360);
        r->track[k] = (prior & (1u << k)) ? r->track[k] + alpha * remainder(angle - r->track[k], 360) : angle;
        r->angle[k] = remainder(r->track[k], 360);
        r->coherence[k] = fmin(1, hypot(v.x, v.y) / v.weight);
        r->valid |= 1u << k;
    }
}
#endif
