/* The estimator in the simulated world: calibration, then hunts. Usage: fh_eval [seeds] [run_s] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/fh_cal.h"
#include "../core/fh_est.h"
#include "../core/fh_range.h"
#include "../core/fh_ring.h"
#include "../sim/fh_sim.h"

typedef struct { fh_pattern oracle, cal, prior; fh_cal *c; double cal_resid, discr, split, cover; int ok; } world_t;

static void oracle_table(const sim_t *w, fh_pattern *p) {
    for (int ie = 0; ie < FH_PAT_EL; ie++)
        for (int ia = 0; ia < FH_PAT_AZ; ia++) {
            double g[4], m = 0;
            for (int i = 0; i < 4; i++) { g[i] = sim_pattern_db(w, i, fh_dir(ia * FH_PAT_STEP - FH_PI, ie * FH_PAT_STEP - FH_PI / 2)); m += g[i]; }
            for (int i = 0; i < 4; i++) p->g[i][ie][ia] = (float)(g[i] - m / 4);
        }
    fh_pat_finish(p);
}
static void prior_table(fh_pattern *p, int layout) {
    /* what the mod would ship before a calibration: layout 0, four corner lobes; layout 1, two forward patches and two broad top lobes
     * (but the chains are shuffled in the world, so the prior is as wrong about which is which as it would be on the real goggles) */
    for (int i = 0; i < 4; i++) {
        fh_v3 b; double pw, fl;
        if (layout == 0) { const double az[4] = { 45, -45, 135, -135 }; b = fh_dir(az[i] * FH_PI / 180, 0); pw = 1.5; fl = 0.06; }
        else if (i < 2) { b = fh_dir((i % 2 ? 20 : -20) * FH_PI / 180, 0); pw = 2.2; fl = 0.05; }
        else { b = fh_unit(fh_v(0, i % 2 ? 0.6 : -0.6, -0.8)); pw = 0.4; fl = 0.25; }
        for (int ie = 0; ie < FH_PAT_EL; ie++)
            for (int ia = 0; ia < FH_PAT_AZ; ia++) {
                const double c = fh_dot(b, fh_dir(ia * FH_PAT_STEP - FH_PI, ie * FH_PAT_STEP - FH_PI / 2));
                p->g[i][ie][ia] = (float)(10 * log10(fl + (1 - fl) * pow((1 + c) / 2, pw)));
            }
    }
    for (int ie = 0; ie < FH_PAT_EL; ie++)
        for (int ia = 0; ia < FH_PAT_AZ; ia++) {
            double m = 0; for (int i = 0; i < 4; i++) m += p->g[i][ie][ia];
            for (int i = 0; i < 4; i++) p->g[i][ie][ia] -= (float)(m / 4);
        }
    fh_pat_finish(p);
}

typedef struct { double sum[4]; int n; } blk_acc;
static int block(sim_t *w, blk_acc *a, fh_block *b, const sim_meter *m, int t, fh_r3 *R, const sim_att *att) {
    if (m->valid) { for (int i = 0; i < 4; i++) a->sum[i] += pow(10, m->db[i] / 10.0); a->n++; for (int i = 0; i < 4; i++) b->clipped[i] |= m->clip[i]; b->gain_db = m->gain_db; }
    if (t % 10) return 0;
    int ok = a->n > 5;
    if (ok) { for (int i = 0; i < 4; i++) b->m_db[i] = (float)(10 * log10(a->sum[i] / a->n)); b->clip_z = (float)(w->clip_level - b->gain_db); b->dt = 0.01f; *R = att->R; }
    memset(a, 0, sizeof *a);
    return ok;
}

