// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../phaselog/hunt.h"
#include <assert.h>

static unsigned seed = 1729;
static double uniform(void) {
    seed = 1664525u * seed + 1013904223u;
    return seed / 4294967296.0;
}
static phase_batch batch;
static const double truth[] = { 0, 179.8, -80.23, 32.65 };
static void run(phase_result *r, phase_options *o, int noise, double turn, unsigned seg) {
    memset(&batch, 0, sizeof batch);
    for (int w = 0; w < 100; w++) {
        int8_t x[4096 * 8];
        for (int i = 0; i < 4096; i++) {
            double theta = 2 * M_PI * uniform();
            for (int j = 0; j < 4; j++) {
                double angle = noise ? 2 * M_PI * uniform() : theta + (truth[j] + (j == 1 ? 7.25 + turn : 0) + (w % 7 == 0 ? j * 83 : 0)) * M_PI / 180;
                x[i * 8 + 2 * j] = (int8_t)lrint((45 + 7 * j) * cos(angle) + (uniform() - .5) * 10);
                x[i * 8 + 2 * j + 1] = (int8_t)lrint((45 + 7 * j) * sin(angle) + (uniform() - .5) * 10);
            }
        }
        cov4_sums s = { 0 };
        cov4_acc_scalar(x, 4096, &s);
        cov4_win window = { .n = 4096, .seg = seg };
        memcpy(window.pw, s.pw, sizeof s.pw);
        memcpy(window.re, s.re, sizeof s.re);
        memcpy(window.im, s.im, sizeof s.im);
        phase_add(&batch, &window);
    }
    phase_reduce(&batch, o, 100, r);
}
static void replay(double span, int passes, double shift, double spread) {
    const double rad = M_PI / 180, yaw = -30;
    const double forward[] = { .028, .028, 0 }, right[] = { .091, -.090, -.181 }, down[] = { .052, .042, -.010 };
    phase_options o;
    phase_defaults(&o);
    phase_history h = { 0 };
    phase_scan scan = { 0 };
    static hunt_phase hunt;
    hunt_reset(&hunt);
    phase_bearing result = { 0 };
    memset(&batch, 0, sizeof batch);
    for (int i = 0; i <= passes * 160; i++) {
        double turn = .5 * span * cos(i * M_PI / 160) * rad;
        double half = (yaw * rad + turn) / 2;
        cov4_imu imu = { .hub_t_us = 1040500 + 10000 * i, .q = { cos(half), 0, 0, sin(half) } };
        h.samples[h.n++ % PH_HISTORY] = imu;
        cov4_win v = { .seq = i * 10, .n = 15360, .fr_t_us = 1001000 + 10000 * i, .fr_end = 15360 + 153600 * i,
                       .stream = 153600 * i, .pw = { 1000, 1000000, 920000, 500000 } };
        const double angle = turn - (i > passes * 80 ? shift * rad : 0);
        const double nose = acos(exp(-.5 * spread * spread * rad * rad)) * (i % 2 ? 1 : -1);
        v.re[0] = llround(31000 * cos(nose));
        v.im[0] = llround(31000 * sin(nose));
        for (int k = 0; k < 3; k++) {
            double path = cos(10 * rad) * (forward[k] * cos(angle) - right[k] * sin(angle)) + down[k] * sin(10 * rad);
            double ph = 2 * M_PI * 5695e6 / 299792458 * path + .8 + 2.1 * k + .1 * sin(i * 3.67 + k);
            double amp = .99 * sqrt((double)v.pw[COV4_PI[3 + k]] * v.pw[COV4_PJ[3 + k]]);
            v.re[3 + k] = llround(amp * cos(ph));
            v.im[3 + k] = llround(amp * sin(ph));
        }
        phase_add(&batch, &v);
        cov4_sums sums = {0};
        memcpy(sums.pw, v.pw, sizeof sums.pw);
        memcpy(sums.re, v.re, sizeof sums.re);
        memcpy(sums.im, v.im, sizeof sums.im);
        fh_meter_rec meter = { .t_mono_us = v.fr_t_us, .mhz = 5695, .bw = 10, .gain = 8 };
        for (int a = 0; a < 4; a++) meter.p[a] = (uint32_t)(v.pw[a] * 256 / v.n);
        meter.flags = hunt_sample_pack(meter.reserved, &sums);
        hunt_push(&hunt, &meter);
        if (i % 10 == 0) {
            result = phase_fit(&scan, &batch, &h, &o, 5695);
            hunt.history = h;
            hunt_fit(&hunt, imu.hub_t_us, 60);
            batch.n = 0;
        }
    }
    printf("sweep %.1f: %.1f R %.3f next %.1f R %.3f\n", result.sweep, result.best.yaw, result.best.r, result.next.yaw, result.next.r);
    assert(fabs(result.sweep - span) < .1);
    assert(result.ready == (span >= 45));
    assert(fabs(result.spread - spread) < .1);
    if (result.ready && shift) assert(result.split > 30);
    if (result.ready && !shift) {
        assert(result.split >= 0 && result.split < 2);
        assert(fabs(result.best.yaw - yaw) < 2 && result.best.r > .99);
        assert(result.best.r - result.next.r > .2);
        assert(fabs(remainder(result.best.yaw - result.next.yaw, 360)) > 30);
    }
    fh_hud_in levels = { .state = FH_ST_FIX, .has_cal = 1, .hub_ok = 1, .conf = 50, .fix_u = { 1 }, .sigma_deg = 20 };
    fh_hud_in in = levels;
    hunt_fuse(&in, &hunt.fit);
    if (span >= 75 && !shift) {
        assert(in.bearing_source == FH_PHASE_FIX);
        double az = atan2(in.fix_u[1], in.fix_u[0]) / rad;
        assert(az > yaw && az < yaw + 5 && in.heat_az[66] > .9);
        assert(fabs(in.heat_az[0] - exp(-.5 * pow(az / in.sigma_deg, 2))) < 1e-5);
        in = (fh_hud_in){ .state = FH_ST_NOCAL, .hub_ok = 1, .ring_quality = 1, .ring_az_deg = 60 };
        hunt_fuse(&in, &hunt.fit);
        assert(in.state == FH_ST_FIX && !in.has_cal && fabs(atan2(in.fix_u[1], in.fix_u[0]) / rad - yaw) < 2);
        phase_bearing bad = hunt.fit;
        in = levels;
        in.conf = 85;
        hunt_fuse(&in, &bad);
        assert(in.bearing_source == FH_PHASE_FIX);
        in = levels;
        in.conf = 85;
        in.level_swept = 1;
        hunt_fuse(&in, &bad);
        assert(in.bearing_source == FH_PHASE_ROUGH && in.level_veto && in.fix_u[0] == 1);
        in = levels;
        in.conf = 85;
        in.fix_u[0] = cos(-28 * rad);
        in.fix_u[1] = sin(-28 * rad);
        hunt_fuse(&in, &bad);
        assert(in.bearing_source == FH_PHASE_FIX);
        bad.width = 20;
        in = levels;
        hunt_fuse(&in, &bad);
        assert(in.sigma_deg == 20 && in.conf < 80);
        bad.width = 30;
        in = levels;
        hunt_fuse(&in, &bad);
        assert(in.bearing_source == (spread > 30 ? FH_PHASE_SPREAD : FH_PHASE_ROUGH) && in.fix_u[0] == 1);
        bad = hunt.fit;
        bad.next.r = bad.best.r - .08;
        in = levels;
        hunt_fuse(&in, &bad);
        assert(in.bearing_source == (spread > 30 ? FH_PHASE_SPREAD : FH_PHASE_ROUGH) && in.fix_u[0] == 1 && in.fix_u[1] == 0);
        bad = hunt.fit;
        bad.best.r = .6; bad.next.r = .2;
        in = levels;
        hunt_fuse(&in, &bad);
        assert(in.bearing_source == (spread > 30 ? FH_PHASE_SPREAD : FH_PHASE_ROUGH) && in.fix_u[0] == 1);
        bad = hunt.fit;
        bad.split = -1;
        in = levels;
        hunt_fuse(&in, &bad);
        assert(in.bearing_source == (spread > 30 ? FH_PHASE_SPREAD : FH_LEVELS) && in.fix_u[0] == 1);
    } else {
        if (spread > 30) assert(in.bearing_source == FH_PHASE_SPREAD);
        assert(in.fix_u[0] == 1 && in.fix_u[1] == 0 && in.heat_az[66] == 0);
    }
    fh_meter_rec resume = { .flags = FH_SAMPLE_PHASE, .mhz = hunt.mhz, .bw = hunt.bw, .gain = hunt.batch.gain,
                            .t_mono_us = hunt.last + 650000 };
    hunt_push(&hunt, &resume);
    assert(hunt.fit.ready == result.ready && hunt.batch.n == 1);
    resume.t_mono_us += 2000001;
    hunt_push(&hunt, &resume);
    assert(!hunt.observed && !hunt.fit.ready && hunt.batch.n == 1);
    hunt.fit.ready = 1;
    hunt_push(&hunt, &(fh_meter_rec){ .flags = FH_SAMPLE_RESET });
    assert(!hunt.fit.ready && !hunt.observed);
    batch.seg++;
    result = phase_fit(&scan, &batch, &h, &o, 5695);
    assert(!result.ready && result.spread < 0 && result.split < 0);
}

