// SPDX-License-Identifier: AGPL-3.0-or-later
/* Direction from the four antennas' levels and the head attitude: a grid filter over world directions in which every
 * hypothesis carries its own estimate of the transmitter's level, so the unknown power is marginalised out. A bank of
 * three filters allows for different amounts of scattered power (the diffuse floor that fills the head's shadow); the one
 * the data like best answers. Units: z is dB of power at the antenna port, referred to gain 0. */
#ifndef FH_EST_H
#define FH_EST_H
#include <string.h>
#include "fh_pat.h"

#if defined(__clang__)
#define FH_UNROLL _Pragma("clang loop unroll(full)")
#else
#define FH_UNROLL _Pragma("GCC unroll 16")
#endif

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
    int post_ok, post_bk;           /* post_c is the posterior of f[post_bk] as it stands now */
    float post_c[FH_N];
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
    e->started = 0; e->blocks = 0; e->snr2_db = 0; e->chi2 = 1; e->post_ok = 0;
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
    for (int n = 0; n < FH_N; n += 4) {
        float d[4];
        FH_UNROLL for (int t = 0; t < 4; t++) d[t] = f->ell[n + t] - mx;
        int ok = 1;
        FH_UNROLL for (int t = 0; t < 4; t++) ok &= FH_DM_EXP_OK(d[t]);
        if (ok) {                                                   /* exp(-104) is below half the smallest float */
            double x[4];
            FH_UNROLL for (int t = 0; t < 4; t++) x[t] = fh_dm_exp_nb(d[t] < -104.0f ? -104.0 : d[t]);
            FH_UNROLL for (int t = 0; t < 4; t++) { post[n + t] = d[t] < -104.0f ? 0.0f : (float)x[t]; s += post[n + t]; }
        } else {
            for (int t = 0; t < 4; t++) { post[n + t] = (float)fh_m_exp(d[t]); s += post[n + t]; }
        }
    }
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
    for (int bk = 0; bk < FH_BANK; bk++) {
        if (e->post_ok && e->post_bk == bk) memcpy(post[bk], e->post_c, sizeof post[bk]);
        else fh_est_posterior(&e->f[bk], post[bk]);
    }

    /* What does not depend on the direction: the floor's power per bank member and antenna, and the spread where the
     * pattern is strong enough that the floor sigma_min_db rules (K above kc, with a margin for rounding). The logs,
     * square roots and divisions of one direction are independent: they are gathered into straight-line groups so
     * that an in-order core overlaps them. The *_nb functions need arguments in range; a direction where one is out
     * of range is done again with the guarded ones. */
    const double smin = e->sigma_min_db;
    const double kc = smin > 0 ? ((5.6 / smin) * (5.6 / smin) - 1) * (1 + 1e-9) + 1e-9 : 1e300;
    const double L10 = 0.43429448190325182765;
    double flv[FH_BANK * FH_ANT], gate[FH_BANK * FH_ANT], varc[FH_ANT], wc[FH_ANT], lnwc[FH_ANT];
    int blk_ok = 1;
    for (int i = 0; i < FH_ANT; i++) {
        varc[i] = smin * smin + FH_PATTERN_VAR_DB2 + e->quant_var_db2 + extra[i];
        wc[i] = 1 / varc[i]; lnwc[i] = fh_m_log(wc[i]);
        blk_ok &= FH_DM_LOG_OK(wc[i]);
        for (int bk = 0; bk < FH_BANK; bk++) {
            flv[bk * FH_ANT + i] = (double)e->rho[bk] * e->pat->gbar[i];
            gate[bk * FH_ANT + i] = kc * flv[bk * FH_ANT + i];
        }
    }
    double invp[FH_BANK], pd[FH_BANK];
    for (int bk = 0; bk < FH_BANK; bk++) { pd[bk] = e->f[bk].p; invp[bk] = 1 / pd[bk]; }

    for (int n = 0; n < FH_N; n++) {
        const fh_v3 v = fh_unrot(R, e->U[n]);
        float gl[FH_ANT];
        for (int i = 0; i < FH_ANT; i++) gl[i] = fh_pat_lookup(e->pat->gl[i], v);
        double pred[FH_BANK * FH_ANT], w[FH_BANK * FH_ANT], lw[FH_BANK * FH_ANT], vr[FH_BANK * FH_ANT];
        int ok = blk_ok;
        {
            double x[FH_BANK * FH_ANT];
            FH_UNROLL for (int k = 0; k < FH_BANK * FH_ANT; k++) { x[k] = gl[k % FH_ANT] + flv[k]; ok &= FH_DM_LOG_OK(x[k]); }
            FH_UNROLL for (int k = 0; k < FH_BANK * FH_ANT; k++) pred[k] = 10 * (fh_dm_log_nb(x[k]) * L10);
        }
        int wl[FH_BANK * FH_ANT + 3], nw = 0;
        for (int k = 0; k < FH_BANK * FH_ANT; k++) {
            const int i = k % FH_ANT;
            if (gl[i] > gate[k]) { w[k] = wc[i]; lw[k] = lnwc[i]; vr[k] = varc[i]; }
            else wl[nw++] = k;
        }
        for (int j = nw; j < (nw + 3) / 4 * 4; j++) wl[j] = wl[0];
        for (int j = 0; j < nw; j += 4) {
            double K[4], ex[4], vv[4], wv[4], lv[4];
            FH_UNROLL for (int t = 0; t < 4; t++) { K[t] = gl[wl[j + t] % FH_ANT] / flv[wl[j + t]]; ex[t] = extra[wl[j + t] % FH_ANT]; }
            FH_UNROLL for (int t = 0; t < 4; t++) {
                const double sd = fmax(smin, 5.6 / sqrt(1 + K[t]));
                const double var = sd * sd + FH_PATTERN_VAR_DB2 + e->quant_var_db2 + ex[t];
                vv[t] = var; wv[t] = 1 / var;
                ok &= FH_DM_LOG_OK(wv[t]);
            }
            FH_UNROLL for (int t = 0; t < 4; t++) lv[t] = fh_dm_log_nb(wv[t]);
            for (int t = 0; t < 4 && j + t < nw; t++) { w[wl[j + t]] = wv[t]; lw[wl[j + t]] = lv[t]; vr[wl[j + t]] = vv[t]; }
        }
        double W[FH_BANK], Asum[FH_BANK], B[FH_BANK], lnw[FH_BANK], q[FH_BANK];
        for (int bk = 0; bk < FH_BANK; bk++) {
            const double mu = e->f[bk].mu[n];
            double Wb = 0, Ab = 0, Bb = 0, lb = 0;
            for (int i = 0; i < FH_ANT; i++) {
                const int k = bk * FH_ANT + i;
                double nu = z[i] - pred[k] - mu;
                if (kind[i] == 1) nu = fmax(0, zc[i] - pred[k] - mu);
                else if (kind[i] == 2) nu = fmin(0, zc[i] - pred[k] - mu);
                if (!(nu * nu < 9 * vr[k] * (1 - 1e-9))) nu = fh_clamp(nu, -3 * sqrt(vr[k]), 3 * sqrt(vr[k]));   /* else inside the clamp */
                Wb += w[k]; Ab += w[k] * nu; Bb += w[k] * nu * nu; lb += lw[k];
            }
            W[bk] = Wb; Asum[bk] = Ab; B[bk] = Bb; lnw[bk] = lb; q[bk] = 1 + pd[bk] * Wb;
            ok &= FH_DM_LOG_OK(q[bk]);
        }
        double lq[FH_BANK];
        if (ok) { FH_UNROLL for (int bk = 0; bk < FH_BANK; bk++) lq[bk] = fh_dm_log_nb(q[bk]); }
        else {
            /* out of range somewhere: this direction again with the guarded functions */
            for (int k = 0; k < FH_BANK * FH_ANT; k++) pred[k] = 10 * fh_m_log10(gl[k % FH_ANT] + flv[k]);
            for (int bk = 0; bk < FH_BANK; bk++) {
                const double mu = e->f[bk].mu[n];
                double Wb = 0, Ab = 0, Bb = 0, lb = 0;
                for (int i = 0; i < FH_ANT; i++) {
                    const int k = bk * FH_ANT + i;
                    const double K = gl[i] / flv[k];
                    const double sd = fmax(smin, 5.6 / sqrt(1 + K));
                    const double var = sd * sd + FH_PATTERN_VAR_DB2 + e->quant_var_db2 + extra[i];
                    const double wk = 1 / var, lm = 3 * sqrt(var);
                    double nu = z[i] - pred[k] - mu;
                    if (kind[i] == 1) nu = fmax(0, zc[i] - pred[k] - mu);
                    else if (kind[i] == 2) nu = fmin(0, zc[i] - pred[k] - mu);
                    nu = fh_clamp(nu, -lm, lm);
                    Wb += wk; Ab += wk * nu; Bb += wk * nu * nu; lb += fh_m_log(wk);
                }
                W[bk] = Wb; Asum[bk] = Ab; B[bk] = Bb; lnw[bk] = lb; lq[bk] = fh_m_log(1 + pd[bk] * Wb);
            }
        }
        for (int bk = 0; bk < FH_BANK; bk++) {
            inc[bk][n] = (float)(-0.5 * (B[bk] - Asum[bk] * Asum[bk] / (invp[bk] + W[bk])) + 0.5 * lnw[bk] - 0.5 * lq[bk]);
            A[bk][n] = (float)Asum[bk]; Wn[bk][n] = (float)W[bk];
            chi[bk][n] = (float)(B[bk] - Asum[bk] * Asum[bk] / (invp[bk] + W[bk]));
        }
    }
    int best = 0;
    for (int bk = 0; bk < FH_BANK; bk++) {
        fh_filter *f = &e->f[bk];
        double evs = 0, wbar = 0, mx = -1e30;
        for (int n = 0; n < FH_N; n++) if (inc[bk][n] > mx) mx = inc[bk][n];
        for (int n = 0; n < FH_N; n += 4) {
            double x[4], ex[4];
            int ok = 1;
            FH_UNROLL for (int t = 0; t < 4; t++) { x[t] = inc[bk][n + t] - mx; ok &= FH_DM_EXP_OK(x[t]); }
            if (ok) { FH_UNROLL for (int t = 0; t < 4; t++) ex[t] = fh_dm_exp_nb(x[t]); }
            else for (int t = 0; t < 4; t++) ex[t] = fh_m_exp(x[t]);
            for (int t = 0; t < 4; t++) { evs += post[bk][n + t] * ex[t]; wbar += post[bk][n + t] * Wn[bk][n + t]; }
        }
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
        float *po = e->post_c; fh_est_posterior(&e->f[best], po);
        e->post_ok = 1; e->post_bk = best;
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
