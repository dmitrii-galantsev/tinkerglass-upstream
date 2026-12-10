// SPDX-License-Identifier: AGPL-3.0-or-later
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "fh_engine.h"
#include "fh_calfile.h"
#include "../core/fh_cal.h"
#include "../core/fh_est.h"
#include "../core/fh_range.h"
#include "../core/fh_ring.h"

#define EST_EVERY 10                /* blocks: EST at 10 Hz */
#define RING_EVERY 50
#define POST_EVERY 100
#define SIGNAL_DB 10                /* strongest antenna above the noise: a signal */
#define LOST_US 2000000
#define FIX_IN_DEG 40
#define FIX_OUT_DEG 50
#define NEAR_IN_M 3
#define NEAR_OUT_M 4.5
#define SUSPECT_DB 3
#define SUSPECT_S 30
#define CAL_TURNS 4
#define CAL_CELL_LOOKS 0.5f         /* one pass of a 12 s turn gives a 15 degree cell about one look */
#define WIGGLE_N 500
#define WIGGLE_LAG 100
#define LAG_RATE_DPS 10
#define LAG_TIMEOUT_US 90000000

struct fh_engine {
    fh_cfg cfg, cfg_next;
    fh_log *log;
    char cal_path[512];
    fh_pattern pat;
    fh_est est;
    fh_cal cal;
    fh_calfile cf;
    int has_cal, cal_loaded;
    char cal_text[8192]; int cal_text_n;
    char cal_why[96];

    fh_ring ring; uint16_t ring_looks[FH_RING_N];
    fh_ring_fix ring_fix;
    fh_range_cfg rc;

    fh_fblock last; int have_last;
    fh_r3 R; int have_R; uint64_t att_us;
    double yaw_prev, yaw_rate; int have_yaw;
    uint64_t lvl_us, sig_us;
    uint8_t src_state;
    int mhz;
    int state, had_fix;
    uint32_t blocks;

    float ant_db[4], level_db, peak_db, z[4]; uint64_t peak_us;
    float hist[200]; uint32_t hist_n;
    int8_t trend;
    float dist_m, dist_f; uint8_t band;

    fh_fix fix; int have_fix;
    float alt_u[3], heat_az[FH_RING_N], innov[4], innov_avg[4];
    uint8_t suspect[4];

    fh_rec_blk_s blk[EST_EVERY]; int nblk;

    uint16_t mark_no; uint64_t mark_us; int marked;
    int lag_ms;

    struct {
        int active, phase, turn, nb, verdict, n_front, n_back;
        uint64_t t0;
        float looks[72], beacon_az, beacon_el, rate_dps, resid, split, discr, fb, cover;
        double yaw_acc, yaw_last, front_db, back_db, looks_sum;
        fh_r3 R_prev;
    } cr;
    struct { int active, n; float lvl[WIGGLE_N], yaw[WIGGLE_N]; double yaw0; } wg;
    struct { int active; uint64_t t0; fh_ring ring[2]; double w[2]; int n[2]; } lc;
};

static void put(fh_engine *e, int type, const void *p, int len) {
    if (e->log) fh_log_put_at(e->log, type, e->have_last ? e->last.t_us : 0, p, len);
}

static void txt(fh_engine *e, const char *fmt, ...) {
    char s[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    put(e, FH_REC_TXT, s, n < (int)sizeof s ? n : (int)sizeof s - 1);
}

static void mark(fh_engine *e, int kind) {
    fh_rec_mark m = { ++e->mark_no, (uint8_t)kind, { 1, 0, 0, 0 }, { 0 } };
    if (e->have_last) {
        memcpy(m.q, e->last.q, sizeof m.q);
        for (int i = 0; i < 4; i++) m.block_cdb[i] = (int16_t)lroundf(e->last.mean_db[i] * 100);
    }
    put(e, FH_REC_MARK, &m, sizeof m);
    if (e->log) fh_log_flush(e->log);
    e->mark_us = e->have_last ? e->last.t_us : 0;
    e->marked = 1;
}

static fh_r3 q2r(const float q[4]) {
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    fh_r3 r = { { 1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y),
                  2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
                  2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y) } };
    return r;
}

static double wrap180(double d) { while (d > 180) d -= 360; while (d < -180) d += 360; return d; }

