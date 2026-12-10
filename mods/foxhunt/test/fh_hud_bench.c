// SPDX-License-Identifier: AGPL-3.0-or-later
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../hud/fh_arrow.h"
#include "../hud/fh_map.h"
#include "../hud/fh_screens.h"
#include "../hud/fh_hud.h"
#include <limits.h>

#define W TG_UI_W
#define H TG_UI_H
#define DEG (M_PI / 180)
#define BG 0xff04070cu

static tg_ui *ui;
static uint32_t *px;
static fh_dirty dirty;
static fh_canvas cv;

static double now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}
static void clear(void) {
    for (long i = 0; i < (long)W * H; i++) px[i] = BG;
    fh_dirty_clear(&dirty);
    fh_cv_init(&cv, px, W, H, &dirty);
}
static uint64_t hash(uint64_t h) {
    for (long i = 0; i < (long)W * H; i++) h = (h ^ px[i]) * 1099511628211ull;
    return h;
}
static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static void report(const char *name, double *us, int n, uint64_t h) {
    double sum = 0;
    qsort(us, (size_t)n, sizeof *us, cmpd);
    for (int i = 0; i < n; i++) sum += us[i];
    printf("%-22s n=%3d mean %7.0f us  p50 %7.0f  p95 %7.0f  max %7.0f  hash %016llx\n", name, n, sum / n, us[n / 2], us[n * 95 / 100],
           us[n - 1], (unsigned long long)h);
}

static void quat(double yaw, double pitch, double roll, float q[4]) {
    double cy = cos(yaw * DEG / 2), sy = sin(yaw * DEG / 2), cp = cos(pitch * DEG / 2), sp = sin(pitch * DEG / 2);
    double cr = cos(roll * DEG / 2), sr = sin(roll * DEG / 2);
    q[0] = (float)(cy * cp * cr + sy * sp * sr);
    q[1] = (float)(cy * cp * sr - sy * sp * cr);
    q[2] = (float)(cy * sp * cr + sy * cp * sr);
    q[3] = (float)(sy * cp * cr - cy * sp * sr);
}
static void dir(double az, double el, float u[3]) {
    u[0] = (float)(cos(el * DEG) * cos(az * DEG));
    u[1] = (float)(cos(el * DEG) * sin(az * DEG));
    u[2] = (float)(-sin(el * DEG));
}

static void bench_cal(int mode, int phase, const char *name) {
    enum { N = 60 };
    double us[N];
    uint64_t h = 1469598103934665603ull;
    for (int f = 0; f < N; f++) {
        fh_hud_in in;
        memset(&in, 0, sizeof in);
        in.state = FH_ST_CAL; in.best = 1; in.level_db = -48 + f % 7;
        for (int i = 0; i < 4; i++) in.ant_db[i] = -60 - 5 * i + f % 5;
        in.cal.active = 1; in.cal.phase = phase; in.cal.mode = mode; in.cal.want = FH_CAL_WANT_LEVEL;
        in.cal.beacon_az = fmodf(f * 6.f, 360) - 180; in.cal.beacon_el = 5; in.cal.rate_dps = 30 + f % 20;
        in.cal.progress = f / (float)N;
        int nb = mode == FH_CAL_FULL ? 3 : 1;
        for (int b = 0; b < 3; b++)
            for (int s = 0; s < 24; s++) {
                float v = (b == 1 || nb == 1) ? (s * 15 < f * 6 ? 1.f : (s * 15 < f * 6 + 45 ? 0.4f : 0.f)) : 0;
                in.cal.fill[b * 24 + s] = v;
            }
        if (phase == FH_CAL_DONE) { in.cal.verdict = FH_CAL_USABLE; in.cal.cover = 80; for (int i = 0; i < 72; i++) in.cal.fill[i] = 1; }
        clear();
        double t0 = now_us();
        fh_screens_cal(&cv, ui, &in, f * 0.066);
        us[f] = now_us() - t0;
        h = hash(h);
    }
    report(name, us, N, h);
}

static void bench_arrow(void) {
    enum { N = 120 };
    static fh_arrow arrow;
    double us[N];
    uint64_t h = 1469598103934665603ull;
    fh_arrow_init(&arrow);
    for (int f = 0; f < N; f++) {
        fh_arrow_in a;
        memset(&a, 0, sizeof a);
        quat(20 * sin(f * 0.05), 5 * sin(f * 0.07), 3 * sin(f * 0.04), a.q_head);
        dir(35 + 25 * sin(f * 0.02), 8, a.u);
        a.conf = 80; a.style = FH_ARROW_SOLID; a.size = 1.3f; a.fade = 1; a.halo = 1;
        a.bob_px = (float)(3 * sin(f / 60.0 * 2 * M_PI * 0.8));
        fh_arrow_palette(FH_COL_CYAN, a.colour);
        clear();
        double t0 = now_us();
        fh_arrow_draw(&arrow, &cv, &a);
        us[f] = now_us() - t0;
        h = hash(h);
    }
    report("arrow solid+halo", us, N, h);
}

static void bench_map(void) {
    enum { N = 40 };
    static fh_map map;
    double us[N];
    uint64_t h = 1469598103934665603ull;
    fh_map_init(&map, 1);
    map.ui = ui;
    for (int f = 0; f < N; f++) {
        fh_hud_in in;
        memset(&in, 0, sizeof in);
        in.state = FH_ST_FIX; in.has_cal = 1; in.conf = 80; in.dist_m = 100; in.dist_f = 1.6f; in.level_db = -60;
        dir(90, 0, in.fix_u);
        for (int b = 0; b < 72; b++) {
            double d = fmod(b * 5 - 90 + 540, 360) - 180;
            in.heat_az[b] = (float)exp(-0.5 * (d / 12) * (d / 12));
            in.ring_seen[b] = b < 60;
            in.ring_db[b] = (float)(-60 - 10 * (1 - cos((b * 5 - 90) * DEG)));
        }
        clear();
        double t0 = now_us();
        fh_map_draw(&map, &cv, &in, f * 3.f, 0, FH_MAP_HEADING_UP, 0, f * 0.1);
        us[f] = now_us() - t0;
        h = hash(h);
    }
    report("minimap", us, N, h);
}

