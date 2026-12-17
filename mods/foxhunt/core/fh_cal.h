// SPDX-License-Identifier: AGPL-3.0-or-later
/* "Learn antennas": the user faces a steady beacon, then turns on the spot. Every block gives, for each antenna, the
 * level it read while the beacon was at v (its direction in the head frame). One ridge least squares per antenna fits
 * spherical harmonics to that, and the fit is baked into the table the estimator reads.
 *
 * Scores. In the field one look scatters 4 to 5 dB around any pattern (fading: the same direction a few seconds later
 * reads that differently), so the residual says how rough the place is, not how good the fit is. The fit is judged by
 * what it is for: two fits from interleaved halves of the run each point the other half's levels at the beacon, and
 * the error of that (xerr) is the arrow's error to expect. */
#ifndef FH_CAL_H
#define FH_CAL_H
#include "fh_pat.h"
#include "fh_sh.h"

#define FH_CAL_MAX 4096
#define FH_CAL_HALF_S 0.5           /* longer than a fade lasts while turning, shorter than a 15 degree cell */
#define FH_CAL_XWIN_S 8.0           /* about what the estimator remembers */
#define FH_CAL_XSTEP_S 2.0
#define FH_CAL_XCAP_DB2 144.0       /* (3 x 4 dB)^2: a deep fade counts no more than that */
#define FH_CAL_XLOOKS 2.0           /* a window with fewer looks than this says nothing */

typedef struct {
    fh_r3 R;                        /* the tracker's attitude */
    float t, eta, z[FH_ANT];        /* seconds since the aim, look weight, gain-referred levels */
    uint8_t half, ok;               /* which of the two interleaved halves (FH_CAL_HALF_S chunks) */
} fh_cal_sample;

typedef struct {
    fh_cal_sample s[FH_CAL_MAX];
    int n;
    fh_v3 u0;                       /* the beacon in the tracker's world: where the head pointed at the aim */
    float lambda;                   /* ridge weight per unit of look weight */
    double coef[FH_ANT][FH_SH_N];   /* the fit, filled by fh_cal_solve (what the calibration file stores) */
    /* scores: scatter of one look around the fit, the two half fits' difference, the pattern's spread over directions,
     * the share of the sphere looked at, and the hold-out arrow error (median and worst quarter, degrees of azimuth) */
    float resid_db, split_db, discr_db, cover_pct, xerr_deg, xerr_p75_deg;
    int xwin;
} fh_cal;

static inline void fh_cal_begin(fh_cal *c, const fh_r3 *R_aim) {
    memset(c, 0, sizeof *c);
    c->u0 = fh_rot(R_aim, fh_v(1, 0, 0));
    c->lambda = 0.001f;
}

static inline void fh_cal_add(fh_cal *c, const fh_r3 *R, double t, double eta, const double z[FH_ANT]) {
    if (c->n >= FH_CAL_MAX) return;
    fh_cal_sample *s = &c->s[c->n++];
    s->R = *R; s->t = (float)t; s->eta = (float)eta; s->half = (uint8_t)((long)(t / FH_CAL_HALF_S) & 1); s->ok = 1;
    for (int i = 0; i < FH_ANT; i++) s->z[i] = (float)z[i];
}

/* What the fit may adjust: the tracker's yaw drift (rad/s) and how far the aim was off (rad, azimuth and elevation). */
typedef struct { double drift, daz, del; } fh_cal_par;

static inline fh_v3 fh_cal_v(const fh_cal *c, const fh_cal_sample *s, fh_cal_par q) {
    const double a = q.drift * s->t;
    const fh_v3 u0 = fh_dir(fh_az(c->u0) + q.daz, fh_el(c->u0) + q.del);
    const fh_v3 u = fh_v(fh_m_cos(a) * u0.x - fh_m_sin(a) * u0.y, fh_m_sin(a) * u0.x + fh_m_cos(a) * u0.y, u0.z);
    return fh_unrot(&s->R, u);
}

