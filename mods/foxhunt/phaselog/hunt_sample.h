#ifndef FH_HUNT_SAMPLE_H
#define FH_HUNT_SAMPLE_H
#include "estimate.h"

enum { FH_SAMPLE_PHASE = 4, FH_SAMPLE_RESET = 8 };

static inline int hunt_sample_pack(uint8_t dst[7], const cov4_sums *s) {
    unsigned coherence = 0;
    for (int i = 0; i < 4; i++) {
        if (s->clip[i]) return 0;
        int k = i ? i + 2 : 0;
        double d = sqrt((double)s->pw[COV4_PI[k]] * s->pw[COV4_PJ[k]]);
        double r = d ? hypot(s->re[k], s->im[k]) / d : 0;
        coherence |= (unsigned)lround(63 * fmin(1, r)) << (6 * i);
        dst[i] = (uint8_t)lround(atan2(-(double)s->im[k], s->re[k]) * (128 / M_PI));
    }
    for (int i = 0; i < 3; i++) dst[i + 4] = (uint8_t)(coherence >> (8 * i));
    return FH_SAMPLE_PHASE;
}

static inline void hunt_sample_add(phase_batch *b, const uint8_t src[7], const uint32_t p[4], uint64_t us) {
    if (b->n >= sizeof b->scan) return;
    const unsigned coherence = src[4] | src[5] << 8 | src[6] << 16;
    double peak = 0;
    for (int i = 0; i < 4; i++) peak = fmax(peak, p[i]);
    unsigned j = b->n++;
    b->scan[j] = 1;
    b->time_us[j] = us;
    for (int i = 0; i < 4; i++) {
        int k = i ? i + 2 : 0;
        double r = ((coherence >> (6 * i)) & 63) / 63.;
        double a = src[i] * (M_PI / 128);
        phase_vector v = { cos(a), sin(a), r * r };
        if (!i) b->nose[j] = v;
        else b->sample[j][k] = fmin(p[COV4_PI[k]], p[COV4_PJ[k]]) * TG_PHASE_POWER_RATIO < peak ? (phase_vector){0} : v;
    }
}
#endif
