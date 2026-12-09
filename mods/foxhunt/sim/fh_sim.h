// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host-side world simulator for the fox hunt: a head with four antennas of unknown pattern, a head tracker that
 * drifts in yaw, a transmitter that stands, walks or flies, fading, and the radio's per-antenna power meters
 * with clipping and gain steps. Nothing here ships to the goggles; every constant is an assumption (docs/design). */
#ifndef FH_SIM_H
#define FH_SIM_H
#include <stdlib.h>
#include <string.h>
#include "../core/fh_math.h"
#include "../log/fh_rec.h"

#define SIM_ANT 4

typedef struct { uint64_t s; } sim_rng;
static inline uint64_t sim_next(sim_rng *r) { r->s ^= r->s << 13; r->s ^= r->s >> 7; r->s ^= r->s << 17; return r->s; }
static inline double sim_u(sim_rng *r) { return (double)(sim_next(r) >> 11) / 9007199254740992.0; }
static inline double sim_n(sim_rng *r) {
    const double u = sim_u(r) + 1e-12, v = sim_u(r);
    return sqrt(-2 * log(u)) * cos(2 * FH_PI * v);
}

typedef struct { fh_v3 bore, mount; double gain_dbi, p, floor_lin; fh_v3 k[5]; double amp[5], ph[5]; } sim_antenna;

typedef enum { SIM_STATIC, SIM_WALK, SIM_FLY } sim_tx_kind;
typedef enum { SIM_HEAD_SCAN, SIM_HEAD_LOOK, SIM_HEAD_STILL } sim_head_kind;

typedef struct {
    sim_rng rng;
    sim_antenna ant[SIM_ANT];
    double ripple_db;           /* rms of the part of the pattern nobody models */
    double head_shadow_db;      /* extra loss for signals from behind: the head is in the way */
    /* transmitter */
    sim_tx_kind tx_kind;
    double tx_dbm;              /* conducted power plus antenna gain */
    double n_exp;               /* path loss exponent */
    double shadow_db, shadow;   /* slow log-normal shadowing: sigma, state */
    double k_db;                /* Rician K of the direct path against scatter */
    double fd_hz;               /* Doppler spread */
    fh_v3 tx0;                  /* start or centre, metres, world */
    double tx_speed;
    fh_v3 tx;                   /* now */
    /* head */
    int head_kind;
    double yaw, pitch, roll, yaw_rate_cmd, pitch_rate_cmd;
    double drift_rate, drift;   /* tracker yaw bias (rad/s) and its integral */
    double att_noise;
    /* radio */
    double noise_dbm, clip_level, gain_db;     /* clip_level: input dBm plus gain at which the converter is full */
    double gain_hold;           /* ms left of a gain change */
    double h_re[SIM_ANT], h_im[SIM_ANT];
    double t;
    double wander;              /* walking path phase */
    double yaw0, pitch0;
    double f_ghz;
} sim_t;

typedef struct {
    double t_ms;
    float db[SIM_ANT];          /* meter in dB (arbitrary reference), what the radio reads */
    uint8_t clip[SIM_ANT];
    uint8_t valid;              /* 0 during a gain step */
    float gain_db;
} sim_meter;

typedef struct {
    fh_r3 R;                    /* what the tracker reports (yaw drifted) */
} sim_att;

typedef struct { fh_v3 dir; double dist; fh_r3 R_true; } sim_truth;

typedef enum { SIM_HEAD_CAL = 3 } sim_head_cal;

/* The goggles: four antennas whose patterns nobody knows. Drawn from `seed`; the scene is separate.
 * layout 0: four lobes on the corners of the head (the first guess). layout 1: what the web says about the Goggles 3 (a
 * teardown, unverified): two forward-biased patches in the nose and two near-omni antennas in the top; which receive chain
 * is which of them is not known, so the chains are shuffled per world. */