static inline int fh_chol_solve(double *a, double *b, int n) {         /* a: n x n symmetric, solves in place for b */
    for (int i = 0; i < n; i++)
        for (int j = 0; j <= i; j++) {
            double s = a[i * n + j];
            for (int k = 0; k < j; k++) s -= a[i * n + k] * a[j * n + k];
            if (i == j) { if (s <= 1e-12) return -1; a[i * n + i] = sqrt(s); }
            else a[i * n + j] = s / a[j * n + j];
        }
    for (int i = 0; i < n; i++) { double s = b[i]; for (int k = 0; k < i; k++) s -= a[i * n + k] * b[k]; b[i] = s / a[i * n + i]; }
    for (int i = n - 1; i >= 0; i--) { double s = b[i]; for (int k = i + 1; k < n; k++) s -= a[k * n + i] * b[k]; b[i] = s / a[i * n + i]; }
    return 0;
}

/* Fit coefficients c[i][j] for a drift (rad/s) and the weights wt[k] (Huber factors), over one half (0, 1) or all
 * samples (-1); returns the weighted residual. */
static inline double fh_cal_fit_at(const fh_cal *c, fh_cal_par drift, const float *wt, int half, double coef[FH_ANT][FH_SH_N]) {
    static _Thread_local double ata[FH_SH_N * FH_SH_N], tmp[FH_SH_N * FH_SH_N], atz[FH_ANT][FH_SH_N];
    memset(ata, 0, sizeof ata); memset(atz, 0, sizeof atz);
    double sw = 0;
    for (int k = 0; k < c->n; k++) {
        const fh_cal_sample *s = &c->s[k];
        if (!s->ok || (half >= 0 && s->half != half)) continue;
        double y[FH_SH_N];
        fh_sh_eval(fh_cal_v(c, s, drift), y);
        const double w = s->eta * (wt ? wt[k] : 1);
        sw += w;
        for (int a = 0; a < FH_SH_N; a++) {
            for (int b = 0; b <= a; b++) ata[a * FH_SH_N + b] += w * y[a] * y[b];
            for (int i = 0; i < FH_ANT; i++) atz[i][a] += w * y[a] * s->z[i];
        }
    }
    for (int a = 0; a < FH_SH_N; a++)
        for (int b = 0; b < a; b++) ata[b * FH_SH_N + a] = ata[a * FH_SH_N + b];
    int l = 0;
    for (int a = 0; a < FH_SH_N; a++) { while ((l + 1) * (l + 1) <= a) l++; ata[a * FH_SH_N + a] += c->lambda * sw * (double)l * l * (l + 1) * (l + 1) + 1e-6 * sw; }
    memcpy(tmp, ata, sizeof tmp);
    for (int i = 0; i < FH_ANT; i++) {
        memcpy(tmp, ata, sizeof tmp);
        memcpy(coef[i], atz[i], sizeof coef[i]);
        if (fh_chol_solve(tmp, coef[i], FH_SH_N) < 0) return 1e30;
    }
    double r = 0, rw = 0;
    for (int k = 0; k < c->n; k++) {
        const fh_cal_sample *s = &c->s[k];
        if (!s->ok || (half >= 0 && s->half != half)) continue;
        double y[FH_SH_N];
        fh_sh_eval(fh_cal_v(c, s, drift), y);
        for (int i = 0; i < FH_ANT; i++) {
            double p = 0;
            for (int a = 0; a < FH_SH_N; a++) p += coef[i][a] * y[a];
            const double d = s->z[i] - p;
            r += s->eta * d * d; rw += s->eta;
        }
    }
    return rw > 0 ? sqrt(r / rw) : 1e30;
}

static inline void fh_cal_bake(const double coef[FH_ANT][FH_SH_N], fh_pattern *out) {
    double mean0[FH_PAT_EL][FH_PAT_AZ];
    for (int ie = 0; ie < FH_PAT_EL; ie++)
        for (int ia = 0; ia < FH_PAT_AZ; ia++) {
            double y[FH_SH_N], m = 0, v[FH_ANT];
            fh_sh_eval(fh_dir(ia * FH_PAT_STEP - FH_PI, ie * FH_PAT_STEP - FH_PI / 2), y);
            for (int i = 0; i < FH_ANT; i++) { double p = 0; for (int a = 0; a < FH_SH_N; a++) p += coef[i][a] * y[a]; v[i] = p; m += p; }
            m /= FH_ANT; mean0[ie][ia] = m;
            for (int i = 0; i < FH_ANT; i++) out->g[i][ie][ia] = (float)(v[i] - m);   /* relative to the mean of the four */
        }
    (void)mean0;
    fh_pat_finish(out);
}