static void whoop(void) {
    static hunt_phase h;
    const fh_hud_in levels = { .state = FH_ST_FIX, .has_cal = 1, .hub_ok = 1, .fix_u = { 1 }, .conf = 60 };
    phase_bearing manual = { .ready = 1, .best = { 36.9, .824 }, .next = { 68, .529 }, .split = .59, .spread = 40.19 };
    phase_bearing short_fit = { .ready = 1, .best = { 32.1, .798 }, .next.r = .547, .split = 2.2, .spread = 28.2, .sweep = 90, .width = 24 };
    fh_hud_in in = levels;
    hunt_fuse(&in, &manual);
    assert(in.bearing_source == FH_PHASE_SPREAD && in.fix_u[0] == 1 && in.fix_u[1] == 0);
    hunt_select(&h, short_fit, &manual, 1100000);
    assert(h.fit.spread == short_fit.spread);
    hunt_select(&h, short_fit, NULL, 1500000);
    in = levels;
    hunt_fuse(&in, &h.fit);
    assert(in.bearing_source == FH_PHASE_ROUGH && in.fix_u[0] == 1 && in.fix_u[1] == 0);
    hunt_select(&h, short_fit, NULL, 12000000);
    in = levels;
    hunt_fuse(&in, &h.fit);
    assert(in.bearing_source == FH_PHASE_ROUGH);
    for (int i = 1; i <= 10; i++) hunt_select(&h, short_fit, NULL, 12000000 + i * 100000);
    in = levels;
    hunt_fuse(&in, &h.fit);
    assert(in.bearing_source == FH_PHASE_FIX && in.fix_u[1] > .4);
    short_fit.best.yaw += 12;
    hunt_select(&h, short_fit, NULL, 13100000);
    assert(h.fit.settling);
}

