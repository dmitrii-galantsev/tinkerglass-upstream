// SPDX-License-Identifier: AGPL-3.0-or-later
/* Direction from the four antennas' levels and the head attitude: a grid filter over world directions in which every
 * hypothesis carries its own estimate of the transmitter's level, so the unknown power is marginalised out. A bank of
 * three filters allows for different amounts of scattered power (the diffuse floor that fills the head's shadow); the one
 * the data like best answers. Units: z is dB of power at the antenna port, referred to gain 0. */
#ifndef FH_EST_H
#define FH_EST_H
#include <string.h>
#include "fh_pat.h"

#define FH_N 1024
#define FH_BANK 3
#define FH_SIGMA_MIN_DB 2.5         /* default floor of one antenna's spread: model error, not noise (data review 2.2) */
#define FH_QUANT_VAR_DB2 0.09       /* integer dBm without dither: 0.3 dB rms that averaging does not remove */
#define FH_PATTERN_VAR_DB2 2.25     /* what the learned pattern is wrong by (about 1.2 dB rms after a calibration) */

typedef struct { float ell[FH_N], mu[FH_N], p, ev; } fh_filter;

typedef struct {
    const fh_pattern *pat;
    float noise_db[FH_ANT];         /* the receivers' noise in z units */
    float rho[FH_BANK];
    int moving;                     /* 0: a still target (long memory), 1: a moving one */
    float sigma_min_db;             /* FH_SIGMA_MIN_DB */
    float quant_var_db2;            /* 0 here; FH_QUANT_VAR_DB2 for the integer dBm source */
    fh_v3 U[FH_N];
    fh_filter f[FH_BANK];
    fh_r3 R_prev;
    int started;
    float snr2_db;                  /* the second strongest antenna's SNR, smoothed */
    float chi2;                     /* normalised innovation at the winner, smoothed */
    uint32_t blocks;
    int front;                      /* 1: take eta_t and qs from the blocks */
    float inc[FH_BANK][FH_N], A[FH_BANK][FH_N], Wn[FH_BANK][FH_N], chi[FH_BANK][FH_N];   /* scratch of one block */
} fh_est;

/* One block, about 10 ms: the means of the four meters in dB (raw, with the gain in them), the gain, and which
 * antennas read full scale (clip_z: the level in z units where the converter is full). eta_t (time part of the look
 * weight) and qs (level process noise, dB^2/s) come from the front end; eta_t < 0 keeps the fixed dt/tau and qs, and
 * so does a zeroed block unless fh_est.front is set. */
typedef struct { float m_db[FH_ANT]; float gain_db; float clip_z; uint8_t clipped[FH_ANT]; float dt; float eta_t, qs; } fh_block;

typedef struct {
    fh_v3 dir;                      /* world frame */
    double az, el;                  /* degrees, az right */
    double sigma_deg, conf, level_z, snr2_db;
    int best;                       /* the bank member in charge */
    int ambiguous;
} fh_fix;

static inline void fh_est_reset(fh_est *e) {
    for (int b = 0; b < FH_BANK; b++) {
        memset(&e->f[b], 0, sizeof e->f[b]);
        e->f[b].p = 1e4f;
    }
    e->started = 0; e->blocks = 0; e->snr2_db = 0; e->chi2 = 1;
}

static inline void fh_est_init(fh_est *e, const fh_pattern *pat, const float noise_db[FH_ANT]) {
    memset(e, 0, sizeof *e);
    e->pat = pat;
    for (int i = 0; i < FH_ANT; i++) e->noise_db[i] = noise_db[i];
    e->rho[0] = 0.05f; e->rho[1] = 0.2f; e->rho[2] = 0.6f;
    e->sigma_min_db = FH_SIGMA_MIN_DB;
    for (int n = 0; n < FH_N; n++) {
        const double z = 1 - 2 * (n + 0.5) / FH_N, r = sqrt(1 - z * z), ph = n * 2.399963229728653;
        e->U[n] = fh_v(r * fh_m_cos(ph), r * fh_m_sin(ph), z);
    }
    fh_est_reset(e);
}

static inline double fh_clamp(double x, double lo, double hi) { return x < lo ? lo : x > hi ? hi : x; }