/* A pattern from stored coefficients and look mask (the calibration file). */
static inline void fh_cal_from_coef(const double coef[FH_ANT][FH_SH_N], const uint8_t mask[FH_PAT_EL][FH_PAT_AZ], fh_pattern *out) {
    fh_cal_bake(coef, out);
    memcpy(out->mask, mask, sizeof out->mask);
}

/* Weighted look coverage over the sphere in 5 degree cells; returns the share of cells a look reached within 10 degrees. */
static inline void fh_cal_mask(const fh_cal *c, fh_cal_par drift, fh_pattern *out) {
    memset(out->mask, 0, sizeof out->mask);
    for (int k = 0; k < c->n; k++) {
        const fh_v3 v = fh_cal_v(c, &c->s[k], drift);
        const int ia = (int)lround((fh_az(v) + FH_PI) / FH_PAT_STEP), ie = (int)lround((fh_el(v) + FH_PI / 2) / FH_PAT_STEP);
        for (int de = -2; de <= 2; de++)
            for (int da = -2; da <= 2; da++) {
                const int e2 = ie + de, a2 = ia + da;
                if (e2 >= 0 && e2 < FH_PAT_EL && a2 >= 0 && a2 < FH_PAT_AZ) out->mask[e2][a2] = 1;
            }
    }
}

/* The hold-out arrow error: every window of the run is pointed with the pattern fitted to the half it is not in, over
 * the beacon's cone (world azimuths at its elevation), on the levels relative to the mean of the four, as the estimator
 * reads them. pat[h] is the fit to half h. */
static inline void fh_cal_xval(fh_cal *c, const fh_pattern pat[2]) {
    enum { NAZ = 72, NWIN = 128 };
    static _Thread_local float cost[NWIN][NAZ], looks[NWIN], err[NWIN];
    const double az0 = fh_az(c->u0), el0 = fh_el(c->u0), t_end = c->n ? c->s[c->n - 1].t : 0;
    const int wins = t_end > FH_CAL_XWIN_S ? (int)fmin(NWIN, floor((t_end - FH_CAL_XWIN_S) / FH_CAL_XSTEP_S) + 1) : 1;
    fh_v3 u[NAZ];
    for (int j = 0; j < NAZ; j++) u[j] = fh_dir(az0 + (j - NAZ / 2) * (2 * FH_PI / NAZ), el0);
    memset(cost, 0, sizeof cost); memset(looks, 0, sizeof looks);
    for (int k = 0; k < c->n; k++) {
        const fh_cal_sample *s = &c->s[k];
        const fh_pattern *p = &pat[!s->half];
        const double zm = (s->z[0] + s->z[1] + s->z[2] + s->z[3]) / FH_ANT;
        const int w1 = (int)fmin(wins - 1, floor(s->t / FH_CAL_XSTEP_S)), w0 = (int)fmax(0, floor((s->t - FH_CAL_XWIN_S) / FH_CAL_XSTEP_S) + 1);
        float q[NAZ];
        for (int j = 0; j < NAZ; j++) {
            const fh_v3 v = fh_unrot(&s->R, u[j]);
            double d2 = 0;
            for (int i = 0; i < FH_ANT; i++) { const double d = s->z[i] - zm - fh_pat_lookup(p->g[i], v); d2 += fmin(d * d, FH_CAL_XCAP_DB2); }
            q[j] = (float)(s->eta * d2);
        }
        for (int w = w0; w <= w1; w++) {
            for (int j = 0; j < NAZ; j++) cost[w][j] += q[j];
            looks[w] += s->eta;
        }
    }
    int nw = 0;
    for (int w = 0; w < wins; w++) {
        if (looks[w] < FH_CAL_XLOOKS) continue;
        int best = 0;
        for (int j = 1; j < NAZ; j++) if (cost[w][j] < cost[w][best]) best = j;
        err[nw++] = (float)(abs(best - NAZ / 2) * (360.0 / NAZ));
    }
    for (int a = 1; a < nw; a++) { const float x = err[a]; int b = a; while (b > 0 && err[b - 1] > x) { err[b] = err[b - 1]; b--; } err[b] = x; }
    c->xwin = nw;
    c->xerr_deg = nw ? err[nw / 2] : 180;
    c->xerr_p75_deg = nw ? err[nw * 3 / 4] : 180;
}