static void est_setup(fh_engine *e) {
    float noise[FH_ANT];
    for (int i = 0; i < FH_ANT; i++) noise[i] = (float)e->cfg.noise_dbm;
    fh_est_init(&e->est, &e->pat, noise);
    e->est.front = 1;
    e->est.quant_var_db2 = (float)FH_QUANT_VAR_DB2;
    e->est.moving = e->cfg.target == FH_TARGET_MOVING;
    if (e->cfg.expert) { e->est.rho[0] = 0.02f; e->est.rho[1] = 0.05f; e->est.rho[2] = 0.2f; }
    e->have_fix = 0;
    memset(e->innov_avg, 0, sizeof e->innov_avg);
    memset(e->suspect, 0, sizeof e->suspect);
}

static void range_setup(fh_engine *e) {
    e->rc = fh_range_default();
    if (e->cfg.tx_power_mw > 0) { e->rc.ptx_dbm = 10 * fh_m_log10(e->cfg.tx_power_mw) + 2; e->rc.sigma_ptx_db = 2; }
    e->rc.n = e->cfg.environment == FH_ENV_INDOOR ? 3.3 : e->cfg.environment == FH_ENV_TREES ? 2.7 : 2.0;
}

static void ring_clear(fh_engine *e) {
    fh_ring_init(&e->ring);
    memset(e->ring_looks, 0, sizeof e->ring_looks);
    memset(&e->ring_fix, 0, sizeof e->ring_fix);
}

static void load_cal(fh_engine *e) {
    e->cal_loaded = 0;
    if (!e->cal_path[0]) return;
    FILE *f = fopen(e->cal_path, "rb");
    if (!f) { snprintf(e->cal_why, sizeof e->cal_why, "none"); return; }
    e->cal_text_n = (int)fread(e->cal_text, 1, sizeof e->cal_text, f);
    fclose(f);
    if (fh_calfile_parse(e->cal_text, e->cal_text_n, &e->cf, e->cal_why, sizeof e->cal_why)) return;
    fh_cal_from_coef((const double (*)[FH_SH_N])e->cf.coef, (const uint8_t (*)[FH_PAT_AZ])e->cf.mask, &e->pat);
    e->cal_loaded = 1;
}

fh_engine *fh_engine_new(void) { return calloc(1, sizeof(fh_engine)); }
void fh_engine_free(fh_engine *e) { free(e); }

void fh_engine_init(fh_engine *e, const fh_cfg *c, const char *cal_path) {
    memset(e, 0, sizeof *e);
    e->cfg = e->cfg_next = *c;
    snprintf(e->cal_path, sizeof e->cal_path, "%s", cal_path ? cal_path : "");
    load_cal(e);
    e->has_cal = e->cal_loaded;
    est_setup(e);
    range_setup(e);
    ring_clear(e);
    e->state = FH_ST_SEARCH;
    e->peak_db = e->level_db = -127;
    e->lag_ms = INT_MIN;
    e->cr.verdict = -1;
}

void fh_engine_set_log(fh_engine *e, fh_log *l) {
    e->log = l;
    if (e->cal_loaded) put(e, FH_REC_CAL, e->cal_text, e->cal_text_n);
    else if (e->cal_path[0]) txt(e, "calibration %s not used: %s", e->cal_path, e->cal_why);
}

void fh_engine_config(fh_engine *e, const fh_cfg *c) { e->cfg_next = *c; }

static void apply_config(fh_engine *e) {
    const int re_est = e->cfg_next.target != e->cfg.target || e->cfg_next.noise_dbm != e->cfg.noise_dbm ||
                       e->cfg_next.expert != e->cfg.expert;
    e->cfg = e->cfg_next;
    if (re_est) est_setup(e);
    range_setup(e);
}

static void check_freq(fh_engine *e) {
    const int ok = e->cal_loaded && (!e->mhz || abs(e->mhz - e->cf.freq_mhz) <= 150);
    if (e->cal_loaded && !ok && e->has_cal) txt(e, "calibration made at %d MHz, channel %d MHz: not used", e->cf.freq_mhz, e->mhz);
    if (ok && !e->has_cal) est_setup(e);
    e->has_cal = ok;
}

static double z_of(const fh_engine *e, double dbm) {
    const double nl = fh_m_exp10(e->cfg.noise_dbm / 10.0), pl = fh_m_exp10(dbm / 10);
    return pl > 2 * nl ? 10 * fh_m_log10(pl - nl) : e->cfg.noise_dbm;
}

