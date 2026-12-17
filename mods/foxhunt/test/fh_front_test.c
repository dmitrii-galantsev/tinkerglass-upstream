// SPDX-License-Identifier: AGPL-3.0-or-later
/* fh_front on synthetic streams: a log written late and in bursts, IMU samples with arrival jitter, both counters
 * wrapping. Blocks must land on the IMU's true times, eta_t must follow the measured correlation, and -127 lanes and
 * channel hops must invalidate. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../engine/fh_front.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } else { printf("PASS "); printf(__VA_ARGS__); puts(""); } } while (0)

static uint64_t rs = 88172645463325252ull;
static double ru(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (double)(rs >> 11) / 9007199254740992.0; }
static double rn(void) { return sqrt(-2 * log(ru() + 1e-12)) * cos(2 * M_PI * ru()); }

#define T0 5000000000ull
#define TICK0 65000u
#define MCU0 (0xffffffffu - 4000000u)

enum { LV_QUIET, LV_AR1, LV_DEAD };

typedef struct {
    int kind;
    double ar[4];
    int dead_from, dead_to;             /* ms during which antenna 2 reads -127 */
} gen;

static void level_at(gen *g, int k, int8_t out[4]) {
    for (int i = 0; i < 4; i++) {
        double v;
        if (g->kind == LV_QUIET) v = -55 - i + (ru() < 0.2 ? -1 : 0);
        else {
            g->ar[i] = 0.9842 * g->ar[i] + sqrt(1 - 0.9842 * 0.9842) * 6 * rn();
            v = -60 + g->ar[i];
        }
        int d = (int)lround(v);
        if (d < -126) d = -126;
        if (d > 0) d = 0;
        out[i] = (int8_t)d;
    }
    if (k >= g->dead_from && k < g->dead_to) out[2] = -127;
}

typedef struct { fh_fblock b; double t_true; } got_t;

/* runs `secs` of the two streams through a front end; returns blocks in *out */
static int run(gen *g, double secs, int align_ms, got_t **out, int hops_at_ms) {
    static fh_front f;
    fh_front_init(&f, align_ms);
    const int total = (int)(secs * 1000);
    int8_t (*lv)[4] = malloc(sizeof *lv * (total + 1));
    for (int k = 0; k <= total; k++) level_at(g, k, lv[k]);
    int nb = 0, cap = total / 5 + 100;
    got_t *res = calloc(cap, sizeof *res);
    double flush_next = 50, poll_next = 20 + 7.3 * ru();
    int flushed = 0, read_to = 0;
    double imu_t = 3.3;
    uint32_t seq = 0;
    int hops = 0;
    typedef struct { double t_true, hub; } pend;
    pend imu_q[64]; int qn = 0;
    double hub_prev = 0;
    fh_s2w_level buf[4096];
    for (int ms = 0; ms <= total + 4000; ms++) {
        while (imu_t <= ms && imu_t <= total) {
            const double jit = 0.2 + (ru() < 0.05 ? 3 + 10 * ru() : -log(ru() + 1e-12) * 0.8);
            hub_prev = fmax(hub_prev + 0.05, imu_t + jit);         /* the hub delivers in order */
            imu_q[qn++] = (pend){ imu_t, hub_prev };
            imu_t += 10;
        }
        for (int i = 0; i < qn;) {
            if (imu_q[i].hub <= ms) {
                const double tt = imu_q[i].t_true;
                const float q[4] = { 1, 0, 0, 0 };
                fh_front_imu(&f, seq++, T0 + (uint64_t)llround(imu_q[i].hub * 1000), (uint32_t)(MCU0 + (uint64_t)llround(tt * 1000)), q);
                memmove(&imu_q[i], &imu_q[i + 1], sizeof *imu_q * (size_t)(qn - i - 1)); qn--;
            } else i++;
        }
        if (ms >= flush_next) {
            flushed = ms < total ? ms : total;
            flush_next += ru() < 0.03 ? 1000 + 500 * ru() : 20 + 280 * ru();
        }
        if (ms >= poll_next) {
            int n = 0;
            while (read_to < flushed && n < 4096) {
                read_to++;
                buf[n].tick = (uint16_t)(TICK0 + read_to);
                memcpy(buf[n].dbm, lv[read_to], 4);
                buf[n].mask = 0;
                n++;
            }
            if (hops_at_ms && ms >= hops_at_ms && hops < 2) { fh_front_channel(&f, hops ? 5695 : 5735, T0 + (uint64_t)ms * 1000); hops++; }
            else if (ms < 30) fh_front_channel(&f, 5695, T0 + (uint64_t)ms * 1000);
            const double rd = 0.03 + 0.17 * ru();
            fh_front_levels(&f, buf, n, T0 + (uint64_t)llround((poll_next + rd) * 1000));
            poll_next += 20 + 0.5 * ru();
        }
        fh_fblock b;
        while (fh_front_next(&f, &b)) {
            if (nb == cap) break;
            res[nb].b = b;
            res[nb].t_true = -1;
            if (!(b.valid & FH_FB_NOIMU)) res[nb].t_true = 3.3 + 10.0 * b.imu_seq;
            nb++;
        }
    }
    free(lv);
    *out = res;
    return nb;
}