/* The whole fit: Huber-reweighted least squares with the aim taken as given. (A search for the aim offset or the tracker's
 * drift was tried in simulation: neither is identifiable from 48 s of turns, and each made the pattern worse.) */
static inline int fh_cal_solve(fh_cal *c, fh_pattern *out) {
    static _Thread_local double best[FH_ANT][FH_SH_N];
    static _Thread_local float wt[FH_CAL_MAX];
    const fh_cal_par q = { 0, 0, 0 };
    double bestr = 1e30;
    for (int k = 0; k < c->n; k++) wt[k] = 1;
    for (int pass = 0; pass < 3; pass++) {
        bestr = fh_cal_fit_at(c, q, wt, -1, best);
        if (bestr > 1e29) return -1;
        for (int k = 0; k < c->n; k++) {                      /* Huber at 2.5 dB: a deep fade must not pull the fit */
            double y[FH_SH_N];
            fh_sh_eval(fh_cal_v(c, &c->s[k], q), y);
            double worst = 0;
            for (int i = 0; i < FH_ANT; i++) {
                double p = 0; for (int a = 0; a < FH_SH_N; a++) p += best[i][a] * y[a];
                const double d = fabs(c->s[k].z[i] - p); if (d > worst) worst = d;
            }
            wt[k] = worst <= 2.5 ? 1.f : (float)(2.5 / worst);
        }
    }
    bestr = fh_cal_fit_at(c, q, wt, -1, best);
    memcpy(c->coef, best, sizeof c->coef);
    fh_cal_bake(best, out);
    fh_cal_mask(c, q, out);
    static _Thread_local double ce[FH_ANT][FH_SH_N], co[FH_ANT][FH_SH_N];
    static _Thread_local fh_pattern half[2];
    if (fh_cal_fit_at(c, q, wt, 0, ce) > 1e29 || fh_cal_fit_at(c, q, wt, 1, co) > 1e29) return -1;
    fh_cal_bake(ce, &half[0]); fh_cal_bake(co, &half[1]);
    fh_cal_xval(c, half);
    double sp = 0, spn = 0, dsc = 0, dscn = 0, cov = 0;
    for (int ie = 0; ie < FH_PAT_EL; ie++)
        for (int ia = 0; ia < FH_PAT_AZ - 1; ia++) {
            const double cw = fh_m_cos(ie * FH_PAT_STEP - FH_PI / 2);
            double y[FH_SH_N], ge[FH_ANT], go[FH_ANT], me = 0, mo = 0, mg = 0;
            fh_sh_eval(fh_dir(ia * FH_PAT_STEP - FH_PI, ie * FH_PAT_STEP - FH_PI / 2), y);
            for (int i = 0; i < FH_ANT; i++) {
                ge[i] = go[i] = 0;
                for (int a = 0; a < FH_SH_N; a++) { ge[i] += ce[i][a] * y[a]; go[i] += co[i][a] * y[a]; }
                me += ge[i]; mo += go[i]; mg += out->g[i][ie][ia];
            }
            me /= FH_ANT; mo /= FH_ANT; mg /= FH_ANT;
            if (out->mask[ie][ia]) for (int i = 0; i < FH_ANT; i++) { const double d = (ge[i] - me) - (go[i] - mo); sp += cw * d * d; spn += cw; }
            for (int i = 0; i < FH_ANT; i++) { const double d = out->g[i][ie][ia] - mg; dsc += cw * d * d; dscn += cw; }
            cov += cw * out->mask[ie][ia];
        }
    double cn = 0;
    for (int ie = 0; ie < FH_PAT_EL; ie++) cn += fh_m_cos(ie * FH_PAT_STEP - FH_PI / 2) * (FH_PAT_AZ - 1);
    c->split_db = (float)sqrt(sp / fmax(spn, 1e-9)); c->discr_db = (float)sqrt(dsc / dscn); c->cover_pct = (float)(100 * cov / cn);
    c->resid_db = (float)bestr;
    return 0;
}
#endif