static void calibrate(world_t *W, const sim_t *head, uint64_t seed) {
    sim_t w = *head; sim_meter m; sim_att a; sim_truth tr;
    sim_scene(&w, seed * 31 + 5, SIM_STATIC, SIM_HEAD_CAL);
    fh_cal *c = W->c;
    blk_acc acc = { { 0 }, 0 };
    fh_block b; memset(&b, 0, sizeof b);
    fh_r3 R, Rprev = fh_ypr(0, 0, 0), Rpre; int started = 0, nb = 0;
    double tprev = 0;
    float noise = (float)w.noise_dbm;
    for (int t = 1; t <= 48000; t++) {
        sim_step(&w, &m, &a, &tr);
        if (!block(&w, &acc, &b, &m, t, &R, &a)) { if (t % 10 == 0) memset(b.clipped, 0, 4); continue; }
        if (!started) { fh_cal_begin(c, &R); started = 1; Rprev = R; tprev = t * 1e-3; }
        if (++nb % 4) { memset(b.clipped, 0, 4); continue; }
        Rpre = Rprev;
        const double tr_ = Rpre.m[0] * R.m[0] + Rpre.m[1] * R.m[1] + Rpre.m[2] * R.m[2] + Rpre.m[3] * R.m[3] + Rpre.m[4] * R.m[4] + Rpre.m[5] * R.m[5] + Rpre.m[6] * R.m[6] + Rpre.m[7] * R.m[7] + Rpre.m[8] * R.m[8];
        const double dth = acos(fh_clamp((tr_ - 1) / 2, -1, 1)), dt = t * 1e-3 - tprev;
        const double eta = fh_clamp(dth / (15 * FH_PI / 180) + dt / 3.0, 0.0, 1);
        double z[4]; int ok = 1;
        for (int i = 0; i < 4; i++) {
            const double raw = b.m_db[i] - b.gain_db, nl = pow(10, noise / 10), pl = pow(10, raw / 10);
            if (b.clipped[i] || pl < 4 * nl) ok = 0; else z[i] = 10 * log10(pl - nl);
        }
        if (ok) fh_cal_add(c, &R, t * 1e-3, eta, z, (int)(t * 1e-3 / 12));
        Rprev = R; tprev = t * 1e-3;
        memset(b.clipped, 0, 4);
    }
    if (getenv("LAMBDA")) c->lambda = (float)atof(getenv("LAMBDA"));
    W->ok = fh_cal_solve(c, &W->cal) == 0;
    W->discr = c->discr_db; W->split = c->split_db; W->cover = c->cover_pct; W->cal_resid = c->resid_front_db;
}

typedef struct { double err[8], az[8]; int in1, in2, wrong, samples; double ring[2], ringq[2], rng; } res_t;
static const double MARKS[] = { 3, 6, 10, 15, 20, 30 };
#define NM 6