static inline void fh_est_posterior(const fh_filter *f, float post[FH_N]) {
    float mx = f->ell[0];
    for (int n = 1; n < FH_N; n++) if (f->ell[n] > mx) mx = f->ell[n];
    double s = 0;
    for (int n = 0; n < FH_N; n++) { post[n] = (float)fh_m_exp(f->ell[n] - mx); s += post[n]; }
    for (int n = 0; n < FH_N; n++) post[n] = (float)(post[n] / s);
}

static inline void fh_est_push(fh_est *e, const fh_block *b, const fh_r3 *R) {
    const double dt = b->dt;
    /* front end: noise off, gain off, censoring flags */
    double z[FH_ANT], zc[FH_ANT], extra[FH_ANT];
    int kind[FH_ANT];                       /* 0 measured, 1 clipped, 2 at the floor */
    double snr[FH_ANT];
    for (int i = 0; i < FH_ANT; i++) {
        const double raw = b->m_db[i] - b->gain_db, nl = fh_m_exp10(e->noise_db[i] / 10), pl = fh_m_exp10(raw / 10);
        snr[i] = 10 * fh_m_log10(fmax(pl / nl - 1, 1e-3));
        extra[i] = 0;
        if (b->clipped[i]) { kind[i] = 1; zc[i] = b->clip_z; z[i] = zc[i]; }
        else if (pl < 2 * nl) { kind[i] = 2; zc[i] = e->noise_db[i]; z[i] = zc[i]; }
        else { kind[i] = 0; z[i] = 10 * fh_m_log10(pl - nl); const double q = (pl - nl) / nl; extra[i] = (4.34 / q) * (4.34 / q); }
    }
    double s1 = -1e9, s2 = -1e9;
    for (int i = 0; i < FH_ANT; i++) { if (snr[i] > s1) { s2 = s1; s1 = snr[i]; } else if (snr[i] > s2) s2 = snr[i]; }
    e->snr2_db = (float)(e->started ? 0.95 * e->snr2_db + 0.05 * s2 : s2);
    /* independent-look weight: a still scene must not count the same fade a hundred times a second */
    double dtheta = 0;
    if (e->started) {
        const double tr = e->R_prev.m[0] * R->m[0] + e->R_prev.m[1] * R->m[1] + e->R_prev.m[2] * R->m[2]
                        + e->R_prev.m[3] * R->m[3] + e->R_prev.m[4] * R->m[4] + e->R_prev.m[5] * R->m[5]
                        + e->R_prev.m[6] * R->m[6] + e->R_prev.m[7] * R->m[7] + e->R_prev.m[8] * R->m[8];
        dtheta = fh_m_acos(fh_clamp((tr - 1) / 2, -1, 1));
    }
    const int fe = e->front && b->eta_t >= 0;
    const double tau_c = e->moving ? 0.05 : 3.0, eta = fh_clamp(dtheta / (15 * FH_PI / 180) + (fe ? b->eta_t : dt / tau_c), 0.02, 1);
    const double T_mem = e->moving ? 2.0 : 10.0, qs = fe ? b->qs : e->moving ? 4.0 : 0.25;
    const double keep = 1 - dt / T_mem;

    float (*inc)[FH_N] = e->inc, (*A)[FH_N] = e->A, (*Wn)[FH_N] = e->Wn, (*chi)[FH_N] = e->chi;
    float post[FH_BANK][FH_N];
    for (int bk = 0; bk < FH_BANK; bk++) fh_est_posterior(&e->f[bk], post[bk]);

    for (int n = 0; n < FH_N; n++) {
        const fh_v3 v = fh_unrot(R, e->U[n]);
        float gl[FH_ANT], gdb[FH_ANT];
        for (int i = 0; i < FH_ANT; i++) { gdb[i] = fh_pat_lookup(e->pat->g[i], v); gl[i] = fh_pat_lookup(e->pat->gl[i], v); }
        for (int bk = 0; bk < FH_BANK; bk++) {
            const double rho = e->rho[bk], mu = e->f[bk].mu[n], p = e->f[bk].p;
            double W = 0, Asum = 0, B = 0, lnw = 0;
            for (int i = 0; i < FH_ANT; i++) {
                const double fl = rho * e->pat->gbar[i];
                const double pred = 10 * fh_m_log10(gl[i] + fl);
                const double K = gl[i] / fl;
                const double sd = fmax(e->sigma_min_db, 5.6 / sqrt(1 + K));
                double var = sd * sd + FH_PATTERN_VAR_DB2 + e->quant_var_db2 + extra[i];
                double nu = z[i] - pred - mu;
                if (kind[i] == 1) nu = fmax(0, zc[i] - pred - mu);
                else if (kind[i] == 2) nu = fmin(0, zc[i] - pred - mu);
                const double w = 1 / var, lim = 3 * sqrt(var);
                nu = fh_clamp(nu, -lim, lim);
                W += w; Asum += w * nu; B += w * nu * nu; lnw += fh_m_log(w);
            }
            (void)gdb;
            inc[bk][n] = (float)(-0.5 * (B - Asum * Asum / (1 / p + W)) + 0.5 * lnw - 0.5 * fh_m_log(1 + p * W));
            A[bk][n] = (float)Asum; Wn[bk][n] = (float)W;
            chi[bk][n] = (float)(B - Asum * Asum / (1 / p + W));
        }
    }
    int best = 0;
    for (int bk = 0; bk < FH_BANK; bk++) {
        fh_filter *f = &e->f[bk];
        double evs = 0, wbar = 0, mx = -1e30;
        for (int n = 0; n < FH_N; n++) if (inc[bk][n] > mx) mx = inc[bk][n];
        for (int n = 0; n < FH_N; n++) { evs += post[bk][n] * fh_m_exp(inc[bk][n] - mx); wbar += post[bk][n] * Wn[bk][n]; }
        f->ev = (float)((1 - dt / 30) * f->ev + (fh_m_log(evs) + mx) * (e->started ? 1 : 0));
        for (int n = 0; n < FH_N; n++) {
            f->ell[n] = (float)(keep * f->ell[n] + eta * inc[bk][n]);
            f->mu[n] += (float)(eta * A[bk][n] / (1 / f->p + eta * Wn[bk][n]));
        }
        f->p = (float)(1 / (1 / f->p + eta * wbar) + qs * dt);
        if (f->p > 1e4f) f->p = 1e4f;
        if (f->ev > e->f[best].ev) best = bk;
    }
    {
        float po[FH_N]; fh_est_posterior(&e->f[best], po);
        double c = 0;
        for (int n = 0; n < FH_N; n++) c += po[n] * chi[best][n];
        e->chi2 = (float)(0.98 * e->chi2 + 0.02 * c / (FH_ANT - 1));
    }
    e->R_prev = *R;
    e->started = 1;
    e->blocks++;
}