int main(void) {
    gen g;
    got_t *r;

    memset(&g, 0, sizeof g); g.kind = LV_QUIET;
    int n = run(&g, 40, 0, &r, 0);
    int late = 0, bad_t = 0, bad_tick = 0, checked = 0, nonzero_eta = 0, noimu = 0;
    double worst_t = 0, worst_tick = 0;
    for (int i = 0; i < n; i++) {
        if (r[i].b.valid & FH_FB_NOIMU) { noimu++; continue; }
        if (!(r[i].b.valid & FH_FB_LVL)) { late += r[i].t_true > 20; continue; }
        if (r[i].t_true < 10000) continue;
        checked++;
        const double et = fabs((double)r[i].b.t_us - (T0 + r[i].t_true * 1000)) / 1000;
        const double ek = fabs(((double)r[i].b.tick_c - TICK0) - r[i].t_true);
        if (et > worst_t) worst_t = et;
        if (ek > worst_tick) worst_tick = ek;
        bad_t += et > 1; bad_tick += ek > 1;
        nonzero_eta += r[i].b.eta_t != 0;
    }
    CHECK(n > 3900 && late == 0 && noimu == 0, "quiet run: %d blocks, %d not valid, %d without attitude", n, late, noimu);
    CHECK(checked > 2900 && bad_t == 0, "block times on the IMU's true times: worst %.3f ms over %d blocks", worst_t, checked);
    CHECK(bad_tick == 0, "block centre tick within 1 ms of the IMU sample (ticks and the MCU clock wrapped): worst %.3f ms", worst_tick);
    CHECK(nonzero_eta == 0, "a quiet scene gives eta_t 0 (%d blocks did not)", nonzero_eta);
    {
        const fh_fblock *b = &r[n - 1].b;
        CHECK(fabsf(b->mean_db[0] + 55.2f) < 0.3f && b->mn[0] <= b->mx[0] && b->sd_db[0] < 0.6f && b->mhz == 5695,
              "block statistics: mean %.2f sd %.2f min %d max %d mhz %d", b->mean_db[0], b->sd_db[0], b->mn[0], b->mx[0], b->mhz);
        CHECK(b->qs <= 0.02f, "quiet level process noise %.4f dB^2/s", b->qs);
    }
    free(r);

    memset(&g, 0, sizeof g); g.kind = LV_QUIET;
    n = run(&g, 20, 120, &r, 0);
    double sh = 0; int m = 0;
    for (int i = 0; i < n; i++) if ((r[i].b.valid & FH_FB_LVL) && r[i].t_true > 10000) { sh += ((double)r[i].b.tick_c - TICK0) - r[i].t_true; m++; }
    CHECK(m > 500 && fabs(sh / m + 120) < 1, "align_ms 120 moves the blocks 120 ms earlier in tick time: %.2f", sh / m);
    free(r);

    memset(&g, 0, sizeof g); g.kind = LV_AR1;
    n = run(&g, 120, 0, &r, 0);
    double eta = 0, rr = 0; m = 0;
    for (int i = 0; i < n; i++) if ((r[i].b.valid & FH_FB_LVL) && r[i].t_true > 20000) { eta += r[i].b.eta_t; rr += r[i].b.r; m++; }
    eta /= m; rr /= m;
    CHECK(fabs(eta - 0.053) < 0.012, "AR(1) with r 0.9 per block gives eta_t %.4f (r %.3f), want 0.053", eta, rr);
    CHECK(r[n - 1].b.qs > 1, "a fading level raises the process noise: %.2f dB^2/s", r[n - 1].b.qs);
    free(r);

    memset(&g, 0, sizeof g); g.kind = LV_QUIET; g.dead_from = 12000; g.dead_to = 13000;
    n = run(&g, 20, 0, &r, 16000);
    int dead_inv = 0, dead_n = 0, hop_inv = 0, hop_n = 0, other_inv = 0;
    for (int i = 0; i < n; i++) {
        const double t = r[i].t_true;
        const int inv = !(r[i].b.valid & FH_FB_LVL);
        if (t > 12010 && t < 12990) { dead_n++; dead_inv += inv && (r[i].b.valid & FH_FB_NOCHAN); }
        else if (t > 16030 && t < 17900) { hop_n++; hop_inv += inv && (r[i].b.valid & FH_FB_NOCHAN); }
        else if (t > 1000 && (t < 11990 || (t > 13010 && t < 14000) || t > 19000) && inv) other_inv++;
    }
    CHECK(dead_n > 90 && dead_inv == dead_n, "-127 on one antenna invalidates: %d of %d blocks", dead_inv, dead_n);
    CHECK(hop_n > 150 && hop_inv == hop_n, "channel hops invalidate for 2 s: %d of %d blocks", hop_inv, hop_n);
    CHECK(other_inv == 0, "nothing else invalid: %d", other_inv);
    free(r);

    {
        static fh_front f;
        fh_front_init(&f, 0);
        fh_s2w_level v[1000];
        int nb = 0, noimu = 0, lvl = 0;
        for (int rd = 0; rd < 50; rd++) {
            for (int k = 0; k < 100; k++) { v[k].tick = (uint16_t)(rd * 100 + k); for (int i = 0; i < 4; i++) v[k].dbm[i] = -50; v[k].mask = 0; }
            fh_front_levels(&f, v, 100, T0 + (uint64_t)(rd * 100 + 100) * 1000);
            fh_fblock b;
            while (fh_front_next(&f, &b)) { nb++; noimu += (b.valid & FH_FB_NOIMU) != 0; lvl += (b.valid & FH_FB_LVL) != 0; }
        }
        CHECK(nb > 450 && noimu == nb && lvl == nb, "without the head tracker the levels still come in blocks: %d blocks, %d usable", nb, lvl);
    }
    {
        static fh_front f;
        fh_front_init(&f, 0);
        const float q[4] = { 1, 0, 0, 0 };
        int nb = 0, late = 0;
        for (int k = 0; k < 600; k++) {
            fh_front_imu(&f, (uint32_t)k, T0 + (uint64_t)k * 10000, (uint32_t)k * 10000, q);
            fh_fblock b;
            while (fh_front_next(&f, &b)) { nb++; late += b.valid == FH_FB_LATE; }
        }
        CHECK(nb > 250 && late == nb, "no radio log: IMU blocks come out late after 3 s: %d blocks, %d late", nb, late);
    }
    {
        /* the radio reloads when a hold is taken: its log goes quiet for 3 s and the tick starts again far below */
        static fh_front f;
        fh_front_init(&f, 0);
        const float q[4] = { 1, 0, 0, 0 };
        fh_s2w_level v[64];
        int after = 0, ok = 0, near = 0;
        double worst = 0;
        for (int ms = 0; ms < 26000; ms += 10) {
            fh_front_imu(&f, (uint32_t)(ms / 10), T0 + (uint64_t)ms * 1000 + 300, (uint32_t)ms * 1000, q);
            if (ms % 20 == 0) {
                int n = 0;
                for (int k = ms - 19; k <= ms && ms > 0; k++) {
                    if (k >= 10000 && k < 13000) continue;
                    v[n].tick = (uint16_t)(k < 10000 ? 3000 + k : 525 + (k - 13000));
                    for (int i = 0; i < 4; i++) v[n].dbm[i] = (int8_t)(k < 10000 ? -60 : -40);
                    v[n].mask = 0;
                    n++;
                }
                fh_front_levels(&f, v, n, T0 + (uint64_t)ms * 1000 + 5000);
            }
            fh_fblock b;
            while (fh_front_next(&f, &b)) {
                const double t = ((double)b.t_us - T0) / 1000;
                if (t < 14500) continue;
                after++;
                if ((b.valid & FH_FB_LVL) && fabsf(b.mean_db[0] + 40) < 0.5f) ok++;
                const double e = fabs(t - 10.0 * b.imu_seq);
                if (e > worst) worst = e;
                near += e < 2;
            }
        }
        CHECK(after > 1100 && ok > after * 95 / 100, "a radio restart (tick 13000 to 525 after 3 s quiet): %d of %d blocks usable within 1.5 s", ok, after);
        CHECK(near == after, "blocks after the restart stay on the IMU times: worst %.2f ms", worst);
    }
    {
        /* the new log file's first read also flushes the old file's last ticks, which the radio wrote late: the restart
         * must still continue the count by the quiet time, or the IMU samples of the quiet time map ahead of the levels
         * and wait out 3 s each, holding every later block behind them */
        static fh_front f;
        fh_front_init(&f, 0);
        const float q[4] = { 1, 0, 0, 0 };
        fh_s2w_level v[512];
        const int quiet_from = 10000, resume = 15000, lag = 300;
        int sent = 0, newk = 0, nlate = 0, wrong = 0;
        double last_late = 0, first_ok = 0;
        for (int ms = 0; ms < 24000; ms += 10) {
            fh_front_imu(&f, (uint32_t)(ms / 10), T0 + (uint64_t)ms * 1000 + 300, (uint32_t)ms * 1000, q);
            if (ms % 20 == 0 && ms > 0) {
                int n = 0;
                if (ms < resume) {
                    for (; sent <= ms - lag && sent < quiet_from - lag; sent++) { v[n].tick = (uint16_t)(3000 + sent); for (int i = 0; i < 4; i++) v[n].dbm[i] = -60; v[n].mask = 0; n++; }
                } else {
                    for (; sent < quiet_from; sent++) { v[n].tick = (uint16_t)(3000 + sent); for (int i = 0; i < 4; i++) v[n].dbm[i] = -60; v[n].mask = 0; n++; }
                    if (n) fh_front_levels(&f, v, n, T0 + (uint64_t)ms * 1000 + 5000);
                    n = 0;
                    if (!newk) newk = 30;
                    for (int k = 0; k < (ms == resume ? 50 : 20); k++, newk++) { v[n].tick = (uint16_t)newk; for (int i = 0; i < 4; i++) v[n].dbm[i] = -40; v[n].mask = 0; n++; }
                }
                fh_front_levels(&f, v, n, T0 + (uint64_t)ms * 1000 + 5000);
            }
            fh_fblock b;
            while (fh_front_next(&f, &b)) {
                if (ms < quiet_from) continue;
                if (b.valid & FH_FB_LATE) { nlate++; last_late = ms; }
                else if ((b.valid & FH_FB_LVL) && fabsf(b.mean_db[0] + 40) < 0.5f) {
                    if (!first_ok) first_ok = ms;
                    wrong += 10.0 * b.imu_seq < resume - 100;
                }
            }
        }
        CHECK(first_ok >= resume && first_ok < resume + 500 && last_late < resume + 500 && wrong == 0,
              "radio restart after 5 s quiet, old file's tail flushed with it: first usable block at +%.0f ms, last late block at +%.0f ms (%d late), %d quiet-time blocks given new levels",
              first_ok - resume, last_late - resume, nlate, wrong);
    }
    puts(fails ? "fh_front: FAILED" : "fh_front: ok");
    return fails != 0;
}
