#ifndef FH_PHASE_BEARING_H
#define FH_PHASE_BEARING_H
#include "estimate.h"

enum { PH_GRID = 360 / TG_PHASE_GRID_DEG };
typedef struct { double x, y; } phase_sum;
typedef struct { double yaw, r; } phase_peak;
typedef struct { phase_peak best, next; double sweep, width, spread, split, half[2]; int ready, settling; } phase_bearing;
enum { PH_CHUNKS = 32 };
typedef struct {
    double weight[3], lo, hi;
    unsigned level;
    phase_sum sum[3][PH_GRID];
} phase_chunk;
typedef struct {
    unsigned seg, level;
    int gain, initialized;
    double lo, hi, yaw;
    unsigned count, stride, nose_n;
    phase_sum nose;
    phase_chunk chunk[PH_CHUNKS];
    phase_sum direction[PH_GRID];
} phase_scan;

static inline void phase_merge(phase_chunk *a, const phase_chunk *b) {
    if (b->level) {
        a->lo = a->level ? fmin(a->lo, b->lo) : b->lo;
        a->hi = a->level ? fmax(a->hi, b->hi) : b->hi;
        a->level += b->level;
    }
    for (int k = 0; k < 3; k++) {
        a->weight[k] += b->weight[k];
        for (int i = 0; i < PH_GRID; i++) {
            a->sum[k][i].x += b->sum[k][i].x;
            a->sum[k][i].y += b->sum[k][i].y;
        }
    }
}

static inline void phase_observe(phase_scan *s, const double q[4], const phase_vector pairs[3], double floor, int mhz) {
    static const double pos[3][3] = { TG_PHASE_CHAIN1_FRU_CM, TG_PHASE_CHAIN2_FRU_CM, TG_PHASE_CHAIN3_FRU_CM };
    const double rad = M_PI / 180, wave = 2 * M_PI * mhz * 1e4 / 299792458;
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    const double rot[3][3] = {
        { 1 - 2*(y*y + z*z), 2*(x*y - w*z), 2*(x*z + w*y) },
        { 2*(x*y + w*z), 1 - 2*(x*x + z*z), 2*(y*z - w*x) },
        { 2*(x*z - w*y), 2*(y*z + w*x), 1 - 2*(x*x + y*y) }
    };
    const double d = sin(TG_PHASE_DOWN_DEG * rad);
    if (s->count == PH_CHUNKS * s->stride) {
        for (int i = 0; i < PH_CHUNKS / 2; i++) {
            s->chunk[i] = s->chunk[2*i];
            phase_merge(&s->chunk[i], &s->chunk[2*i+1]);
        }
        s->stride *= 2;
    }
    phase_chunk *chunk = &s->chunk[s->count / s->stride];
    if (!(s->count % s->stride)) memset(chunk, 0, sizeof *chunk);
    int used = 0;
    for (int k = 0; k < 3; k++) {
        const phase_vector v = pairs[k];
        if (v.weight < floor * floor) continue;
        const double *a = pos[COV4_PI[k + 3] - 1], *b = pos[COV4_PJ[k + 3] - 1];
        double p[3];
        for (int i = 0; i < 3; i++)
            p[i] = wave * (rot[i][0]*(a[0]-b[0]) + rot[i][1]*(a[1]-b[1]) - rot[i][2]*(a[2]-b[2]));
        const double weight = sqrt(v.weight), vx = weight * v.x, vy = weight * v.y;
        chunk->weight[k] += weight;
        for (int i = 0; i < PH_GRID; i++) {
            double ph = s->direction[i].x * p[0] + s->direction[i].y * p[1] + d * p[2];
            double re = cos(ph), im = sin(ph);
            chunk->sum[k][i].x += vx * re - vy * im;
            chunk->sum[k][i].y += vx * im + vy * re;
        }
        used++;
    }
    if (!used) return;
    s->count++;
    double att[3];
    phase_ypr(q, att);
    if (fabs(att[1]) > TG_PHASE_MAX_PITCH_DEG || fabs(att[2]) > TG_PHASE_MAX_ROLL_DEG) return;
    if (!s->level++) s->lo = s->hi = s->yaw = att[0];
    s->yaw += remainder(att[0] - s->yaw, 360);
    s->lo = fmin(s->lo, s->yaw);
    s->hi = fmax(s->hi, s->yaw);
    if (!chunk->level++) chunk->lo = chunk->hi = s->yaw;
    chunk->lo = fmin(chunk->lo, s->yaw);
    chunk->hi = fmax(chunk->hi, s->yaw);
}