static int save_cal(fh_engine *e, const fh_calfile *cf) {
    static char text[sizeof e->cal_text];
    const int n = fh_calfile_format(cf, text, sizeof text);
    if (n < 0) return -1;
    memcpy(e->cal_text, text, (size_t)n); e->cal_text_n = n;
    put(e, FH_REC_CAL, text, n);
    if (!e->cal_path[0]) return 0;
    char tmp[sizeof e->cal_path + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", e->cal_path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const int ok = write(fd, text, (size_t)n) == n && fsync(fd) == 0;
    close(fd);
    if (!ok || rename(tmp, e->cal_path)) { unlink(tmp); return -1; }
    return 0;
}

static void cal_finish(fh_engine *e) {
    e->cr.active = 0;
    if (e->cr.phase == 0 || e->cal.n < 50) { e->cr.verdict = -1; txt(e, "calibration: too few looks (%d)", e->cal.n); mark(e, FH_MARK_CAL_END); return; }
    static fh_pattern np;
    if (fh_cal_solve(&e->cal, &np)) { e->cr.verdict = -1; txt(e, "calibration: the fit failed"); mark(e, FH_MARK_CAL_END); return; }
    int full = 0;
    for (int k = 0; k < 72; k++) full += e->cr.looks[k] >= CAL_CELL_LOOKS;
    e->cr.resid = e->cal.resid_front_db; e->cr.split = e->cal.split_db; e->cr.discr = e->cal.discr_db;
    e->cr.cover = 100.f * full / 72;
    e->cr.fb = e->cr.n_front && e->cr.n_back ? (float)(e->cr.front_db / e->cr.n_front - e->cr.back_db / e->cr.n_back) : 0;
    { const int v = fh_calfile_verdict(e->cr.resid, e->cr.split, e->cr.discr, e->cr.fb, e->cr.cover);   /* 0 fail, 1 usable, 2 pass */
      e->cr.verdict = v == 2 ? 1 : v == 1 ? 2 : -1; }                                                  /* the HUD's: 1 pass, 2 usable, -1 failed, 0 turning */
    txt(e, "calibration: %d looks, resid %.2f split %.2f discr %.2f fb %.2f dB, cover %.0f%%, verdict %d", e->cal.n,
        e->cr.resid, e->cr.split, e->cr.discr, e->cr.fb, e->cr.cover, e->cr.verdict);
    mark(e, FH_MARK_CAL_END);
    if (e->cr.verdict < 1) return;
    fh_calfile cf;
    memset(&cf, 0, sizeof cf);
    cf.version = FH_CALFILE_VERSION; cf.order = FH_SH_L; cf.freq_mhz = e->mhz; cf.looks = (int)lround(e->cr.looks_sum);
    cf.made = (long)time(NULL);
    snprintf(cf.pol, sizeof cf.pol, "?");
    cf.resid = e->cr.resid; cf.split = e->cr.split; cf.discr = e->cr.discr; cf.fb = e->cr.fb; cf.cover = e->cr.cover;
    cf.rho = e->est.rho[0];
    memcpy(cf.coef, e->cal.coef, sizeof cf.coef);
    memcpy(cf.mask, np.mask, sizeof cf.mask);
    if (save_cal(e, &cf)) txt(e, "calibration: could not write %s", e->cal_path);
    e->cf = cf;
    e->pat = np;
    e->cal_loaded = e->has_cal = 1;
    est_setup(e);
}

static void cal_block(fh_engine *e, const fh_fblock *b) {
    const fh_r3 *R = &e->R;
    if (e->cr.phase == 0) return;
    const double yaw = fh_yaw_of(R) * 180 / FH_PI;
    e->cr.yaw_acc += fabs(wrap180(yaw - e->cr.yaw_last));
    e->cr.yaw_last = yaw;
    e->cr.turn = (int)fmin(CAL_TURNS - 1, e->cr.yaw_acc / 360);
    e->cr.rate_dps = (float)(0.9 * e->cr.rate_dps + 0.1 * fabs(e->yaw_rate));
    const fh_v3 v = fh_unrot(R, e->cal.u0);
    e->cr.beacon_az = (float)(fh_az(v) * 180 / FH_PI);
    e->cr.beacon_el = (float)(fh_el(v) * 180 / FH_PI);
    if (fabs(e->cr.beacon_az) < 30) { e->cr.front_db += e->level_db; e->cr.n_front++; }
    else if (fabs(e->cr.beacon_az) > 150) { e->cr.back_db += e->level_db; e->cr.n_back++; }
    if (e->cr.nb++ % 4 == 0) {
        double tr = 0;
        for (int k = 0; k < 9; k++) tr += e->cr.R_prev.m[k] * R->m[k];
        const double eta = fh_clamp(fh_m_acos(fh_clamp((tr - 1) / 2, -1, 1)) / (15 * FH_PI / 180) + b->eta_t, 0, 1);
        double z[FH_ANT];
        int ok = 1;
        const double nl = fh_m_exp10(e->cfg.noise_dbm / 10.0);
        for (int i = 0; i < FH_ANT; i++) {
            const double pl = fh_m_exp10(b->mean_db[i] / 10.0);
            if (pl < 4 * nl) ok = 0; else z[i] = 10 * fh_m_log10(pl - nl);
        }
        if (ok) {
            fh_cal_add(&e->cal, R, (b->t_us - e->cr.t0) * 1e-6, eta, z, e->cr.turn);
            const int s = (int)lround(e->cr.beacon_az / 15 + 24) % 24;
            const int band = e->cr.beacon_el > 15 ? 0 : e->cr.beacon_el < -15 ? 2 : 1;
            float *l = &e->cr.looks[band * 24 + s];
            *l = (float)fmin(4, *l + eta);
            e->cr.looks_sum += eta;
        }
        e->cr.R_prev = *R;
    }
    if (e->cr.yaw_acc >= CAL_TURNS * 360 || e->cal.n >= FH_CAL_MAX) cal_finish(e);
}

static void wiggle_block(fh_engine *e) {
    const double yaw = fh_yaw_of(&e->R) * 180 / FH_PI;
    if (!e->wg.n) e->wg.yaw0 = yaw;
    e->wg.lvl[e->wg.n] = e->level_db;
    e->wg.yaw[e->wg.n] = (float)(e->wg.n ? e->wg.yaw[e->wg.n - 1] + wrap180(yaw - e->wg.yaw0) : 0);
    e->wg.yaw0 = yaw;
    if (++e->wg.n < WIGGLE_N) return;
    e->wg.active = 0;
    mark(e, FH_MARK_WIGGLE_END);
    double best = 0; int bk = 0;
    for (int k = -WIGGLE_LAG; k <= WIGGLE_LAG; k++) {
        double sl = 0, sy = 0, sll = 0, syy = 0, sly = 0; int n = 0;
        for (int i = 0; i < WIGGLE_N; i++) {
            const int j = i - k;
            if (j < 0 || j >= WIGGLE_N) continue;
            const double l = e->wg.lvl[i], y = e->wg.yaw[j];
            sl += l; sy += y; sll += l * l; syy += y * y; sly += l * y; n++;
        }
        const double vl = sll - sl * sl / n, vy = syy - sy * sy / n;
        if (vl <= 1e-9 || vy <= 1e-9) continue;
        const double c = (sly - sl * sy / n) / sqrt(vl * vy);
        if (fabs(c) > fabs(best)) { best = c; bk = k; }
    }
    if (fabs(best) >= 0.5) { e->lag_ms = bk * FH_FRONT_BLOCK_MS; txt(e, "sync wiggle: levels late by %d ms (corr %.2f)", e->lag_ms, best); }
    else txt(e, "sync wiggle: no clear lag (corr %.2f)", best);
}

static void lag_block(fh_engine *e, double total_db) {
    if (e->last.t_us > e->lc.t0 + LAG_TIMEOUT_US) { e->lc.active = 0; txt(e, "lag check: timed out"); return; }
    const int d = e->yaw_rate > LAG_RATE_DPS ? 0 : e->yaw_rate < -LAG_RATE_DPS ? 1 : -1;
    if (d < 0) return;
    fh_ring_push(&e->lc.ring[d], total_db, &e->R);
    e->lc.w[d] += fabs(e->yaw_rate); e->lc.n[d]++;
    const fh_ring_fix a = fh_ring_estimate(&e->lc.ring[0]), b = fh_ring_estimate(&e->lc.ring[1]);
    if (a.bins_seen < FH_RING_N * 3 / 4 || b.bins_seen < FH_RING_N * 3 / 4) return;
    e->lc.active = 0;
    const double w = e->lc.w[0] / e->lc.n[0] + e->lc.w[1] / e->lc.n[1], dz = wrap180(a.az_deg - b.az_deg);
    e->lag_ms = (int)lround(dz / w * 1000);
    mark(e, FH_MARK_LAG_END);
    txt(e, "lag check: levels late by %d ms (bearings %.1f and %.1f at %.0f deg/s)", e->lag_ms, a.az_deg, b.az_deg, w / 2);
}

static void update_fix(fh_engine *e) {
    if (!e->has_cal || !e->est.started || e->cr.active) { e->have_fix = 0; return; }
    e->fix = fh_est_fix(&e->est);
    e->have_fix = 1;
    static float post[FH_N];
    fh_est_posterior(&e->est.f[e->fix.best], post);
    float mx = 0;
    memset(e->heat_az, 0, sizeof e->heat_az);
    fh_v3 alt = fh_v(0, 0, 0);
    double alt_w = 0, best_dot = -2;
    int nbest = 0;
    const double far = fmax(30, 2 * e->fix.sigma_deg) * FH_PI / 180;
    for (int n = 0; n < FH_N; n++) {
        double az = fh_az(e->est.U[n]) * 180 / FH_PI;
        if (az < 0) az += 360;
        const int b = (int)lround(az / 5) % FH_RING_N;
        e->heat_az[b] += post[n];
        const double dt = fh_dot(e->est.U[n], e->fix.dir);
        if (dt > best_dot) { best_dot = dt; nbest = n; }
        if (fh_m_acos(fh_clamp(dt, -1, 1)) > far) { alt = fh_add(alt, fh_scale(e->est.U[n], post[n])); alt_w += post[n]; }
    }
    for (int b = 0; b < FH_RING_N; b++) if (e->heat_az[b] > mx) mx = e->heat_az[b];
    for (int b = 0; b < FH_RING_N; b++) e->heat_az[b] = mx > 0 ? e->heat_az[b] / mx : 0;
    const fh_v3 a = alt_w > 0.05 ? fh_unit(alt) : fh_dir(fh_az(e->fix.dir) + FH_PI, fh_el(e->fix.dir));
    e->alt_u[0] = (float)a.x; e->alt_u[1] = (float)a.y; e->alt_u[2] = (float)a.z;
    const fh_filter *f = &e->est.f[e->fix.best];
    const fh_v3 v = fh_unrot(&e->R, e->est.U[nbest]);
    const double rho = e->est.rho[e->fix.best];
    for (int i = 0; i < FH_ANT; i++) {
        const double pred = 10 * fh_m_log10(fh_pat_lookup(e->pat.gl[i], v) + rho * e->pat.gbar[i]);
        e->innov[i] = (float)(e->z[i] - pred - f->mu[nbest]);
        if (e->fix.conf > 60) e->innov_avg[i] += (float)(EST_EVERY * 0.01 / SUSPECT_S) * (e->innov[i] - e->innov_avg[i]);
        e->suspect[i] = fabsf(e->innov_avg[i]) > SUSPECT_DB;
    }
}

static void update_state(fh_engine *e) {
    const uint64_t t = e->last.t_us;
    int s;
    if (e->cr.active) s = FH_ST_CAL;
    else if (e->src_state == FH_SRC_ST_LATE || e->src_state == FH_SRC_ST_NOCHAN) s = FH_ST_SEARCH;
    else if (!e->lvl_us || t > e->lvl_us + FH_FRONT_GAP_US) s = e->had_fix ? FH_ST_LOST : FH_ST_SEARCH;
    else if (!e->sig_us || t > e->sig_us + LOST_US) s = e->had_fix ? FH_ST_LOST : FH_ST_SEARCH;
    else if (t > e->sig_us) s = e->state == FH_ST_CAL ? FH_ST_SEARCH : e->state;
    else if (!e->has_cal) s = FH_ST_NOCAL;
    else if (e->dist_f <= 3 && (e->dist_m < NEAR_IN_M || (e->state == FH_ST_NEAR && e->dist_m < NEAR_OUT_M))) s = FH_ST_NEAR;
    else if (!e->have_fix) s = FH_ST_TURN;
    else {
        const int was = e->state == FH_ST_FIX || e->state == FH_ST_STALE || e->state == FH_ST_NEAR;
        const int fix = e->fix.sigma_deg < (was ? FIX_OUT_DEG : FIX_IN_DEG);
        s = !fix ? FH_ST_TURN : (e->suspect[0] | e->suspect[1] | e->suspect[2] | e->suspect[3]) ? FH_ST_STALE : FH_ST_FIX;
    }
    if (s == FH_ST_FIX || s == FH_ST_STALE || s == FH_ST_NEAR) e->had_fix = 1;
    if (s == FH_ST_NOCAL || s == FH_ST_CAL) e->had_fix = 0;
    e->state = s;
}

static void emit_est(fh_engine *e) {
    fh_rec_est r;
    memset(&r, 0, sizeof r);
    if (e->have_fix) {
        r.u[0] = (float)e->fix.dir.x; r.u[1] = (float)e->fix.dir.y; r.u[2] = (float)e->fix.dir.z;
        r.sigma_deg = (float)e->fix.sigma_deg; r.conf = (float)e->fix.conf; r.level = (float)e->fix.level_z;
        r.ambiguous = (uint8_t)e->fix.ambiguous; r.best = (uint8_t)e->fix.best;
        for (int b = 0; b < FH_BANK; b++) r.ev[b] = e->est.f[b].ev;
        r.p = e->est.f[e->fix.best].p; r.chi2 = e->est.chi2;
        memcpy(r.innov, e->innov, sizeof r.innov);
    } else r.level = e->level_db;
    r.range_m = e->dist_m; r.range_f = e->dist_f; r.trend = e->trend; r.state = (uint8_t)e->state;
    r.qs = e->last.qs;
    put(e, FH_REC_EST, &r, sizeof r);
}

static void emit_post(fh_engine *e) {
    static fh_rec_post r;
    static float post[FH_N];
    const fh_filter *f = &e->est.f[e->fix.best];
    fh_est_posterior(f, post);
    float mx = 0;
    r.member = (uint8_t)e->fix.best; r.mu_min = f->mu[0]; r.mu_max = f->mu[0];
    for (int n = 0; n < FH_N; n++) {
        if (post[n] > mx) mx = post[n];
        if (f->mu[n] < r.mu_min) r.mu_min = f->mu[n];
        if (f->mu[n] > r.mu_max) r.mu_max = f->mu[n];
    }
    for (int n = 0; n < FH_N; n++) {
        const double v = post[n] > 0 ? 255 + 10 * fh_m_log10(post[n] / mx) * 255 / 40 : 0;
        r.post[n] = (uint8_t)fh_clamp(lround(v), 0, 255);
    }
    put(e, FH_REC_POST, &r, sizeof r);
}

static void emit_ring(fh_engine *e) {
    fh_rec_ring r;
    for (int b = 0; b < FH_RING_N; b++) {
        r.cdb[b] = e->ring.seen[b] ? (int16_t)fh_clamp(lround(e->ring.db[b] * 100), -32767, 32767) : INT16_MIN;
        r.looks[b] = (uint8_t)(e->ring_looks[b] > 255 ? 255 : e->ring_looks[b]);
    }
    r.az_deg = (float)e->ring_fix.az_deg; r.quality = (float)e->ring_fix.quality;
    put(e, FH_REC_RING, &r, sizeof r);
}

static void flush_blk(fh_engine *e) {
    if (!e->nblk) return;
    uint8_t buf[sizeof(fh_rec_blk) + EST_EVERY * sizeof(fh_rec_blk_s)];
    buf[0] = (uint8_t)e->nblk;
    memcpy(buf + 1, e->blk, (size_t)e->nblk * sizeof(fh_rec_blk_s));
    put(e, FH_REC_BLK, buf, 1 + e->nblk * (int)sizeof(fh_rec_blk_s));
    e->nblk = 0;
}

static void add_blk(fh_engine *e, const fh_fblock *b) {
    fh_rec_blk_s *s = &e->blk[e->nblk++];
    s->tick_c = b->tick_c; s->imu_seq = b->imu_seq;
    for (int i = 0; i < 4; i++) {
        s->ant[i].mean_cdb = (int16_t)lroundf(b->mean_db[i] * 100);
        s->ant[i].min = b->mn[i]; s->ant[i].max = b->mx[i];
        s->ant[i].sd_ddb = (uint8_t)fminf(255, lroundf(b->sd_db[i] * 10));
    }
    s->valid = b->valid;
    s->eta_255 = (uint8_t)fminf(255, lroundf(b->eta_t * 255));
    s->r_100 = (int8_t)lroundf(b->r * 100);
    s->s_ddb = (uint8_t)fminf(255, lroundf(b->s * 10));
    if (e->nblk == EST_EVERY) flush_blk(e);
}

void fh_engine_block(fh_engine *e, const fh_fblock *b) {
    const double dt = e->have_last ? fh_clamp(((double)b->t_us - (double)e->last.t_us) * 1e-6, 0.001, 0.05) : 0.01;
    e->last = *b; e->have_last = 1;
    const int lvl = b->valid & FH_FB_LVL, att = !(b->valid & FH_FB_NOIMU);
    if (att) {
        e->R = q2r(b->q); e->have_R = 1; e->att_us = b->t_us;
        const double yaw = fh_yaw_of(&e->R) * 180 / FH_PI;
        if (e->have_yaw) e->yaw_rate = 0.8 * e->yaw_rate + 0.2 * wrap180(yaw - e->yaw_prev) / dt;
        e->yaw_prev = yaw; e->have_yaw = 1;
    }
    const uint8_t src = b->valid & FH_FB_LATE ? FH_SRC_ST_LATE : b->valid & FH_FB_NOCHAN ? FH_SRC_ST_NOCHAN : lvl ? FH_SRC_ST_OK : e->src_state;
    if (src != e->src_state) txt(e, "%s", src == FH_SRC_ST_LATE ? "Radio log late" : src == FH_SRC_ST_NOCHAN ? "No channel" : "Radio levels back");
    e->src_state = src;
    if (b->mhz && b->mhz != e->mhz) {
        if (e->mhz) {
            txt(e, "channel %d MHz", b->mhz);
            ring_clear(e);
            fh_est_reset(&e->est);
            e->had_fix = 0;
        }
        e->mhz = b->mhz;
        check_freq(e);
    }
    add_blk(e, b);
    if (lvl) {
        double lin = 0, mxdb = -200;
        for (int i = 0; i < 4; i++) {
            e->ant_db[i] = b->mean_db[i];
            e->z[i] = (float)z_of(e, b->mean_db[i]);
            lin += fh_m_exp10(b->mean_db[i] / 10.0);
            if (b->mean_db[i] > mxdb) mxdb = b->mean_db[i];
        }
        e->level_db = (float)(10 * fh_m_log10(lin));
        e->lvl_us = b->t_us;
        if (mxdb > e->cfg.noise_dbm + SIGNAL_DB) e->sig_us = b->t_us;
        const uint64_t hold = (uint64_t)e->cfg.peak_hold_s * 1000000;
        if (!hold || e->level_db >= e->peak_db) { e->peak_db = e->level_db; e->peak_us = b->t_us; }
        else if (b->t_us > e->peak_us + hold) e->peak_db = fmaxf(e->level_db, e->peak_db - (float)(2 * dt));
        e->hist[e->hist_n++ % 200] = e->level_db;
        const double lz = e->have_fix ? e->fix.level_z : 10 * fh_m_log10(lin / 4);
        const fh_range rg = fh_range_of(&e->rc, lz, 0);
        e->dist_m = (float)rg.d_m; e->dist_f = (float)rg.factor; e->band = (uint8_t)rg.band;
        if (att) {
            fh_ring_push(&e->ring, e->level_db, &e->R);
            double y = fh_yaw_of(&e->R);
            if (y < 0) y += 2 * FH_PI;
            e->ring_looks[(int)(y / (2 * FH_PI) * FH_RING_N) % FH_RING_N]++;
            if (e->cr.active) cal_block(e, b);
            if (e->wg.active) wiggle_block(e);
            if (e->lc.active) lag_block(e, e->level_db);
            if (e->has_cal && !e->cr.active) {
                fh_block eb;
                memset(&eb, 0, sizeof eb);
                memcpy(eb.m_db, b->mean_db, sizeof eb.m_db);
                eb.dt = (float)dt; eb.eta_t = b->eta_t; eb.qs = b->qs;
                fh_est_push(&e->est, &eb, &e->R);
            }
        }
    }
    e->blocks++;
    if (e->blocks % EST_EVERY == 0) {
        if (e->hist_n >= 200) {
            double a = 0, c = 0;
            for (int k = 0; k < 50; k++) { a += e->hist[(e->hist_n - 1 - k) % 200]; c += e->hist[(e->hist_n - 200 + k) % 200]; }
            const double d = (a - c) / 50;
            e->trend = (int8_t)(d >= 3 ? -2 : d >= 1 ? -1 : d <= -3 ? 2 : d <= -1 ? 1 : 0);
        }
        update_fix(e);
        update_state(e);
        emit_est(e);
    }
    if (e->blocks % RING_EVERY == 0) { e->ring_fix = fh_ring_estimate(&e->ring); emit_ring(e); }
    if (e->blocks % POST_EVERY == 0 && e->have_fix) emit_post(e);
}

void fh_engine_cmd(fh_engine *e, int cmd, int arg) {
    (void)arg;
    switch (cmd) {
    case FH_CMD_MARK: mark(e, FH_MARK_USER); break;
    case FH_CMD_REZERO:
        ring_clear(e);
        e->peak_db = e->level_db;
        break;
    case FH_CMD_CAL_START:
        memset(&e->cr, 0, sizeof e->cr);
        e->cr.active = 1; e->cr.verdict = 0;
        e->state = FH_ST_CAL;
        mark(e, FH_MARK_CAL_START);
        break;
    case FH_CMD_CAL_AIM:
        if (!e->cr.active || !e->have_R) break;
        fh_cal_begin(&e->cal, &e->R);
        e->cr.phase = 1; e->cr.t0 = e->last.t_us; e->cr.R_prev = e->R; e->cr.yaw_last = fh_yaw_of(&e->R) * 180 / FH_PI;
        mark(e, FH_MARK_CAL_AIM);
        break;
    case FH_CMD_CAL_END: if (e->cr.active) cal_finish(e); break;
    case FH_CMD_CAL_CANCEL:
        if (e->cr.active) { e->cr.active = 0; e->cr.verdict = -1; txt(e, "calibration cancelled"); mark(e, FH_MARK_CAL_END); }
        break;
    case FH_CMD_WIGGLE:
        memset(&e->wg, 0, sizeof e->wg);
        e->wg.active = 1;
        mark(e, FH_MARK_WIGGLE_START);
        break;
    case FH_CMD_LAGCHECK:
        memset(&e->lc, 0, sizeof e->lc);
        fh_ring_init(&e->lc.ring[0]); fh_ring_init(&e->lc.ring[1]);
        e->lc.active = 1; e->lc.t0 = e->last.t_us;
        mark(e, FH_MARK_LAG_START);
        break;
    case FH_CMD_CONFIG: apply_config(e); break;
    }
    if (cmd != FH_CMD_CONFIG && cmd != FH_CMD_MARK) update_state(e);
}

void fh_engine_snapshot(const fh_engine *e, fh_hud_in *o) {
    memset(o, 0, sizeof *o);
    o->t_us = e->last.t_us;
    memcpy(o->q, e->have_last ? e->last.q : (const float[4]){ 1, 0, 0, 0 }, sizeof o->q);
    o->state = (uint8_t)e->state; o->has_cal = (uint8_t)e->has_cal;
    o->hub_ok = e->have_R && e->last.t_us < e->att_us + FH_FRONT_NOIMU_US;
    o->src_state = e->src_state;
    if (e->have_fix) {
        o->fix_u[0] = (float)e->fix.dir.x; o->fix_u[1] = (float)e->fix.dir.y; o->fix_u[2] = (float)e->fix.dir.z;
        o->sigma_deg = (float)e->fix.sigma_deg; o->conf = (float)e->fix.conf;
        o->ambiguous = (uint8_t)e->fix.ambiguous; o->best = (uint8_t)e->fix.best;
        memcpy(o->alt_u, e->alt_u, sizeof o->alt_u);
        memcpy(o->heat_az, e->heat_az, sizeof o->heat_az);
    } else {
        o->sigma_deg = 180;
        if (e->ring_fix.bins_seen) {
            const fh_v3 u = fh_dir(e->ring_fix.az_deg * FH_PI / 180, 0);
            o->fix_u[0] = (float)u.x; o->fix_u[1] = (float)u.y; o->fix_u[2] = (float)u.z;
        }
    }
    memcpy(o->ant_db, e->ant_db, sizeof o->ant_db);
    o->level_db = e->level_db; o->peak_db = e->peak_db;
    memcpy(o->suspect, e->suspect, sizeof o->suspect);
    for (int b = 0; b < FH_RING_N; b++) { o->ring_db[b] = e->ring.db[b]; o->ring_seen[b] = e->ring.seen[b]; }
    o->ring_az_deg = (float)e->ring_fix.az_deg; o->ring_quality = (float)e->ring_fix.quality;
    o->dist_m = e->dist_m; o->dist_f = e->dist_f; o->trend = e->trend; o->band = e->band;
    o->mhz = e->mhz; o->mark_no = e->mark_no;
    o->mark_flash = e->marked && e->last.t_us < e->mark_us + 1000000;
    o->lag_ms = e->lag_ms;
    o->cal.active = (uint8_t)e->cr.active; o->cal.turn = (uint8_t)e->cr.turn;
    memcpy(o->cal.looks, e->cr.looks, sizeof o->cal.looks);
    o->cal.beacon_az = e->cr.beacon_az; o->cal.beacon_el = e->cr.beacon_el; o->cal.rate_dps = e->cr.rate_dps;
    o->cal.resid = e->cr.resid; o->cal.split = e->cr.split; o->cal.discr = e->cr.discr; o->cal.fb = e->cr.fb;
    o->cal.cover = e->cr.cover; o->cal.verdict = (int8_t)e->cr.verdict;
}