static fh_hud hud;

static void hud_in(fh_hud_in *in, double az, double sigma) {
    memset(in, 0, sizeof *in);
    in->state = FH_ST_FIX; in->has_cal = 1; in->hub_ok = 1; in->src_state = FH_SRC_ST_OK;
    dir(az, 5, in->fix_u);
    dir(az + 180, 0, in->alt_u);
    in->sigma_deg = (float)sigma; in->conf = 80;
    in->ant_db[0] = -60; in->ant_db[1] = -50; in->ant_db[2] = -70; in->ant_db[3] = -80;
    in->level_db = -55; in->peak_db = -55; in->dist_m = 120; in->dist_f = 1.9f; in->trend = -1; in->mhz = 5806;
    in->lag_ms = INT_MIN; in->log_mb = 123; in->free_mb = 4096;
    for (int b = 0; b < 72; b++) {
        double d = fmod(b * 5 - az + 540, 360) - 180;
        in->heat_az[b] = (float)exp(-0.5 * (d / 12) * (d / 12));
        in->ring_seen[b] = 1;
        in->ring_db[b] = (float)(-60 - 10 * (1 - cos((b * 5 - az) * DEG)));
    }
}

static void bench_hud(const char *name, int map, double sigma, double yaw_amp, int frames) {
    fh_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.arrow = FH_ARROW_3D; cfg.minimap = map ? FH_MAP_HEADING_UP : FH_MAP_OFF; cfg.peak_hold_s = 30; cfg.bars = 1; cfg.profile = 1;
    cfg.log = 1; cfg.log_raw = 1; cfg.log_cap_gb = 8; cfg.noise_dbm = -95;
    static uint32_t shadow[W * H];
    fh_hud_init(&hud, ui, &cfg);
    double t = 100, us_sum = 0, px_sum = 0, tmax = 0;
    uint64_t h = 1469598103934665603ull;
    int bad = 0, redraws = 0;
    double last_map = -1, last_stage = -1;
    int stage_redraws = 0;
    for (int f = 0; f < frames; f++) {
        t += 1.0 / 60;
        fh_hud_in in;
        hud_in(&in, 40 + (yaw_amp > 0 ? 30 * sin(f * 0.01) : 0), sigma);
        float q[4];
        quat(yaw_amp * sin(f * 0.04) + (yaw_amp > 0 ? 2 * sin(f * 0.31) : 0), 0.5 * sin(f * 0.05), 0, q);
        fh_hud_out out;
        fh_hud_frame(&hud, &in, q, t, &out);
        us_sum += out.draw_us; px_sum += out.px;
        if (out.draw_us > tmax) tmax = out.draw_us;
        if (f == 0) memcpy(shadow, px, sizeof shadow);
        else if (out.nboxes < 0) memcpy(shadow, px, sizeof shadow);
        else for (int i = 0; i < out.nboxes; i++)
            for (int y = out.boxes[i].y; y < out.boxes[i].y + out.boxes[i].h; y++)
                memcpy(&shadow[(size_t)y * W + out.boxes[i].x], &px[(size_t)y * W + out.boxes[i].x], (size_t)out.boxes[i].w * 4);
        if (memcmp(shadow, px, sizeof shadow)) bad++;
        if (hud.el[FH_EL_MAP].t_drawn != last_map) { last_map = hud.el[FH_EL_MAP].t_drawn; redraws++; }
        if (hud.el[FH_EL_STAGE].t_drawn != last_stage) { last_stage = hud.el[FH_EL_STAGE].t_drawn; stage_redraws++; }
        if (f % 10 == 9) h = hash(h);
    }
    printf("%-22s frames %d: frame %6.0f us (max %5.0f), px/frame %7.0f, stage redraws %3d, map redraws %3d, wrong-shadow frames %d, hash %016llx\n", name,
           frames, us_sum / frames, tmax, px_sum / frames, stage_redraws, redraws, bad, (unsigned long long)h);
}

int main(int argc, char **argv) {
        ui = tg_ui_open("fh_hud_bench");
    if (!ui) { printf("tg_ui_open failed (TG_UI_FONTS?)\n"); return 1; }
    px = tg_ui_pixels(ui);
    const char *only = argc > 1 ? argv[1] : "";
#define ON(n) (!*only || !strcmp(only, n))
    if (ON("cal")) {
        bench_cal(FH_CAL_FULL, FH_CAL_TURN, "cal full turning");
        bench_cal(FH_CAL_QUICK, FH_CAL_TURN, "cal quick turning");
        bench_cal(FH_CAL_FULL, FH_CAL_DONE, "cal full done");
        bench_cal(FH_CAL_FULL, FH_CAL_READY, "cal full ready");
    }
    if (ON("arrow")) bench_arrow();
    if (ON("map")) bench_map();
    if (ON("hud")) {
        bench_hud("hud moving, no map", 0, 4, 12, 300);
        bench_hud("hud still, no map", 0, 0, 0, 300);
        bench_hud("hud moving, map", 1, 4, 12, 300);
        bench_hud("hud still, map", 1, 0, 0, 300);
    }
    tg_ui_close(ui);
    return 0;
}