static inline phase_peak phase_maximum(const double score[PH_GRID], const phase_peak *exclude) {
    int best = -1;
    for (int i = 0; i < PH_GRID; i++) {
        double yaw = i * TG_PHASE_GRID_DEG - 180;
        if (exclude && fabs(remainder(yaw - exclude->yaw, 360)) <= TG_PHASE_RUNNER_DEG) continue;
        if (best < 0 || score[i] > score[best]) best = i;
    }
    double l = score[(best + PH_GRID - 1) % PH_GRID], m = score[best], r = score[(best + 1) % PH_GRID];
    double dx = m > fmax(l, r) ? .5 * (r - l) / (2*m - l - r) : 0;
    return (phase_peak){ remainder((best + dx) * TG_PHASE_GRID_DEG - 180, 360), m + .25 * dx * (r - l) };
}

static inline int phase_scores(const phase_chunk *s, double score[PH_GRID]) {
    memset(score, 0, sizeof(double) * PH_GRID);
    int n = 0;
    for (int k = 0; k < 3; k++) if (s->weight[k] >= 3) {
        for (int i = 0; i < PH_GRID; i++) score[i] += hypot(s->sum[k][i].x, s->sum[k][i].y) / s->weight[k];
        n++;
    }
    if (!n) return 0;
    for (int i = 0; i < PH_GRID; i++) score[i] /= n;
    return 1;
}

static inline phase_bearing phase_fit(phase_scan *s, const phase_batch *b, const phase_history *h, const phase_options *o, int mhz) {
    if (!s->initialized || s->seg != b->seg || s->gain != b->gain) {
        memset(s, 0, sizeof *s);
        const double c = cos(TG_PHASE_DOWN_DEG * M_PI / 180);
        for (int i = 0; i < PH_GRID; i++) {
            double az = (i * TG_PHASE_GRID_DEG - 180) * M_PI / 180;
            s->direction[i] = (phase_sum){ c * cos(az), c * sin(az) };
        }
        s->stride = 1;
        s->initialized = 1;
        s->seg = b->seg;
        s->gain = b->gain;
    }
    for (unsigned i = 0; i < b->n; i++) {
        if (!b->scan[i]) continue;
        const phase_vector nose = b->nose[i];
        const double floor = o->v[PH_MIN_COH] * .01;
        if (nose.weight >= floor * floor) {
            s->nose_n++;
            s->nose.x += nose.x;
            s->nose.y += nose.y;
        }
        double q[4];
        if (phase_pose(h, llround(b->origin_us) + b->time_us[i], q))
            phase_observe(s, q, b->sample[i] + 3, floor, mhz);
    }
    phase_bearing result = { .sweep = s->hi - s->lo, .split = -1, .spread = -1 };
    if (s->nose_n >= 30) {
        const double r = hypot(s->nose.x, s->nose.y) / s->nose_n;
        result.spread = sqrt(-2 * log(fmax(1e-12, fmin(1, r)))) * 180 / M_PI;
    }
    if (s->level < 3 || result.sweep < TG_PHASE_SWEEP_DEG) return result;
    phase_chunk halves[2] = {0};
    const unsigned middle = (s->count + s->stride) / (2 * s->stride);
    for (unsigned i = 0; i * s->stride < s->count; i++) phase_merge(&halves[i >= middle], &s->chunk[i]);
    double score[PH_GRID];
    int both = 1;
    for (int hidx = 0; hidx < 2; hidx++) {
        const phase_chunk *part = &halves[hidx];
        if (part->hi - part->lo < TG_PHASE_SWEEP_DEG * .5 || !phase_scores(part, score)) both = 0;
        else result.half[hidx] = phase_maximum(score, NULL).yaw;
    }
    phase_merge(&halves[0], &halves[1]);
    if (!phase_scores(&halves[0], score)) return result;
    result.ready = 1;
    result.best = phase_maximum(score, NULL);
    double peak = score[0];
    for (int i = 1; i < PH_GRID; i++) peak = fmax(peak, score[i]);
    for (int i = 0; i < PH_GRID; i++)
        if (score[i] >= peak - TG_PHASE_HUNT_PEAK_DROP) result.width += TG_PHASE_GRID_DEG;
    result.next = phase_maximum(score, &result.best);
    if (both) {
        result.split = fabs(remainder(result.half[0] - result.half[1], 360));
        for (int j = 0; j < 2; j++) result.split = fmax(result.split, fabs(remainder(result.half[j] - result.best.yaw, 360)));
    }
    return result;
}
#endif