static inline void sim_make_head(sim_t *s, uint64_t seed, int layout) {
    memset(s, 0, sizeof *s);
    s->rng.s = seed * 0x9e3779b97f4a7c15ull + 0x1234567ull;
    for (int i = 0; i < 8; i++) sim_next(&s->rng);
    const double az[SIM_ANT] = { 40, -40, 140, -140 };
    for (int i = 0; i < SIM_ANT; i++) {
        sim_antenna *a = &s->ant[i];
        if (layout == 0) {
            const double jaz = sim_n(&s->rng) * 15, jel = sim_n(&s->rng) * 10;
            a->bore = fh_dir((az[i] + jaz) * FH_PI / 180, jel * FH_PI / 180);
            a->mount = a->bore;
            a->gain_dbi = 2 + sim_n(&s->rng) * 0.7;
            a->p = 1.0 + sim_u(&s->rng);
            a->floor_lin = 0.03 + 0.03 * sim_u(&s->rng);
        } else {
            const double side = i % 2 ? 1 : -1;
            if (i < 2) {                     /* nose patches */
                a->bore = fh_dir((side * 20 + sim_n(&s->rng) * 8) * FH_PI / 180, sim_n(&s->rng) * 6 * FH_PI / 180);
                a->mount = fh_unit(fh_v(1, side * 0.3, 0.1));
                a->gain_dbi = 3 + sim_n(&s->rng) * 0.5; a->p = 2.0 + 0.5 * sim_u(&s->rng); a->floor_lin = 0.05;
            } else {                         /* top antennas, upright, leaning out */
                a->bore = fh_unit(fh_v(0, side * 0.6, -0.8));
                a->mount = fh_unit(fh_v(0, side * 0.8, -0.6));
                a->gain_dbi = 1.5 + sim_n(&s->rng) * 0.5; a->p = 0.3 + 0.3 * sim_u(&s->rng); a->floor_lin = 0.25;
            }
        }
        for (int k = 0; k < 5; k++) {
            a->k[k] = fh_scale(fh_unit(fh_v(sim_n(&s->rng), sim_n(&s->rng), sim_n(&s->rng))), 0.35 + 0.8 * sim_u(&s->rng));
            a->amp[k] = sim_n(&s->rng);
            a->ph[k] = 2 * FH_PI * sim_u(&s->rng);
        }
    }
    if (layout == 1) for (int i = SIM_ANT - 1; i > 0; i--) { const int j = (int)(sim_u(&s->rng) * (i + 1)); sim_antenna tmp = s->ant[i]; s->ant[i] = s->ant[j]; s->ant[j] = tmp; }
    s->ripple_db = 1.5;
    s->head_shadow_db = 10;
}

/* A scene with the same goggles: transmitter, head, radio and tracker start over. tk SIM_STATIC with head SIM_HEAD_CAL is the
 * calibration: a beacon at 8 m, the head aimed at it, then four turns on the spot. */
static inline void sim_scene(sim_t *s, uint64_t seed, sim_tx_kind tk, int hk) {
    sim_antenna keep[SIM_ANT];
    memcpy(keep, s->ant, sizeof keep);
    const double ripple = s->ripple_db, shadow = s->head_shadow_db;
    memset(s, 0, sizeof *s);
    memcpy(s->ant, keep, sizeof keep);
    s->ripple_db = ripple; s->head_shadow_db = shadow;
    s->rng.s = seed * 0xd1b54a32d192ed03ull + 0x777ull;
    for (int i = 0; i < 8; i++) sim_next(&s->rng);
    s->tx_kind = tk; s->head_kind = hk;
    s->f_ghz = 5.8;
    s->tx_dbm = 14;                     /* 25 mW VTX */
    s->n_exp = 2.3;
    s->shadow_db = 2.0;
    s->k_db = 6;
    s->fd_hz = tk == SIM_FLY ? 150 : tk == SIM_WALK ? 15 : 1;
    const int cal = hk == SIM_HEAD_CAL;
    const double az0 = (sim_u(&s->rng) * 2 - 1) * FH_PI, el0 = cal ? 0 : (sim_u(&s->rng) - 0.3) * 0.5;
    const double d0 = cal ? 8 : tk == SIM_STATIC ? 5 + 40 * sim_u(&s->rng) : tk == SIM_WALK ? 20 + 60 * sim_u(&s->rng) : 80 + 220 * sim_u(&s->rng);
    if (cal) s->k_db = 10;
    s->tx0 = fh_scale(fh_dir(az0, el0), d0);
    s->tx_speed = tk == SIM_FLY ? 12 : tk == SIM_WALK ? 1.4 : 0;
    s->tx = s->tx0;
    s->noise_dbm = -96;
    s->clip_level = 20;
    s->gain_db = 40;
    s->att_noise = 0.15 * FH_PI / 180;
    s->drift_rate = (sim_n(&s->rng) * 0.02 + 0.03 * (sim_u(&s->rng) < 0.5 ? -1 : 1)) * FH_PI / 180;
    s->yaw = cal ? az0 + sim_n(&s->rng) * 2 * FH_PI / 180 : sim_u(&s->rng) * 2 * FH_PI;
    if (cal) s->pitch = sim_n(&s->rng) * 2 * FH_PI / 180;
    for (int i = 0; i < SIM_ANT; i++) { s->h_re[i] = 1; s->h_im[i] = 0; }
    s->yaw0 = s->yaw; s->pitch0 = s->pitch;
}