static void hunt(const sim_t *head, const fh_pattern *pat, uint64_t seed, sim_tx_kind tk, int hk, double run_s, res_t *r, int moving) {
    sim_t w = *head; sim_meter m; sim_att a; sim_truth tr;
    sim_scene(&w, seed * 17 + 3 + tk * 5 + hk, tk, hk);
    fh_est *e = malloc(sizeof *e);
    float noise[4] = { (float)w.noise_dbm, (float)w.noise_dbm, (float)w.noise_dbm, (float)w.noise_dbm };
    fh_est_init(e, pat, noise);
    e->moving = moving;
    blk_acc acc = { { 0 }, 0 };
    fh_block b; memset(&b, 0, sizeof b);
    fh_r3 R;
    int mk = 0;
    const int total = (int)(run_s * 1000);
    memset(r, 0, sizeof *r);
    fh_ring ring; fh_ring_init(&ring);
    int rk = 0;
    for (int t = 1; t <= total; t++) {
        sim_step(&w, &m, &a, &tr);
        if (block(&w, &acc, &b, &m, t, &R, &a)) {
            fh_est_push(e, &b, &R);
            double tot = 0;
            for (int i = 0; i < 4; i++) { const double pl = pow(10, (b.m_db[i] - b.gain_db) / 10) - pow(10, w.noise_dbm / 10); if (pl > 0) tot += pl; }
            if (tot > 0) fh_ring_push(&ring, 10 * log10(tot), &R);
        }
        if (t % 10 == 0) memset(b.clipped, 0, 4);
        const double cd = cos(w.drift), sd = sin(w.drift);
        const fh_v3 want = fh_unit(fh_v(cd * tr.dir.x - sd * tr.dir.y, sd * tr.dir.x + cd * tr.dir.y, tr.dir.z));
        if (t % 500 == 0 && t >= 3000) {
            const fh_fix f = fh_est_fix(e);
            const double err = fh_angle(f.dir, want) * 180 / FH_PI;
            r->samples++;
            r->in1 += err <= f.sigma_deg; r->in2 += err <= 2 * f.sigma_deg;
            r->wrong += f.conf >= 70 && err > 45;
        }
        if (rk < 2 && t == (int)((rk ? 30 : 15) * 1000) && t <= total) {
            const fh_ring_fix rf = fh_ring_estimate(&ring);
            double da = rf.az_deg - fh_az(want) * 180 / FH_PI; while (da > 180) da -= 360; while (da < -180) da += 360;
            r->ring[rk] = fabs(da); r->ringq[rk] = rf.quality; rk++;
        }
        if (t == total) {
            const fh_fix f = fh_est_fix(e);
            const fh_range_cfg rc = fh_range_default();
            const fh_range rg = fh_range_of(&rc, f.level_z, 0);
            r->rng = log10(rg.d_m / tr.dist);
        }
        if (mk < NM && t == (int)(MARKS[mk] * 1000)) {
            const fh_fix f = fh_est_fix(e);
            r->err[mk] = fh_angle(f.dir, want) * 180 / FH_PI;
            double da = f.az - fh_az(want) * 180 / FH_PI; while (da > 180) da -= 360; while (da < -180) da += 360;
            r->az[mk] = fabs(da);
            mk++;
        }
    }
    free(e);
}