typedef struct { double pose[4], angle[3], weight[3]; } sector;

static void held_out(const sector *data, int n, double expected) {
    phase_options o;
    phase_defaults(&o);
    phase_batch empty = {0};
    phase_scan scan = {0};
    phase_fit(&scan, &empty, NULL, &o, 5695);
    for (int i = 0; i < n; i++) {
        phase_vector v[3];
        for (int k = 0; k < 3; k++) {
            double a = -data[i].angle[k] * M_PI / 180, w = data[i].weight[k];
            v[k] = (phase_vector){ cos(a), sin(a), w * w };
        }
        phase_observe(&scan, data[i].pose, v, .6, 5695);
    }
    phase_bearing b = phase_fit(&scan, &empty, NULL, &o, 5695);
    printf("held out %.1f: %.2f R %.3f\n", expected, b.best.yaw, b.best.r);
    assert(b.ready && fabs(b.best.yaw - expected) < 1.5);
}

static void layout(void) {
    static const sector outdoor_084011[] = {
        { { 0.73408, 0.08939, -0.07757, 0.66867 }, { 177.15, -97.79, 85.05 }, { 5.0, 5.0, 5.0 } },
        { { 0.70663, 0.09150, -0.06943, 0.69820 }, { 153.67, -81.42, 103.75 }, { 223.3, 99.0, 80.8 } },
        { { 0.66154, 0.10160, -0.06532, 0.74012 }, { 100.09, 0.00, 0.00 }, { 47.2, 0.0, 0.0 } },
        { { -0.56210, -0.10655, 0.07035, -0.81716 }, { -134.76, 176.34, -54.53 }, { 36.9, 6.9, 6.9 } },
        { { -0.50048, -0.10105, 0.05395, -0.85814 }, { 177.79, -110.24, 74.28 }, { 17.0, 12.8, 12.0 } },
        { { -0.42512, -0.10889, 0.02697, -0.89816 }, { 119.11, -84.22, 141.12 }, { 17.7, 5.7, 5.8 } },
        { { -0.34047, -0.12059, -0.00328, -0.93248 }, { 60.26, 0.00, 0.00 }, { 11.4, 0.0, 0.0 } },
        { { -0.24987, -0.13376, -0.01833, -0.95882 }, { -37.52, 84.67, 147.33 }, { 18.8, 2.8, 2.9 } },
    }, whoop_051046[] = {
        { { -0.97993, -0.01301, 0.09191, 0.17642 }, { 156.97, 147.18, -47.02 }, { 1.0, 4.5, 1.0 } },
        { { -0.99337, 0.00173, 0.08236, 0.08019 }, { -87.93, -51.84, 70.84 }, { 3.0, 12.8, 2.9 } },
        { { -0.99619, -0.00704, 0.08661, 0.00714 }, { -121.64, 22.80, 136.35 }, { 22.9, 30.6, 21.7 } },
        { { -0.99286, -0.02193, 0.07999, -0.08568 }, { -161.13, 162.97, -113.67 }, { 3.8, 60.8, 4.3 } },
        { { -0.98143, -0.03933, 0.08661, -0.16655 }, { 27.72, -111.15, -136.09 }, { 78.7, 82.4, 68.0 } },
        { { -0.96609, -0.02942, 0.04991, -0.25163 }, { -20.53, 3.88, 17.87 }, { 76.2, 56.4, 67.2 } },
        { { -0.93631, -0.04391, 0.07513, -0.34021 }, { -116.69, 165.58, -50.04 }, { 72.2, 52.0, 35.8 } },
        { { -0.90565, -0.05268, 0.07352, -0.41426 }, { 138.11, -122.08, 87.42 }, { 35.9, 44.1, 20.8 } },
        { { 0.86614, 0.06001, -0.06853, 0.49143 }, { 24.32, -45.61, -63.63 }, { 53.2, 32.3, 19.4 } },
        { { -0.81937, -0.07442, 0.07738, -0.56312 }, { -103.16, 51.83, 163.77 }, { 38.3, 32.1, 23.8 } },
        { { -0.76658, -0.07950, 0.07466, -0.63282 }, { 140.00, 76.22, -63.69 }, { 19.7, 15.7, 21.5 } },
        { { -0.71248, -0.07512, 0.05535, -0.69546 }, { 65.88, 106.54, 36.39 }, { 38.5, 33.6, 33.9 } },
    };
    held_out(outdoor_084011, sizeof outdoor_084011 / sizeof *outdoor_084011, 94.5);
    held_out(whoop_051046, sizeof whoop_051046 / sizeof *whoop_051046, 34);
}