static inline void sim_init(sim_t *s, uint64_t seed, sim_tx_kind tk, sim_head_kind hk) {
    sim_make_head(s, seed, 0);
    sim_scene(s, seed + 1000, tk, hk);
}

/* Antenna gain towards a direction in the head's frame, dB: what the estimator has to learn. */
static inline double sim_pattern_db(const sim_t *s, int i, fh_v3 ub) {
    const sim_antenna *a = &s->ant[i];
    const double c = fh_dot(a->bore, ub);
    const double lobe = a->floor_lin + (1 - a->floor_lin) * pow((1 + c) / 2, a->p);
    double rip = 0;
    for (int k = 0; k < 5; k++) rip += a->amp[k] * cos(2 * FH_PI * fh_dot(a->k[k], ub) * 1.0 + a->ph[k]);
    rip *= s->ripple_db / sqrt(2.5);
    const double behind = fmin(1.0, fmax(0.0, (-fh_dot(a->mount, ub) + 0.1) / 0.7));
    return a->gain_dbi + 10 * log10(lobe) + rip - s->head_shadow_db * behind * behind * (3 - 2 * behind);
}

static inline fh_r3 sim_true_R(const sim_t *s) { return fh_ypr(s->yaw, s->pitch, s->roll); }

/* One millisecond. Fills the meter and the truth; *att is the reported attitude (use it every 10 ms for 100 Hz). */
static inline void sim_step(sim_t *s, sim_meter *m, sim_att *att, sim_truth *tr) {
    const double dt = 1e-3;
    s->t += dt;
    /* head motion */
    if (s->head_kind == SIM_HEAD_SCAN) {
        const double ph = fmod(s->t, 24.0);
        s->yaw_rate_cmd = (ph < 12 ? 1 : -1) * 35 * FH_PI / 180;
        s->pitch = 18 * FH_PI / 180 * sin(2 * FH_PI * s->t / 7.0);
        s->roll = 4 * FH_PI / 180 * sin(2 * FH_PI * s->t / 5.3);
    } else if (s->head_kind == SIM_HEAD_LOOK) {
        s->yaw_rate_cmd += (-s->yaw_rate_cmd * 0.8 + sim_n(&s->rng) * 2.0) * dt;
        s->pitch_rate_cmd += (-s->pitch_rate_cmd * 1.2 - 2.0 * s->pitch + sim_n(&s->rng) * 1.0) * dt;
        s->pitch += s->pitch_rate_cmd * dt;
        s->roll = 3 * FH_PI / 180 * sin(2 * FH_PI * s->t / 6.1);
    } else if (s->head_kind == SIM_HEAD_CAL) {
        const double turn = floor(s->t / 12.0), ph = s->t - turn * 12.0;
        const double want = turn == 2 ? 30 : turn == 3 ? -30 : 0;
        s->yaw_rate_cmd = 30 * FH_PI / 180;
        s->pitch += (want * FH_PI / 180 - s->pitch) * (1 - exp(-dt / 0.6));
        s->roll = 3 * FH_PI / 180 * sin(2 * FH_PI * ph / 12.0);
    } else { s->yaw_rate_cmd = 0; s->pitch = 0; }
    s->yaw += s->yaw_rate_cmd * dt;
    s->drift += s->drift_rate * dt;
    /* transmitter */
    if (s->tx_kind == SIM_WALK) {
        s->wander += dt * s->tx_speed / fh_norm(s->tx0);
        const double r = fh_norm(s->tx0), a0 = fh_az(s->tx0);
        s->tx = fh_v(r * cos(a0 + s->wander * 0.7) + 5 * sin(s->t * 0.3), r * sin(a0 + s->wander * 0.7), s->tx0.z);
    } else if (s->tx_kind == SIM_FLY) {
        const double w = s->tx_speed / 90.0;
        s->tx = fh_add(s->tx0, fh_v(90 * sin(w * s->t), 60 * sin(2 * w * s->t), -(15 * sin(0.4 * w * s->t) + 10)));
    }
    const double d = fmax(1.0, fh_norm(s->tx));
    s->shadow += (-s->shadow * 0.2 + s->shadow_db * 0.63 * sim_n(&s->rng)) * dt;
    const fh_r3 R = sim_true_R(s);
    const fh_v3 ub = fh_unrot(&R, fh_unit(s->tx));
    /* fading: Rician, AR(1) scatter */
    const double rho = exp(-dt * 2 * FH_PI * s->fd_hz / 2.5), kl = pow(10, s->k_db / 10);
    const double los = sqrt(kl / (kl + 1)), sc = sqrt(1 / (kl + 1));
    const double pr_dbm = s->tx_dbm - (20 * log10(4 * FH_PI * 1.0 / (0.2998 / s->f_ghz)) + 10 * s->n_exp * log10(d)) + s->shadow;
    double pwr[SIM_ANT], strongest = -300;
    for (int i = 0; i < SIM_ANT; i++) {
        s->h_re[i] = rho * s->h_re[i] + sqrt(1 - rho * rho) * sim_n(&s->rng) * 0.7071;
        s->h_im[i] = rho * s->h_im[i] + sqrt(1 - rho * rho) * sim_n(&s->rng) * 0.7071;
        const double re = los + sc * s->h_re[i], im = sc * s->h_im[i];
        const double fade_db = 10 * log10(re * re + im * im + 1e-9);
        const double p_dbm = pr_dbm + sim_pattern_db(s, i, ub) + fade_db;
        pwr[i] = p_dbm;
        if (p_dbm > strongest) strongest = p_dbm;
    }
    /* gain control: keep the strongest input 10 dB under full scale, re-evaluated every 100 ms, in 6 dB steps */
    if (s->gain_hold > 0) s->gain_hold -= 1;
    if (fmod(s->t, 0.1) < dt && s->gain_hold <= 0) {
        double want = fmin(60, fmax(0, s->clip_level - 10 - strongest));
        want = floor(want / 6) * 6;
        if (want < s->gain_db || want > s->gain_db + 12) { s->gain_db = want; s->gain_hold = 20; }
    }
    m->t_ms = s->t * 1e3;
    m->valid = s->gain_hold <= 0;
    m->gain_db = (float)s->gain_db;
    for (int i = 0; i < SIM_ANT; i++) {
        const double p_lin = pow(10, pwr[i] / 10) + pow(10, s->noise_dbm / 10) * (1 + 0.03 * sim_n(&s->rng));
        double level = 10 * log10(p_lin) + s->gain_db;
        m->clip[i] = level > s->clip_level;
        if (m->clip[i]) level = s->clip_level;
        m->db[i] = (float)(level + 0.3 * sim_n(&s->rng));
    }
    /* what the tracker reports: yaw with drift, a little noise */
    att->R = fh_ypr(s->yaw + s->drift + s->att_noise * sim_n(&s->rng), s->pitch + s->att_noise * sim_n(&s->rng), s->roll + s->att_noise * sim_n(&s->rng));
    tr->dir = fh_unit(s->tx);
    tr->dist = d;
    tr->R_true = R;
}
/* Unit quaternion (w, x, y, z) of a rotation matrix, the hub's convention. */
static inline void sim_quat(const fh_r3 *R, float q[4]) {
    const double *m = R->m, tr = m[0] + m[4] + m[8];
    double w, x, y, z;
    if (tr > 0) { const double s = 2 * sqrt(1 + tr); w = s / 4; x = (m[7] - m[5]) / s; y = (m[2] - m[6]) / s; z = (m[3] - m[1]) / s; }
    else if (m[0] > m[4] && m[0] > m[8]) { const double s = 2 * sqrt(1 + m[0] - m[4] - m[8]); w = (m[7] - m[5]) / s; x = s / 4; y = (m[1] + m[3]) / s; z = (m[2] + m[6]) / s; }
    else if (m[4] > m[8]) { const double s = 2 * sqrt(1 + m[4] - m[0] - m[8]); w = (m[2] - m[6]) / s; x = (m[1] + m[3]) / s; y = s / 4; z = (m[5] + m[7]) / s; }
    else { const double s = 2 * sqrt(1 + m[8] - m[0] - m[4]); w = (m[3] - m[1]) / s; x = (m[2] + m[6]) / s; y = (m[5] + m[7]) / s; z = s / 4; }
    if (w < 0) { w = -w; x = -x; y = -y; z = -z; }
    q[0] = (float)w; q[1] = (float)x; q[2] = (float)y; q[3] = (float)z;
}