static int cmp(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static double pct(double *v, int n, double p) { qsort(v, n, sizeof *v, cmp); return v[(int)(p * (n - 1))]; }

int main(int argc, char **argv) {
    const int seeds = argc > 1 ? atoi(argv[1]) : 8;
    const double run_s = argc > 2 ? atof(argv[2]) : 30;
    const int check = argc > 3 && !strcmp(argv[3], "check");
    int fails = 0;
    static world_t W[64];
    static sim_t head[64];
    #pragma omp parallel for schedule(dynamic)
    for (int s = 0; s < seeds; s++) {
        sim_make_head(&head[s], 500 + s, getenv("LAYOUT") ? atoi(getenv("LAYOUT")) : 0);
        if (getenv("SHADOW")) head[s].head_shadow_db = atof(getenv("SHADOW"));
        oracle_table(&head[s], &W[s].oracle);
        prior_table(&W[s].prior, getenv("LAYOUT") ? atoi(getenv("LAYOUT")) : 0);
        W[s].c = malloc(sizeof(fh_cal));
        calibrate(&W[s], &head[s], 500 + s);
    }
    { double d[64], dsc[64], sp[64], cv[64]; int n = 0;
      for (int s = 0; s < seeds; s++) { if (!W[s].ok) continue;
        double e = 0, cnt = 0;
        for (int ie = 0; ie < FH_PAT_EL; ie++) for (int ia = 0; ia < FH_PAT_AZ; ia++) if (W[s].cal.mask[ie][ia]) for (int i = 0; i < 4; i++) { const double dd = W[s].cal.g[i][ie][ia] - W[s].oracle.g[i][ie][ia]; e += dd * dd; cnt++; }
        d[n] = sqrt(e / cnt); dsc[n] = W[s].discr; sp[n] = W[s].split; cv[n] = W[s].cover; n++; }
      printf("calibration (%d worlds): pattern error vs truth p50 %.2f p90 %.2f dB | resid %.2f | split %.2f | discr %.2f dB | cover %.0f%%\n", n,
             pct(d, n, 0.5), pct(d, n, 0.9), W[0].cal_resid, pct(sp, n, 0.5), pct(dsc, n, 0.5), pct(cv, n, 0.5));
      if (n < seeds) { printf("FAIL: %d of %d calibrations did not solve\n", seeds - n, seeds); fails++; }
      if (check && pct(d, n, 0.9) > 2.0) { printf("FAIL: calibrated pattern error p90 %.2f dB (limit 2.0)\n", pct(d, n, 0.9)); fails++; } }
    const char *tn[] = { "static", "walking", "flying" }, *hn[] = { "scan", "look", "still" }, *mn[] = { "oracle", "calibrated", "prior" };
    for (int tk = 0; tk < 3; tk++)
        for (int hk = 0; hk < 3; hk++) {
            if (hk == 2 && tk != 0) continue;
            if (check && (hk != 0 || tk == 2)) continue;
            for (int mode = 0; mode < 3; mode++) {
                if (check && mode == 0) continue;
                static res_t R[64];
                #pragma omp parallel for schedule(dynamic)
                for (int s = 0; s < seeds; s++) {
                    const fh_pattern *p = mode == 0 ? &W[s].oracle : mode == 1 ? &W[s].cal : &W[s].prior;
                    hunt(&head[s], p, 500 + s, (sim_tx_kind)tk, hk, run_s, &R[s], tk != 0);
                }
                printf("%-9s %-7s/%-5s", mn[mode], tn[tk], hn[hk]);
                for (int k = 0; k < NM; k++) { double v[64]; for (int s = 0; s < seeds; s++) v[s] = R[s].err[k]; printf(" %3.0fs %5.1f/%5.1f", MARKS[k], pct(v, seeds, 0.5), pct(v, seeds, 0.9)); }
                int i1 = 0, i2 = 0, wr = 0, sm = 0; for (int s = 0; s < seeds; s++) { i1 += R[s].in1; i2 += R[s].in2; wr += R[s].wrong; sm += R[s].samples; }
                printf(" | 1sig %3.0f%% 2sig %3.0f%% wrong %3.0f%%\n", 100.0 * i1 / sm, 100.0 * i2 / sm, 100.0 * wr / sm);
                if (check && mode == 1) {
                    double v[64]; int i2 = 0, sm = 0;
                    for (int s = 0; s < seeds; s++) { v[s] = R[s].err[3]; i2 += R[s].in2; sm += R[s].samples; }
                    const double med = pct(v, seeds, 0.5);
                    if (med > 16) { printf("FAIL: %s/%s calibrated median %.1f deg at 15 s (limit 16)\n", tn[tk], hn[hk], med); fails++; }
                    if (100.0 * i2 / sm < 55) { printf("FAIL: %s/%s 2-sigma cone holds the truth %.0f%% of the time (limit 55, few seeds)\n", tn[tk], hn[hk], 100.0 * i2 / sm); fails++; }
                }
                if (mode == 1) {
                    double v1[64], v2[64], v3[64]; for (int s = 0; s < seeds; s++) { v1[s] = R[s].ring[0]; v2[s] = R[s].ring[1]; v3[s] = fabs(R[s].rng); }
                    printf("          day-one ring bearing error 15s p50 %.1f p90 %.1f | 30s p50 %.1f p90 %.1f | range factor (uncalibrated, 25 mW assumed) p50 x%.2f p90 x%.2f\n", pct(v1, seeds, 0.5), pct(v1, seeds, 0.9), pct(v2, seeds, 0.5), pct(v2, seeds, 0.9), pow(10, pct(v3, seeds, 0.5)), pow(10, pct(v3, seeds, 0.9)));
                }
                fflush(stdout);
            }
        }
    if (check) { puts(fails ? "fox hunt core: FAILED" : "fox hunt core: ok"); return fails != 0; }
}
