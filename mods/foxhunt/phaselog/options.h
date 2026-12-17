// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef FH_PHASE_OPTIONS_H
#define FH_PHASE_OPTIONS_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tg_foxhunt_contract.h"

enum { PH_GAIN, PH_SECONDS, PH_WINDOW, PH_SMOOTH, PH_MIN_COH, PH_GATE, PH_REF, PH_A1, PH_A2, PH_A3,
       PH_HUNT, PH_AUTO, PH_MB, PH_COUNT };
typedef struct { int v[PH_COUNT]; } phase_options;
typedef struct { const char *key, *label; int lo, hi, step, initial; } phase_field;
static const phase_field phase_fields[PH_COUNT] = {
    { "phase_gain", "Gain (41 auto)", -40, 41, 1, 41 },
    { "phase_seconds", "Duration (s)", 5, TG_LIMIT_FOXHUNT_PHASE_MAX_S, 5, 120 },
    { "phase_window", "Window (ms)", 1, 10, 1, 1 },
    { "phase_smooth", "Smoothing (ms)", 0, 1000, 25, 100 },
    { "phase_min_coh", "Min coherence (%)", 10, 99, 1, 60 },
    { "phase_gate", "Outlier gate (deg)", 5, 180, 5, 35 },
    { "phase_ref", "Reference chain", 0, 3, 1, 0 },
    { "phase_a1", "A1 bias (0.01 deg)", -18000, 18000, 1, 0 },
    { "phase_a2", "A2 bias (0.01 deg)", -18000, 18000, 1, 0 },
    { "phase_a3", "A3 bias (0.01 deg)", -18000, 18000, 1, 0 },
    { "phase_hunt", "Hunt (1 raw, next hold)", 0, 1, 1, 1 },
    { "phase_auto", "Auto log (s, 0 off)", 0, TG_LIMIT_FOXHUNT_PHASE_AUTO_MAX_S, 5, 0 },
    { "phase_mb", "File cap (MiB)", 8, TG_LIMIT_FOXHUNT_PHASE_MAX_MB, 8, 128 }
};
static inline int phase_reserve(uint64_t *remaining, uint32_t bytes) {
    if (bytes > *remaining) return 0;
    *remaining -= bytes;
    return 1;
}
static inline void phase_defaults(phase_options *o) {
    for (int i = 0; i < PH_COUNT; i++) o->v[i] = phase_fields[i].initial;
}
static inline int phase_set(phase_options *o, int i, long v) {
    const phase_field *f = &phase_fields[i];
    if (v < f->lo || v > f->hi || (v - f->lo) % f->step) return -1;
    o->v[i] = (int)v;
    return 0;
}
static inline int phase_decode(phase_options *o, const char *s) {
    for (int i = 0; i < PH_COUNT; i++) {
        char *end;
        long v = strtol(s, &end, 10);
        if (end == s || phase_set(o, i, v) || *end != (i + 1 < PH_COUNT ? ',' : 0)) return -1;
        s = end + 1;
    }
    return 0;
}
static inline int phase_encode(const phase_options *o, char *s, size_t n) {
    for (int i = 0; i < PH_COUNT; i++) {
        int k = snprintf(s, n, "%s%d", i ? "," : "", o->v[i]);
        if (k <= 0 || (size_t)k >= n) return -1;
        s += k; n -= (size_t)k;
    }
    return 0;
}
#endif