/* Session writer: the world as the app would record it. The radio's integer dBm samples go into a log file that
 * the firmware flushes in bursts (now and then a second late), read every 20 ms; the head tracker's samples arrive
 * with jitter, in order. Emits LVL, CHAN and IMU records (log/fh_rec.h) through `put`, with both counters wrapping. */
typedef void (*sim_put_fn)(void *ctx, int type, uint64_t t_us, const void *payload, int len);

#define SIM_SES_LVL_N 8192

typedef struct {
    sim_rng rng;
    uint64_t t0_us;                     /* CLOCK_MONOTONIC of ms 0 */
    uint16_t tick0;
    uint32_t mcu0;
    int ms;                             /* session time */
    int8_t lv[SIM_SES_LVL_N][4];        /* by ms */
    int flushed, read_to;
    double flush_next, poll_next, hub_prev;
    uint32_t seq;
    struct { double t, hub; fh_r3 R; } q[64];
    int qn, chan_sent;
    int mhz;
} sim_session;

static inline void sim_session_init(sim_session *ss, uint64_t seed, int mhz) {
    memset(ss, 0, sizeof *ss);
    ss->rng.s = seed * 0x2545f4914f6cdd1dull + 99;
    for (int i = 0; i < 8; i++) sim_next(&ss->rng);
    ss->t0_us = 1000000000ull + (sim_next(&ss->rng) % 1000000000ull);
    ss->tick0 = (uint16_t)(65536 - 2000 - sim_next(&ss->rng) % 3000);
    ss->mcu0 = 0xffffffffu - 3000000u - (uint32_t)(sim_next(&ss->rng) % 1000000);
    ss->flush_next = 30; ss->poll_next = 20 + 10 * sim_u(&ss->rng);
    ss->mhz = mhz;
}

