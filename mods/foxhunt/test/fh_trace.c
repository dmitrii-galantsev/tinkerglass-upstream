/* Writes a simulated hunt as the HUD prototype's trace JSON (hud/proto/TRACE.md). Usage: fh_trace out.json [seed] [seconds] [tx 0|1|2] */
#include <stdio.h>
#include <stdlib.h>
#include "../core/fh_cal.h"
#include "../core/fh_est.h"
#include "../core/fh_range.h"
#include "../core/fh_ring.h"
#include "../sim/fh_sim.h"

static void blk_add(double sum[4], int *n, uint8_t clip[4], const sim_meter *m) {
    if (!m->valid) return;
    for (int i = 0; i < 4; i++) { sum[i] += pow(10, m->db[i] / 10.0); clip[i] |= m->clip[i]; }
    (*n)++;
}

int main(int argc, char **argv) {
    const char *out = argc > 1 ? argv[1] : "trace.json";
    const uint64_t seed = argc > 2 ? (uint64_t)atoll(argv[2]) : 3;
    const double secs = argc > 3 ? atof(argv[3]) : 60;
    const int tk = argc > 4 ? atoi(argv[4]) : 1;
    sim_t head; sim_make_head(&head, seed, getenv("LAYOUT") ? atoi(getenv("LAYOUT")) : 1);
    static fh_pattern pat;
    static fh_cal cal;
    {
        sim_t w = head; sim_meter m; sim_att a; sim_truth tr;
        sim_scene(&w, seed * 31 + 5, SIM_STATIC, SIM_HEAD_CAL);
        double sum[4] = { 0 }; int n = 0; uint8_t clip[4] = { 0 }, started = 0; int nb = 0;
        fh_r3 Rprev; double tprev = 0;
        for (int t = 1; t <= 48000; t++) {
            sim_step(&w, &m, &a, &tr);
            blk_add(sum, &n, clip, &m);
            if (t % 10) continue;
            if (n > 5 && !(++nb % 4)) {
                double z[4]; int ok = 1;
                for (int i = 0; i < 4; i++) {
                    const double raw = 10 * log10(sum[i] / n) - m.gain_db, nl = pow(10, w.noise_dbm / 10), pl = pow(10, raw / 10);
                    if (clip[i] || pl < 4 * nl) ok = 0; else z[i] = 10 * log10(pl - nl);
                }
                if (!started) { fh_cal_begin(&cal, &a.R); started = 1; Rprev = a.R; tprev = t * 1e-3; }
                double tr_ = 0; for (int k = 0; k < 9; k++) tr_ += Rprev.m[k] * a.R.m[k];
                const double eta = fh_clamp(acos(fh_clamp((tr_ - 1) / 2, -1, 1)) / (15 * FH_PI / 180) + (t * 1e-3 - tprev) / 3.0, 0, 1);
                if (ok) fh_cal_add(&cal, &a.R, t * 1e-3, eta, z, (int)(t * 1e-3 / 12));
                Rprev = a.R; tprev = t * 1e-3;
            }
            memset(sum, 0, sizeof sum); n = 0; memset(clip, 0, 4);
        }
        if (fh_cal_solve(&cal, &pat)) { fprintf(stderr, "calibration failed\n"); return 1; }
    }
    sim_t w = head; sim_meter m; sim_att a; sim_truth tr;
    sim_scene(&w, seed * 17 + 3, (sim_tx_kind)tk, SIM_HEAD_LOOK);
    static fh_est e;
    const float noise[4] = { (float)w.noise_dbm, (float)w.noise_dbm, (float)w.noise_dbm, (float)w.noise_dbm };
    fh_est_init(&e, &pat, noise);
    e.moving = tk != 0;
    fh_ring ring; fh_ring_init(&ring);
    fh_range_cfg rc = fh_range_default();
    FILE *f = fopen(out, "w");
    if (!f) { perror(out); return 1; }
    fprintf(f, "{\"meta\":{\"source\":\"fh_trace sim\",\"seed\":%llu,\"tx\":%d,\"fps\":33,\"freq_mhz\":5806,\"bw_mhz\":10,\"range_db\":[-100,-40],\"fix_frame\":\"world\",\"ant_az\":[", (unsigned long long)seed, tk);
    for (int i = 0; i < 4; i++) fprintf(f, "%s%.0f", i ? "," : "", fh_az(w.ant[i].bore) * 180 / FH_PI);
    fprintf(f, "],\"calibration\":{\"pattern_resid_db\":%.2f,\"discr_db\":%.2f,\"cover_pct\":%.0f}},\"frames\":[\n", cal.resid_front_db, cal.discr_db, cal.cover_pct);
    double sum[4] = { 0 }; int n = 0; uint8_t clip[4] = { 0 };
    fh_block b; memset(&b, 0, sizeof b);
    float lvl_hist[300]; int lh = 0, first = 1;
    double peak = -200;
    float heat[72][24]; memset(heat, 0, sizeof heat);
    const int total = (int)(secs * 1000);
    for (int t = 1; t <= total; t++) {
        sim_step(&w, &m, &a, &tr);
        blk_add(sum, &n, clip, &m);
        if (t % 10) continue;
        if (n > 5) {
            for (int i = 0; i < 4; i++) { b.m_db[i] = (float)(10 * log10(sum[i] / n)); b.clipped[i] = clip[i]; }
            b.gain_db = m.gain_db; b.clip_z = (float)(w.clip_level - b.gain_db); b.dt = 0.01f;
            fh_est_push(&e, &b, &a.R);
            double tot = 0;
            for (int i = 0; i < 4; i++) { const double pl = pow(10, (b.m_db[i] - b.gain_db) / 10) - pow(10, w.noise_dbm / 10); if (pl > 0) tot += pl; }
            const double tdb = tot > 0 ? 10 * log10(tot) : -120;
            if (tot > 0) fh_ring_push(&ring, tdb, &a.R);
            lvl_hist[lh++ % 300] = (float)tdb;
            if (tdb > peak) peak = tdb;
            peak -= 0.002;
        }
        memset(sum, 0, sizeof sum); n = 0; memset(clip, 0, 4);
        if (t % 30) continue;
        const fh_fix fx = fh_est_fix(&e);
        const fh_range rg = fh_range_of(&rc, fx.level_z, 0);
        const double yaw = atan2(a.R.m[3], a.R.m[0]) * 180 / FH_PI, pitch = asin(fh_clamp(-a.R.m[6], -1, 1)) * 180 / FH_PI, roll = atan2(a.R.m[7], a.R.m[8]) * 180 / FH_PI;
        const char *state = e.snr2_db < 3 ? "SEARCH" : fx.sigma_deg > 45 ? "TURN" : "FIX";
        double slope = 0;
        if (lh > 150) slope = (lvl_hist[(lh - 1) % 300] - lvl_hist[(lh - 151) % 300]) / 1.5;
        const double cd = cos(w.drift), sd = sin(w.drift);
        const fh_v3 want = fh_unit(fh_v(cd * tr.dir.x - sd * tr.dir.y, sd * tr.dir.x + cd * tr.dir.y, tr.dir.z));
        const int emit_heat = (t % 600) < 30;
        if (emit_heat) {
            float post[FH_N]; fh_est_posterior(&e.f[fx.best], post);
            double paz[72] = { 0 };
            for (int k = 0; k < FH_N; k++) { double ad = fh_az(e.U[k]) * 180 / FH_PI; if (ad < 0) ad += 360; int bz = (int)(ad / 5 + 0.5) % 72; paz[bz] += post[k]; }
            const double sx = log10(rg.factor);
            for (int bz = 0; bz < 72; bz++)
                for (int j = 0; j < 24; j++) {
                    const double xj = log10(3) + (j + 0.5) / 24.0 * 3, z = (xj - log10(rg.d_m)) / fmax(sx, 0.05);
                    const double v = paz[bz] * exp(-0.5 * z * z);
                    heat[bz][j] = (float)fmax(heat[bz][j] * 0.9, v);
                }
        }
        if (getenv("FH_DEBUG") && t % 3000 == 0) fprintf(stderr, "t=%.1f snr2=%.1f chi2=%.2f sigma=%.1f conf=%.0f best=%d\n", t * 1e-3, e.snr2_db, e.chi2, fx.sigma_deg, fx.conf, fx.best);
        fprintf(f, "%s{\"t\":%.2f,\"head\":{\"yaw\":%.1f,\"pitch\":%.1f,\"roll\":%.1f},\"fix\":{\"az\":%.1f,\"el\":%.1f,\"sigma_deg\":%.1f,\"conf\":%.0f,\"state\":\"%s\",\"ambiguous\":%s},",
                first ? "" : ",\n", t * 1e-3, yaw, pitch, roll, fx.az, fx.el, fx.sigma_deg, fx.conf, state, fx.ambiguous ? "true" : "false");
        first = 0;
        fprintf(f, "\"dist\":{\"m\":%.0f,\"f\":%.2f,\"trend\":%d,\"band\":\"%s\"},\"ant\":[%.1f,%.1f,%.1f,%.1f],\"clip\":[%d,%d,%d,%d],\"gain_db\":%.0f,\"level_db\":%.1f,\"peak_db\":%.1f,",
                rg.d_m, rg.factor, slope > 0.5 ? -1 : slope < -0.5 ? 1 : 0, rg.band == 0 ? "vnear" : rg.band == 1 ? "near" : rg.band == 2 ? "mid" : "far",
                m.db[0] - m.gain_db, m.db[1] - m.gain_db, m.db[2] - m.gain_db, m.db[3] - m.gain_db, m.clip[0], m.clip[1], m.clip[2], m.clip[3], m.gain_db, lh ? lvl_hist[(lh - 1) % 300] : -120, peak);
        fprintf(f, "\"ring\":[");
        for (int k = 0; k < 72; k++) { if (ring.seen[k]) fprintf(f, "%s%.1f", k ? "," : "", ring.db[k]); else fprintf(f, "%snull", k ? "," : ""); }
        fprintf(f, "]");
        if (emit_heat) {
            fprintf(f, ",\"heat\":[");
            for (int bz = 0; bz < 72; bz++) { fprintf(f, "%s[", bz ? "," : ""); for (int j = 0; j < 24; j++) fprintf(f, "%s%.2f", j ? "," : "", fmin(1.0, heat[bz][j])); fprintf(f, "]"); }
            fprintf(f, "]");
        }
        fprintf(f, ",\"truth\":{\"az\":%.1f,\"el\":%.1f,\"dist_m\":%.0f}", fh_az(want) * 180 / FH_PI, fh_el(want) * 180 / FH_PI, tr.dist);
        fprintf(f, "}");
    }
    fprintf(f, "\n]}\n");
    fclose(f);
    return 0;
}