int main(void) {
    layout();
    whoop();
    assert(!strcmp(fh_bearing_source(FH_PHASE_SPREAD), "Spread"));
    replay(84, 2, 0, 7);
    replay(57, 4, 0, 10);
    replay(44.3, 2, 0, 41);
    replay(105, 2, 40, 58);
    replay(105, 2, 0, 58);
    cov4_win w = { .n = 15360, .fr_end = 18432, .fr_t_us = 1001200 };
    phase_add(&batch, &w);
    uint64_t t = batch.time_us[0] + llround(batch.origin_us);
    assert(t == 1000500);
    phase_history h = { .n = 3, .samples = {
        { .hub_t_us = 1000500, .q = { 1 } }, { .hub_t_us = 1035500, .q = { 1 } },
        { .hub_t_us = 1045500, .q = { -.70710678, 0, 0, -.70710678 } } } };
    double q[4], att[3];
    assert(phase_pose(&h, t, q));
    phase_ypr(q, att);
    assert(fabs(att[0] - 45) < .001);
    assert(!phase_pose(&h, t + 6000, q));
    h.samples[2].hub_t_us += 200000;
    assert(!phase_pose(&h, t, q));
    uint64_t budget = sizeof(cov4_win) * 3 + 1;
    for (int i = 0; i < 3; i++) assert(phase_reserve(&budget, sizeof(cov4_win)));
    assert(!phase_reserve(&budget, sizeof(cov4_win)) && budget == 1);
    assert(phase_reserve(&budget, 1) && !budget && !phase_reserve(&budget, 1));
    phase_options o, parsed;
    phase_defaults(&o);
    assert(o.v[PH_HUNT] == 1);
    cov4_win fade = { .n = 15360, .pw = { 99, 100, 1000, 1000 }, .re = { 99, 314, 314, 316, 316, 1000 } };
    phase_result strong = { 0 };
    batch.n = 0;
    for (int i = 0; i < 5; i++) phase_add(&batch, &fade);
    phase_reduce(&batch, &o, 100, &strong);
    assert(strong.valid == 56 && !strong.coherence[0] && !strong.coherence[2]);
    char buf[160];
    assert(!phase_encode(&o, buf, sizeof buf) && !phase_decode(&parsed, buf) && !memcmp(&o, &parsed, sizeof o));
    assert(phase_decode(&parsed, "41,0,0,0") < 0 && phase_set(&o, PH_HUNT, 2) < 0);
    o.v[PH_A1] = 725;
    phase_result r = { 0 };
    run(&r, &o, 0, 0, 0);
    assert(r.valid == 63);
    double worst = 0, sq = 0;
    for (int k = 0; k < 6; k++) {
        double err = fabs(remainder(r.angle[k] - truth[COV4_PJ[k]] + truth[COV4_PI[k]], 360));
        worst = fmax(worst, err); sq += err * err;
        assert(r.coherence[k] > .98);
    }
    printf("6 pairs: max %.6f deg, RMS %.6f deg\n", worst, sqrt(sq / 6));
    assert(worst < .04);
    run(&r, &o, 0, 1, 0);
    assert(r.track[0] > 180 && r.angle[0] < -179);
    run(&r, &o, 0, 1, 1);
    assert(r.track[0] < -179);
    run(&r, &o, 1, 0, 1);
    assert(!r.valid);
    return 0;
}