/* One millisecond of `w` (any scene; the session clock runs on across scenes). */
static inline void sim_session_step(sim_session *ss, sim_t *w, sim_put_fn put, void *ctx, sim_truth *tr) {
    sim_meter m; sim_att a;
    sim_step(w, &m, &a, tr);
    const int ms = ++ss->ms;
    for (int i = 0; i < SIM_ANT; i++) {
        long d = lround(m.db[i] - m.gain_db);
        ss->lv[ms % SIM_SES_LVL_N][i] = (int8_t)(d < -126 ? -126 : d > 0 ? 0 : d);
    }
    if (ms % 10 == 3) {
        const double jit = 0.2 + (sim_u(&ss->rng) < 0.05 ? 3 + 10 * sim_u(&ss->rng) : -log(sim_u(&ss->rng) + 1e-12) * 0.8);
        ss->hub_prev = fmax(ss->hub_prev + 0.05, ms + jit);
        if (ss->qn < 64) { ss->q[ss->qn].t = ms; ss->q[ss->qn].hub = ss->hub_prev; ss->q[ss->qn].R = a.R; ss->qn++; }
    }
    while (ss->qn && ss->q[0].hub <= ms) {
        uint8_t buf[sizeof(fh_rec_imu) + sizeof(fh_rec_imu_s)];
        fh_rec_imu h = { 1 };
        fh_rec_imu_s s;
        s.seq = ss->seq++;
        s.hub_t_us = ss->t0_us + (uint64_t)llround(ss->q[0].hub * 1000);
        s.mcu_us = (uint32_t)(ss->mcu0 + (uint64_t)llround(ss->q[0].t * 1000));
        float q[4];
        sim_quat(&ss->q[0].R, q);
        memcpy(s.q, q, sizeof q);
        s.recv_us = s.hub_t_us + 40;
        memcpy(buf, &h, sizeof h); memcpy(buf + sizeof h, &s, sizeof s);
        put(ctx, FH_REC_IMU, s.recv_us, buf, sizeof buf);
        memmove(&ss->q[0], &ss->q[1], sizeof ss->q[0] * (size_t)(ss->qn - 1)); ss->qn--;
    }
    if (ms >= ss->flush_next) {
        ss->flushed = ms;
        ss->flush_next += sim_u(&ss->rng) < 0.02 ? 1000 + 500 * sim_u(&ss->rng) : 20 + 230 * sim_u(&ss->rng);
    }
    if (ms >= ss->poll_next) {
        static _Thread_local uint8_t buf[sizeof(fh_rec_lvl) + FH_REC_LVL_MAX * sizeof(fh_rec_lvl_s)];
        const double t0 = ss->poll_next, t1 = t0 + 0.03 + 0.17 * sim_u(&ss->rng);
        if (ss->read_to < ss->flushed - SIM_SES_LVL_N + 100) ss->read_to = ss->flushed - SIM_SES_LVL_N + 100;
        if (!ss->chan_sent) {
            fh_rec_chan c = { (uint16_t)ss->mhz, 0x6041, (uint64_t)ss->tick0 + (uint64_t)ss->read_to };
            put(ctx, FH_REC_CHAN, ss->t0_us + (uint64_t)llround(t0 * 1000), &c, sizeof c);
            ss->chan_sent = 1;
        }
        do {
            fh_rec_lvl h;
            int n = 0;
            const uint64_t off = (uint64_t)ss->read_to * 6;
            while (ss->read_to < ss->flushed && n < FH_REC_LVL_MAX) {
                ss->read_to++;
                fh_rec_lvl_s s = { (uint16_t)(ss->tick0 + ss->read_to), { 0 } };
                memcpy(s.dbm, ss->lv[ss->read_to % SIM_SES_LVL_N], 4);
                memcpy(buf + sizeof h + (size_t)n * sizeof s, &s, sizeof s);
                n++;
            }
            h.t_read0_us = ss->t0_us + (uint64_t)llround(t0 * 1000);
            h.t_read1_us = ss->t0_us + (uint64_t)llround(t1 * 1000);
            h.file_id = 1; h.file_off = off; h.n = (uint16_t)n;
            memcpy(buf, &h, sizeof h);
            put(ctx, FH_REC_LVL, h.t_read1_us, buf, (int)(sizeof h + (size_t)n * sizeof(fh_rec_lvl_s)));
        } while (ss->read_to < ss->flushed);
        ss->poll_next += 20 + 0.5 * sim_u(&ss->rng);
    }
}
#endif