static inline fh_fix fh_est_fix(const fh_est *e) {
    int best = 0;
    for (int b = 1; b < FH_BANK; b++) if (e->f[b].ev > e->f[best].ev) best = b;
    float post[FH_N];
    fh_est_posterior(&e->f[best], post);
    fh_v3 m = fh_v(0, 0, 0);
    double lev = 0;
    for (int n = 0; n < FH_N; n++) { m = fh_add(m, fh_scale(e->U[n], post[n])); lev += post[n] * e->f[best].mu[n]; }
    fh_fix f;
    const double rbar = fmin(fh_norm(m), 0.999999);
    f.dir = fh_unit(m);
    f.az = fh_az(f.dir) * 180 / FH_PI; f.el = fh_el(f.dir) * 180 / FH_PI;
    f.sigma_deg = sqrt(-2 * fh_m_log(rbar)) * 180 / FH_PI;
    if (f.sigma_deg > 180) f.sigma_deg = 180;
    const double qsnr = fh_clamp((e->snr2_db - 3) / 7, 0, 1), qfit = fh_clamp(2 - e->chi2, 0, 1);
    f.conf = 100 * fh_clamp(1 - f.sigma_deg / 60, 0, 1) * qsnr * qfit;
    f.level_z = lev; f.snr2_db = e->snr2_db; f.best = best;
    double near = 0;
    for (int n = 0; n < FH_N; n++) if (fh_angle(e->U[n], f.dir) < 2 * f.sigma_deg * FH_PI / 180) near += post[n];
    f.ambiguous = near < 0.6;
    return f;
}
#endif
