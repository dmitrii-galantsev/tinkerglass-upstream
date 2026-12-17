// SPDX-License-Identifier: AGPL-3.0-or-later
/* The raster primitives, the dirty set and the flat HUD (everything but the arrow, the minimap and the calibration
 * screen, which are mocked here and recorded). Host build with -DTG_HOST; run from the repository root (or set
 * TG_UI_FONTS). FH_HUD_DUMP=<dir> writes a PPM per scenario. Prints PASS/FAIL lines, exits nonzero on any FAIL. */
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hud/fh_hud.h"
#include "../hud/fh_screens.h"
#include "../core/fh_math.h"

static int g_fail, g_pass;
#define CHECK(cond, ...) do { if (cond) g_pass++; else { g_fail++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define SAY(...) do { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } while (0)

/* ---- mocks: what fh_hud passes to the pieces of the other package ------------------------------------------------ */

static fh_arrow_in g_arrow[4], g_alast;
static int g_narrow, g_nmap, g_ncal, g_acalls;
static struct { float yaw, zero; int north_up, peak; } g_map;

static void rot_q(const float q[4], fh_r3 *r) {
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    fh_r3 m = { { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 2 * (x * y + z * w), 1 - 2 * (x * x + z * z),
                  2 * (y * z - x * w), 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } };
    *r = m;
}

void fh_arrow_init(fh_arrow *a) { (void)a; }
int fh_arrow_project(const fh_arrow_in *in, float xy[FH_ARROW_VERTS][2]) { (void)in; (void)xy; return 0; }
void fh_arrow_draw(fh_arrow *a, fh_canvas *c, const fh_arrow_in *in) {
    (void)a;
    if (g_narrow < 4) g_arrow[g_narrow] = *in;
    g_alast = *in;
    g_narrow++;
    g_acalls++;
    fh_r3 r;
    rot_q(in->q_head, &r);
    const fh_v3 hv = fh_unrot(&r, fh_v(in->u[0], in->u[1], in->u[2]));
    const double az = atan2(hv.y, hv.x);
    const int32_t px[4][2] = { { 0, -90 }, { 60, 70 }, { 0, 35 }, { -60, 70 } };
    int32_t xy[8];
    for (int i = 0; i < 4; i++) {
        xy[2 * i] = (int32_t)lround((960 + px[i][0] * cos(az) - px[i][1] * sin(az)) * 16);
        xy[2 * i + 1] = (int32_t)lround((330 + px[i][0] * sin(az) + px[i][1] * cos(az) + in->bob_px) * 16);
    }
    fh_cv_clip(c, FH_ARROW_BOX_X, FH_ARROW_BOX_Y, FH_ARROW_BOX_W, FH_ARROW_BOX_H);
    const uint32_t col = 0xff000000u | (uint32_t)in->colour[1][0] << 16 | (uint32_t)in->colour[1][1] << 8 | (uint32_t)in->colour[1][2];
    fh_fill_poly(c, xy, 4, col);
    fh_cv_unclip(c);
}
void fh_map_init(fh_map *m, float k) { (void)m; (void)k; }
void fh_map_draw(fh_map *m, fh_canvas *c, const fh_hud_in *in, float yaw_deg, float zero_deg, int north_up, int peak_hold_s, double t_s) {
    (void)m; (void)in; (void)t_s;
    g_nmap++;
    g_map.yaw = yaw_deg; g_map.zero = zero_deg; g_map.north_up = north_up; g_map.peak = peak_hold_s;
    fh_fill_disc(c, 1600, 830, 128, 0xff0b1830u);
    fh_ring(c, 1600, 830, 130, 140, 0xff2a8fb0u);
}
void fh_screens_cal(fh_canvas *c, tg_ui *ui, const fh_hud_in *in, double t_s) {
    (void)ui; (void)in; (void)t_s;
    g_ncal++;
    fh_fill_disc(c, FH_CAL_CX, FH_CAL_CY, 300, 0xff102a44u);
}
void fh_screens_plog(fh_canvas *c, tg_ui *ui, const fh_plog_view *v, int part, double t_s) { (void)c; (void)ui; (void)v; (void)part; (void)t_s; }
void fh_screens_plog_box(int part, tg_ui_box *b) { (void)part; *b = (tg_ui_box){ 160, 90, 10, 10 }; }
uint32_t fh_screens_plog_key(const fh_plog_view *v, int part, double t_s) { (void)v; (void)part; (void)t_s; return 0; }

/* ---- helpers ------------------------------------------------------------------------------------------------- */

static uint32_t *g_px;
static uint32_t *g_shadow;
static fh_hud *g_h;
static tg_ui *g_ui;
static double g_t;
static double g_us_sum;
static int g_us_n, g_us_max, g_last_nboxes;
static long g_px_sum, g_px_max;
static const char *g_dump;
static const uint32_t BGC = 0xff03060bu;

static uint32_t P(int x, int y) { return g_px[(size_t)y * TG_UI_W + x]; }
static int R_(uint32_t p) { return (int)(p >> 16 & 255); }
static int G_(uint32_t p) { return (int)(p >> 8 & 255); }
static int B_(uint32_t p) { return (int)(p & 255); }

static void quat_yaw(float yaw_deg, float q[4]) {
    const double a = yaw_deg * FH_PI / 180 / 2;
    q[0] = (float)cos(a); q[1] = 0; q[2] = 0; q[3] = (float)sin(a);
}
static void dir_u(float az_deg, float el_deg, float u[3]) {
    const fh_v3 d = fh_dir(az_deg * FH_PI / 180, el_deg * FH_PI / 180);
    u[0] = (float)d.x; u[1] = (float)d.y; u[2] = (float)d.z;
}

static void base_in(fh_hud_in *in) {
    memset(in, 0, sizeof *in);
    in->state = FH_ST_FIX;
    in->has_cal = 1;
    in->hub_ok = 1;
    in->src_state = FH_SRC_ST_OK;
    dir_u(0, 0, in->fix_u);
    dir_u(180, 0, in->alt_u);
    in->sigma_deg = 12;
    in->conf = 80;
    in->ant_db[0] = -60; in->ant_db[1] = -50; in->ant_db[2] = -70; in->ant_db[3] = -80;
    in->level_db = -55;
    in->peak_db = -55;
    in->dist_m = 120;
    in->dist_f = 1.9f;
    in->trend = -1;
    in->mhz = 5806;
    in->lag_ms = INT_MIN;
    in->log_mb = 123;
    in->free_mb = 4096;
}

static void cfg_default(fh_cfg *c) {
    memset(c, 0, sizeof *c);
    c->arrow = FH_ARROW_3D; c->minimap = FH_MAP_HEADING_UP; c->peak_hold_s = 30; c->bars = 1; c->profile = 1;
    c->log = 1; c->log_raw = 1; c->log_cap_gb = 8; c->noise_dbm = -95;
}

static void new_hud(const fh_cfg *c) {
    fh_hud_init(g_h, g_ui, c);
    g_t = 100.0;
    g_acalls = 0;
    memcpy(g_shadow, g_px, (size_t)TG_UI_W * TG_UI_H * 4);
}

static fh_hud_out g_out;

static void step(const fh_hud_in *in, const float q[4], double dt) {
    g_t += dt;
    g_narrow = 0;
    fh_hud_frame(g_h, in, q, g_t, &g_out);
    g_us_sum += g_out.draw_us;
    g_us_n++;
    if ((int)g_out.draw_us > g_us_max) g_us_max = (int)g_out.draw_us;
    g_px_sum += g_out.px;
    if (g_out.px > g_px_max) g_px_max = g_out.px;
    g_last_nboxes = g_out.nboxes;
    CHECK(g_out.nboxes >= -1 && g_out.nboxes <= FH_HUD_BOXES, "box count %d in range", g_out.nboxes);
    if (g_out.nboxes < 0) memcpy(g_shadow, g_px, (size_t)TG_UI_W * TG_UI_H * 4);
    else
        for (int i = 0; i < g_out.nboxes; i++) {
            const tg_ui_box *b = &g_out.boxes[i];
            for (int y = b->y; y < b->y + b->h; y++) memcpy(&g_shadow[(size_t)y * TG_UI_W + b->x], &g_px[(size_t)y * TG_UI_W + b->x], (size_t)b->w * 4);
        }
    if (memcmp(g_shadow, g_px, (size_t)TG_UI_W * TG_UI_H * 4)) {
        int bad = 0;
        for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H && !bad; i++)
            if (g_shadow[i] != g_px[i]) {
                bad = 1;
                CHECK(0, "a pixel changed outside the boxes at (%d,%d), frame %u", (int)(i % TG_UI_W), (int)(i / TG_UI_W), g_h->frame_no);
            }
    } else g_pass++;
}

static void run(const fh_hud_in *in, const float q[4], int frames) {
    for (int i = 0; i < frames; i++) step(in, q, 1.0 / 30);
}

static int outside_safe(void) {
    int n = 0;
    for (int y = 0; y < TG_UI_H; y++)
        for (int x = 0; x < TG_UI_W; x++)
            if ((x < FH_SAFE_X0 || x >= FH_SAFE_X1 || y < FH_SAFE_Y0 || y >= FH_SAFE_Y1) && g_px[(size_t)y * TG_UI_W + x] != BGC) n++;
    return n;
}

static int text_overlaps(const char *name) {
    tg_ui_box t[128];
    const int n = fh_hud_text_boxes(g_h, t, 128);
    int bad = 0;
    for (int i = 0; i < n; i++) {
        if (t[i].x < FH_SAFE_X0 || t[i].y < FH_SAFE_Y0 || t[i].x + t[i].w > FH_SAFE_X1 || t[i].y + t[i].h > FH_SAFE_Y1) {
            CHECK(0, "%s: text box %d outside the safe area (%d,%d,%d,%d)", name, i, t[i].x, t[i].y, t[i].w, t[i].h);
            bad++;
        }
        for (int j = i + 1; j < n; j++)
            if (t[i].x < t[j].x + t[j].w && t[j].x < t[i].x + t[i].w && t[i].y < t[j].y + t[j].h && t[j].y < t[i].y + t[i].h) {
                CHECK(0, "%s: text boxes %d and %d overlap", name, i, j);
                bad++;
            }
    }
    if (!bad) g_pass++;
    return n;
}

static void elements_disjoint(const char *name) {
    int bad = 0;
    for (int a = 0; a < FH_EL_COUNT; a++)
        for (int b = a + 1; b < FH_EL_COUNT; b++)
            for (int i = 0; i < g_h->el[a].nrect; i++)
                for (int j = 0; j < g_h->el[b].nrect; j++) {
                    const tg_ui_box *p = &g_h->el[a].rect[i], *q = &g_h->el[b].rect[j];
                    if (p->x < q->x + q->w && q->x < p->x + p->w && p->y < q->y + q->h && q->y < p->y + p->h) {
                        CHECK(0, "%s: elements %d and %d overlap (%d,%d,%d,%d) (%d,%d,%d,%d)", name, a, b, p->x, p->y, p->w, p->h, q->x, q->y, q->w, q->h);
                        bad++;
                    }
                }
    if (!bad) g_pass++;
}

/* the same inputs drawn from a blank canvas must give the same pixels as the incremental frames */
static void same_as_full(const char *name, const fh_hud_in *in, const float q[4]) {
    uint32_t *keep = malloc((size_t)TG_UI_W * TG_UI_H * 4);
    memcpy(keep, g_px, (size_t)TG_UI_W * TG_UI_H * 4);
    fh_hud_invalidate(g_h);
    g_narrow = 0;
    fh_hud_out o;
    fh_hud_frame(g_h, in, q, g_t, &o);
    int diff = 0, fx = -1, fy = -1;
    for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++)
        if (keep[i] != g_px[i]) { if (!diff) { fx = (int)(i % TG_UI_W); fy = (int)(i / TG_UI_W); } diff++; }
    CHECK(!diff, "%s: incremental frames equal a full redraw (%d pixels differ, first at %d,%d)", name, diff, fx, fy);
    memcpy(g_shadow, g_px, (size_t)TG_UI_W * TG_UI_H * 4);
    free(keep);
}

static void dump(const char *name) {
    if (!g_dump) return;
    char p[512];
    snprintf(p, sizeof p, "%s/%s.ppm", g_dump, name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", TG_UI_W, TG_UI_H);
    for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++) {
        const uint8_t rgb[3] = { (uint8_t)(g_px[i] >> 16), (uint8_t)(g_px[i] >> 8), (uint8_t)g_px[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static void common(const char *name, const fh_hud_in *in, const float q[4]) {
    CHECK(outside_safe() == 0, "%s: %d pixels outside the safe area", name, outside_safe());
    CHECK(text_overlaps(name) > 0, "%s: text drawn", name);
    elements_disjoint(name);
    same_as_full(name, in, q);
    dump(name);
}

static float norm_db(float db) { return (db + 95.0f) / 65.0f; }

static int pip_lit(int i) {
    const uint32_t p = P(1416 + i * 28 + 10, 140);
    return R_(p) + G_(p) + B_(p) > 300;
}
static int pips(void) {
    int n = 0;
    for (int i = 0; i < 5; i++) n += pip_lit(i);
    return n;
}
static int bar_height(int i) {
    const int x = 184 + i * 36 + 11;
    int n = 0;
    for (int y = 891; y >= 720; y--) {
        const uint32_t p = P(x, y);
        if (R_(p) + G_(p) + B_(p) > 200) n++;
        else break;
    }
    return n;
}

/* ---- primitives ---------------------------------------------------------------------------------------------- */

static long count_nonzero(const uint32_t *px, int w, int h) {
    long n = 0;
    for (int i = 0; i < w * h; i++) n += (px[i] & 0xffffff) != 0;
    return n;
}

static void test_raster(void) {
    enum { W = 400, H = 300 };
    static uint32_t px[W * H];
    fh_dirty d;
    fh_canvas c;
    fh_dirty_clear(&d);
    fh_cv_init(&c, px, W, H, &d);
    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    fh_dirty_clear(&d);

    fh_fill_rect(&c, 10, 10, 20, 10, 0xffffffffu);
    CHECK(count_nonzero(px, W, H) == 200, "fill_rect paints exactly w*h");
    CHECK(fh_dirty_count(&d) == 1, "a rect in one tile marks one tile");
    fh_fill_rect(&c, -50, -50, 60, 60, 0xff808080u);
    CHECK(px[0] == 0xff808080u && px[9 * W + 9] == 0xff808080u && px[10 * W + 10] != 0xff808080u, "a rect is clipped at the canvas edge");
    fh_cv_clip(&c, 100, 100, 20, 20);
    fh_fill_rect(&c, 90, 90, 100, 100, 0xff102030u);
    CHECK(px[99 * W + 100] == 0xff000000u && px[100 * W + 100] == 0xff102030u && px[119 * W + 119] == 0xff102030u && px[120 * W + 120] == 0xff000000u,
          "the clip rectangle limits a fill");
    fh_cv_unclip(&c);

    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    fh_dirty_clear(&d);
    fh_fill_disc(&c, 200, 150, 60, 0xffffffffu);
    double area = 0;
    for (int i = 0; i < W * H; i++) area += (px[i] & 255) / 255.0;
    CHECK(fabs(area - FH_PI * 61 * 61) < FH_PI * 61 * 61 * 0.02 || fabs(area - FH_PI * 60 * 60) < FH_PI * 60 * 60 * 0.03,
          "a disc of radius 60 has the area of a circle (%.0f)", area);
    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    fh_ring(&c, 200, 150, 40, 60, 0xffffffffu);
    double ar = 0;
    for (int i = 0; i < W * H; i++) ar += (px[i] & 255) / 255.0;
    CHECK(fabs(ar - FH_PI * (60.0 * 60 - 40.0 * 40)) < FH_PI * (60 * 60 - 40 * 40) * 0.03, "a ring has the area of its annulus (%.0f)", ar);
    CHECK((px[150 * W + 200] & 255) == 0, "a ring is hollow");
    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    fh_arc(&c, 200, 150, 40, 60, 0, FH_ANG_TURN / 2, 0xffffffffu);
    double aa = 0;
    for (int i = 0; i < W * H; i++) aa += (px[i] & 255) / 255.0;
    CHECK(fabs(aa - ar / 2) < ar * 0.05, "a half turn arc covers half the ring (%.0f of %.0f)", aa, ar);
    CHECK((px[150 * W + 250] & 255) > 200 && (px[150 * W + 150] & 255) < 40, "an arc from up clockwise by a half turn covers the right side");

    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    fh_fill_tri(&c, 20 * 16, 20 * 16, 120 * 16, 20 * 16, 20 * 16, 120 * 16, 0xffffffffu);
    CHECK(count_nonzero(px, W, H) == 4950, "a right triangle of legs 100 covers the 4950 pixel centres inside it (%ld)", count_nonzero(px, W, H));
    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    {
        const int32_t sq[8] = { 30 * 16, 30 * 16, 130 * 16, 30 * 16, 130 * 16, 90 * 16, 30 * 16, 90 * 16 };
        fh_fill_poly(&c, sq, 4, 0xffffffffu);
        CHECK(count_nonzero(px, W, H) == 6000, "a polygon fan over a rectangle leaves no gap and no overlap (%ld)", count_nonzero(px, W, H));
        const int32_t sqr[8] = { 30 * 16, 90 * 16, 130 * 16, 90 * 16, 130 * 16, 30 * 16, 30 * 16, 30 * 16 };
        fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
        fh_fill_poly(&c, sqr, 4, 0xff808080u);
        CHECK(count_nonzero(px, W, H) == 6000, "a polygon of the other winding fills the same");
        fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
        fh_fill_poly(&c, sq, 4, 0x80ffffffu);
        CHECK(px[50 * W + 50] == 0xff808080u, "a translucent polygon blends once per pixel (diagonal seam: %08x)", px[60 * W + 80]);
    }
    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    fh_line_aa(&c, 20 * 16, 100 * 16 + 8, 220 * 16, 100 * 16 + 8, 3 * 16, 0xffffffffu);
    double la = 0;
    for (int i = 0; i < W * H; i++) la += (px[i] & 255) / 255.0;
    CHECK(fabs(la - 200 * 3 - FH_PI * 1.5 * 1.5) < 6, "a horizontal line of width 3 and length 200 has area ~609 (%.1f)", la);
    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    fh_line_aa(&c, 20 * 16, 20 * 16, 220 * 16, 220 * 16, 2 * 16, 0xffffffffu);
    la = 0;
    for (int i = 0; i < W * H; i++) la += (px[i] & 255) / 255.0;
    CHECK(fabs(la - (200 * sqrt(2.0) * 2 + FH_PI)) < 17, "a diagonal line of width 2 has area ~569 (%.1f)", la);
    fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
    fh_fill_rrect(&c, 10, 10, 100, 40, 10, 0xffffffffu);
    double ra = 0;
    for (int i = 0; i < W * H; i++) ra += (px[i] & 255) / 255.0;
    CHECK(fabs(ra - (100 * 40 - (4 - FH_PI) * 100)) < 12, "a rounded rectangle loses (4 - pi) r^2 at the corners (%.1f)", ra);
    CHECK((px[10 * W + 10] & 255) < 40 && (px[30 * W + 10] & 255) == 255, "the corner of a rounded rectangle is cut");
    {
        static uint8_t layer[64 * 64];
        fh_canvas l;
        fh_cv_init_a8(&l, layer, 20, 20, 64, 64);
        fh_fill_rect(&l, 30, 30, 10, 10, 0xff000000u);
        fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
        fh_dirty_clear(&d);
        fh_blit_a8(&c, &l, 0x00ff0000u, 255);
        CHECK(px[35 * W + 35] == 0xffff0000u && px[29 * W + 29] == 0xff000000u && count_nonzero(px, W, H) == 100, "an A8 layer blits in one colour");
        fh_cv_clear(&c, 0, 0, W, H, 0xff000000u);
        fh_blit_a8(&c, &l, 0x00ff0000u, 128);
        CHECK(R_(px[35 * W + 35]) == 128, "a layer blit scales by alpha");
    }
    CHECK(fh_atan2_ang(0, -10) == 0 && fh_atan2_ang(10, 0) == 256 && fh_atan2_ang(0, 10) == 512 && fh_atan2_ang(-10, 0) == 768 &&
              abs(fh_atan2_ang(10, -10) - 128) <= 1 && abs(fh_atan2_ang(-10, 10) - 640) <= 1,
          "the angle table: up 0, right 256, down 512, left 768");
    SAY("raster primitives");
}

static void test_dirty(void) {
    fh_dirty d;
    tg_ui_box b[64];
    fh_dirty_clear(&d);
    CHECK(fh_dirty_empty(&d) && fh_dirty_boxes(&d, b, 64) == 0, "an empty set has no boxes");
    fh_dirty_add(&d, 70, 70, 10, 10);
    int n = fh_dirty_boxes(&d, b, 64);
    CHECK(n == 1 && b[0].x == 64 && b[0].y == 64 && b[0].w == 64 && b[0].h == 64, "one pixel box is one tile");
    fh_dirty_add(&d, 64, 128, 200, 10);
    fh_dirty_add(&d, 64, 192, 200, 10);
    n = fh_dirty_boxes(&d, b, 64);
    CHECK(n == 2 && fh_dirty_pixels(b, n) == 64 * 64 + 256 * 128, "equal runs in adjacent rows join (%d boxes)", n);
    fh_dirty_clear(&d);
    fh_dirty_add(&d, 1900, 1070, 100, 100);
    n = fh_dirty_boxes(&d, b, 64);
    CHECK(n == 1 && b[0].x + b[0].w == TG_UI_W && b[0].y + b[0].h == TG_UI_H, "boxes are clipped to the canvas (%d,%d,%d,%d)", b[0].x, b[0].y, b[0].w, b[0].h);
    fh_dirty_all(&d);
    n = fh_dirty_boxes(&d, b, 64);
    CHECK(n == 1 && b[0].w == TG_UI_W && b[0].h == TG_UI_H && fh_dirty_count(&d) == FH_TILES_X * FH_TILES_Y, "all tiles is one full box");
    fh_dirty_clear(&d);
    for (int y = 0; y < FH_TILES_Y; y++) for (int x = 0; x < FH_TILES_X; x += 2) fh_dirty_add(&d, x * 64 + (y & 1) * 64, y * 64, 1, 1);
    CHECK(fh_dirty_boxes(&d, b, 20) == -1, "too many boxes answers -1");
    fh_dirty_clear(&d);
    fh_dirty o;
    fh_dirty_clear(&o);
    fh_dirty_add(&o, 0, 0, 1, 1);
    fh_dirty_merge(&d, &o);
    CHECK(fh_dirty_count(&d) == 1, "merge");
    SAY("dirty tiles");
}

/* ---- the HUD ------------------------------------------------------------------------------------------------- */

static void test_fix(void) {
    fh_cfg c;
    cfg_default(&c);
    new_hud(&c);
    fh_hud_in in;
    base_in(&in);
    dir_u(25, 20, in.fix_u);
    float q[4];
    quat_yaw(0, q);
    run(&in, q, 60);
    CHECK(g_h->state == FH_ST_FIX, "state FIX");
    for (int i = 0; i < 4; i++) {
        const int want = (int)lroundf(norm_db(in.ant_db[i]) * 172);
        CHECK(abs(bar_height(i) - want) <= 2, "bar %d height %d follows level %.0f (want %d)", i + 1, bar_height(i), in.ant_db[i], want);
    }
    CHECK(pips() == 4, "conf 80 lights 4 pips (%d)", pips());
    CHECK(G_(P(1416 + 10, 140)) > 200 && R_(P(1416 + 10, 140)) < 120, "off target pips are cyan");
    in.conf = 15; run(&in, q, 5); CHECK(pips() == 1, "conf 15 lights 1 pip (%d)", pips());
    in.conf = 41; run(&in, q, 5); CHECK(pips() == 3, "conf 41 lights 3 pips (%d)", pips());
    in.conf = 100; run(&in, q, 5); CHECK(pips() == 5, "conf 100 lights 5 pips (%d)", pips());
    in.conf = 0; run(&in, q, 5); CHECK(pips() == 0, "conf 0 lights none (%d)", pips());
    in.conf = 80; run(&in, q, 40);
    const int wv = (int)lroundf(norm_db(-55) * 592);
    const uint32_t atend = P(664 + wv - 10, 912), past = P(664 + wv + 8, 912);
    CHECK(B_(atend) > 34 && B_(past) < 34, "level bar fill ends at %d (inside b %d, past b %d)", 664 + wv, B_(atend), B_(past));
    const int ey = 830 - (int)lroundf(20 * 120.0f / 45.0f);
    CHECK(G_(P(1442, ey)) > 150 && B_(P(1442, ey)) > 150, "ladder marker at the target elevation (row %d)", ey);
    CHECK(g_acalls >= 1 && g_alast.style == FH_ARROW_SOLID && g_alast.halo == 1, "arrow drawn solid with a halo");
    {
        const fh_arrow_in *a = &g_alast;
        float u[3];
        dir_u(25, 20, u);
        const double dev = acos(a->u[0] * u[0] + a->u[1] * u[1] + a->u[2] * u[2]) * 180 / FH_PI;
        CHECK(dev < 62, "the swayed target stays within sigma of the fix (%.1f deg)", dev);
        CHECK(fabsf(a->colour[0][2] - 255) < 10 && fabsf(a->colour[0][0] - 38) < 10, "cyan body when off target");
        CHECK(fabsf(a->size - 1.3f) < 0.01f, "arrow size 1.3 outside the pulse");
        CHECK(fabsf(a->q_head[3] - q[3]) < 1e-6f && a->q_head[0] == q[0], "the arrow gets the head attitude");
    }
    CHECK(g_nmap >= 1 && g_map.north_up == 0 && g_map.peak == 30, "the map is drawn heading up with the peak hold");
    common("fix", &in, q);
    SAY("FIX: bars, pips, level bar, ladder, arrow inputs");
}

static void test_on_target(void) {
    fh_cfg c;
    cfg_default(&c);
    new_hud(&c);
    fh_hud_in in;
    base_in(&in);
    float q[4];
    quat_yaw(40, q);
    dir_u(40, 0, in.fix_u);
    int pulsed = 0, halo2 = 0;
    for (int i = 0; i < 6; i++) { step(&in, q, 1.0 / 30); }
    for (int i = 0; i < 24; i++) {
        step(&in, q, 1.0 / 30);
        if (g_narrow && g_alast.size > 1.3f * 1.02f) pulsed = 1;
        if (g_narrow && g_alast.halo == 2) halo2 = 1;
    }
    CHECK(g_h->on_target, "on target when the target is ahead");
    CHECK(pulsed && halo2, "entering the target pulses the arrow and doubles the halo");
    run(&in, q, 30);
    CHECK(g_acalls >= 1 && g_alast.halo == 1 && fabsf(g_alast.size - 1.3f) < 0.01f, "the pulse ends after half a second");
    CHECK(fabsf(g_alast.colour[0][1] - 190) < 8 && fabsf(g_alast.colour[0][0] - 28) < 8, "green body on target");
    const uint32_t p = P(1416 + 10, 140);
    CHECK(G_(p) > 200 && R_(p) < 100 && B_(p) > 100 && B_(p) < 190, "on target pips are green (%08x)", p);
    common("on-target", &in, q);
    in.conf = 40; run(&in, q, 10);
    CHECK(!g_h->on_target, "conf 40 is not on target");
    SAY("on target colour and pulse");
}

static void test_behind(void) {
    fh_cfg c;
    cfg_default(&c);
    new_hud(&c);
    fh_hud_in in;
    base_in(&in);
    float q[4];
    quat_yaw(0, q);
    dir_u(85, 0, in.fix_u);
    run(&in, q, 30);
    CHECK(g_h->state == FH_ST_FIX, "85 degrees off is not behind");
    dir_u(95, 0, in.fix_u);
    run(&in, q, 30);
    CHECK(g_h->state == FH_ST_BEHIND, "95 degrees off is behind");
    dir_u(85, 0, in.fix_u);
    run(&in, q, 30);
    CHECK(g_h->state == FH_ST_BEHIND, "85 degrees stays behind (leave at 80)");
    dir_u(75, 0, in.fix_u);
    run(&in, q, 30);
    CHECK(g_h->state == FH_ST_FIX, "75 degrees leaves behind");
    dir_u(150, 0, in.fix_u);
    run(&in, q, 45);
    CHECK(g_h->state == FH_ST_BEHIND && fabsf(g_alast.colour[0][0] - 255) < 10, "behind: amber arrow");
    const uint32_t p = P(1416 + 10, 140);
    CHECK(R_(p) > 200 && B_(p) < 100, "behind: amber pips (%08x)", p);
    int amber = 0;
    for (int y = 512; y < 568; y++) for (int x = 1668; x < 1760; x++) { const uint32_t v = P(x, y); if (R_(v) > 100 && B_(v) < 60) amber++; }
    CHECK(amber > 50, "behind: edge chevrons on the target side (%d)", amber);
    common("behind", &in, q);
    SAY("BEHIND hysteresis, colours, edge chevrons");
}

static void test_states(void) {
    fh_cfg c;
    cfg_default(&c);
    fh_hud_in in;
    float q[4];
    quat_yaw(0, q);

    new_hud(&c);
    base_in(&in);
    in.state = FH_ST_SEARCH; in.conf = 0; in.dist_m = 0; in.mhz = 0;
    run(&in, q, 30);
    CHECK(g_h->state == FH_ST_SEARCH && pips() == 0 && g_acalls == 0, "SEARCH: no pips, no arrow call (%d)", g_acalls);
    int ink = 0;
    for (int y = 150; y < 510; y++) for (int x = 700; x < 1220; x++) if (P(x, y) != BGC) ink++;
    CHECK(ink > 200, "SEARCH: the search icon is drawn in the arrow box (%d)", ink);
    common("search", &in, q);
    in.mhz = 5320;
    run(&in, q, 2);
    const uint32_t searching = g_h->el[FH_EL_CHAN].key;
    in.mhz = 5746;
    run(&in, q, 2);
    CHECK(searching == g_h->el[FH_EL_CHAN].key, "stock search never displays the hopping channel");
    g_h->radio_mhz = in.mhz = 5695;
    run(&in, q, 2);
    CHECK(searching != g_h->el[FH_EL_CHAN].key, "show a held channel");
    const int channel_text = g_h->el[FH_EL_CHAN].ntext;
    in.state = FH_ST_FIX;
    in.bearing_source = FH_PHASE_FIX;
    dir_u(30, 0, in.fix_u);
    run(&in, q, 90);
    CHECK(g_h->el[FH_EL_CHAN].ntext == channel_text + 1 && fabs(g_h->rel_az - 30) < 1, "Phase label and arrow");
    in.bearing_source = FH_PHASE_SPREAD;
    run(&in, q, 2);
    text_overlaps("Spread");

    new_hud(&c);
    base_in(&in);
    in.state = FH_ST_TURN; in.conf = 10;
    run(&in, q, 30);
    CHECK(g_acalls >= 1 && g_alast.style == FH_ARROW_OUTLINE && g_alast.halo == 0, "TURN: outline arrow, no halo");
    common("turn", &in, q);

    new_hud(&c);
    base_in(&in);
    dir_u(30, 5, in.fix_u);
    in.state = FH_ST_NEAR; in.dist_m = 6; in.dist_f = 1.4f; in.trend = 2; in.band = 0;
    run(&in, q, 30);
    CHECK(g_h->state == FH_ST_NEAR, "NEAR");
    common("near", &in, q);

    new_hud(&c);
    base_in(&in);
    run(&in, q, 30);
    in.state = FH_ST_LOST; in.conf = 5;
    run(&in, q, 90);
    CHECK(g_h->state == FH_ST_LOST && g_alast.style == FH_ARROW_DASHED, "LOST: dashed arrow");
    CHECK(fabsf(g_alast.conf - 80) < 1, "LOST keeps the last confidence");
    tg_ui_box t[64];
    const int nt = fh_hud_text_boxes(g_h, t, 64);
    int near_msg = 0;
    for (int i = 0; i < nt; i++) if (t[i].y > 570 && t[i].y < 640) near_msg++;
    CHECK(near_msg >= 2, "LOST: message and timer (%d text boxes)", near_msg);
    common("lost", &in, q);

    new_hud(&c);
    base_in(&in);
    in.state = FH_ST_NOCAL; in.has_cal = 0; in.ring_az_deg = 50; in.ring_quality = 0.6f; in.conf = 0;
    run(&in, q, 30);
    CHECK(g_acalls >= 1 && g_alast.style == FH_ARROW_FLAT_RING && fabsf(g_alast.u[1] - sinf(50 * 3.14159265f / 180)) < 1e-3f,
          "NOCAL: flat arrow towards the ring bearing");
    common("nocal", &in, q);

    new_hud(&c);
    base_in(&in);
    in.state = FH_ST_STALE;
    run(&in, q, 30);
    common("stale", &in, q);

    new_hud(&c);
    base_in(&in);
    in.ambiguous = 1;
    run(&in, q, 5);
    CHECK(g_narrow == 2 && g_arrow[0].style == FH_ARROW_OUTLINE && g_arrow[1].style == FH_ARROW_SOLID, "ambiguous: the alternative outline first, then the arrow");
    SAY("states");
}

static void test_map_worker(void) {
    fh_cfg c;
    cfg_default(&c);
    new_hud(&c);
    fh_hud_in in;
    base_in(&in);
    float q[4];
    quat_yaw(0, q);
    fh_hud_mapw *w = &g_h->mapw;
    pthread_mutex_init(&w->mu, NULL);
    pthread_cond_init(&w->cv, NULL);
    w->on = 1;
    step(&in, q, 1.0 / 60);
    CHECK(w->state == FH_MAPW_BUSY, "dispatch the first map");
    w->state = FH_MAPW_DONE;
    step(&in, q, 1);
    CHECK(!g_h->el[FH_EL_MAP].valid && w->state == FH_MAPW_BUSY, "replace a stale result instead of flashing it");
    w->state = FH_MAPW_DONE;
    step(&in, q, 1.0 / 60);
    CHECK(g_h->el[FH_EL_MAP].valid && g_h->prof.n[FH_PROF_MAP_AGE] == 1 &&
          g_h->prof.max_us[FH_PROF_MAP_AGE] == 16666, "map age starts at dispatch, not presentation");
    int sent = 0;
    for (int f = 0; f < 60; f++) {
        quat_yaw(f * 2, q);
        step(&in, q, 1.0 / 60);
        if (w->state == FH_MAPW_BUSY) { sent++; w->state = FH_MAPW_DONE; }
    }
    CHECK(sent >= 15 && sent <= 21, "moving worker map tracks the head (%d/s)", sent);
    w->on = 0;
    pthread_cond_destroy(&w->cv);
    pthread_mutex_destroy(&w->mu);
}

static void test_config_and_notes(void) {
    fh_cfg c;
    cfg_default(&c);
    fh_hud_in in;
    float q[4];
    quat_yaw(0, q);

    c.arrow = FH_ARROW_FLAT; c.minimap = FH_MAP_OFF; c.bars = 0;
    new_hud(&c);
    base_in(&in);
    run(&in, q, 30);
    CHECK(g_acalls >= 1 && g_alast.style == FH_ARROW_FLAT_RING, "Flat: the ring arrow");
    CHECK(g_nmap == 0 || g_h->cfg.minimap == FH_MAP_OFF, "map off: not drawn");
    CHECK(bar_height(0) == 0, "bars off: no bars");
    common("cfg-flat", &in, q);
    c.arrow = FH_ARROW_OFF; c.minimap = FH_MAP_NORTH_UP; c.bars = 1;
    fh_hud_config(g_h, &c);
    g_nmap = 0;
    run(&in, q, 10);
    CHECK(g_narrow == 0 && g_nmap > 0 && g_map.north_up == 1, "settings apply live: arrow off, map north up");
    common("cfg-live", &in, q);

    g_nmap = 0;
    for (int f = 0; f < 60; f++) {
        quat_yaw(f * 2, q);
        step(&in, q, 1.0 / 60);
    }
    CHECK(g_nmap >= 15 && g_nmap <= 21, "moving map keeps up without drawing every frame (%d/s)", g_nmap);
    quat_yaw(0, q);

    cfg_default(&c);
    new_hud(&c);
    base_in(&in);
    in.hub_ok = 0; in.log_level = 1;
    run(&in, q, 10);
    int amber = 0;
    for (int y = 106; y < 146; y++) for (int x = 640; x < 1240; x++) { const uint32_t v = P(x, y); if (R_(v) > 150 && B_(v) < 80) amber++; }
    CHECK(amber > 100, "chips for no head tracker and a full log (%d)", amber);
    common("notes", &in, q);
    in.hub_ok = 1; in.log_level = FH_LOG_OFF;
    run(&in, q, 5);
    CHECK(!g_h->el[FH_EL_NOTES].ntext, "no full-log warning for a non-recording HUD");
    in.log_level = 3;
    run(&in, q, 5);
    CHECK(g_h->el[FH_EL_NOTES].ntext == 1, "active session still warns when full");
    in.log_level = 0;
    run(&in, q, 5);
    int left = 0;
    for (int y = 106; y < 146; y++) for (int x = 640; x < 1240; x++) if (P(x, y) != BGC) left++;
    CHECK(left == 0, "the chips go away without leftovers (%d)", left);

    in.src_state = FH_SRC_ST_NOCHAN;
    run(&in, q, 10);
    common("no-channel", &in, q);
    in.src_state = FH_SRC_ST_NOFILE;
    run(&in, q, 10);
    common("no-log", &in, q);
    SAY("settings and notes");
}

static void test_mark_expert(void) {
    fh_cfg c;
    cfg_default(&c);
    fh_hud_in in;
    float q[4];
    quat_yaw(0, q);
    new_hud(&c);
    base_in(&in);
    run(&in, q, 20);
    in.mark_no = 7;
    run(&in, q, 5);
    int cy = 0;
    for (int y = 632; y < 688; y++) for (int x = 870; x < 1050; x++) if (G_(P(x, y)) > 150 && B_(P(x, y)) > 150) cy++;
    CHECK(cy > 2000, "the mark flash shows \"M 7\" on a plate (%d)", cy);
    common("mark", &in, q);
    run(&in, q, 40);
    int left = 0;
    for (int y = 628; y < 692; y++) for (int x = 860; x < 1060; x++) if (P(x, y) != BGC) left++;
    CHECK(left == 0, "the flash is gone after a second (%d)", left);

    c.expert = 1;
    fh_hud_config(g_h, &c);
    run(&in, q, 5);
    int e1 = 0;
    for (int y = 696; y < 740; y++) for (int x = 500; x < 1320; x++) if (P(x, y) != BGC) e1++;
    CHECK(e1 > 200, "the expert overlay draws text (%d)", e1);
    common("expert", &in, q);
    c.expert = 0;
    fh_hud_config(g_h, &c);
    run(&in, q, 5);
    int e2 = 0;
    for (int y = 696; y < 740; y++) for (int x = 500; x < 1320; x++) if (P(x, y) != BGC) e2++;
    CHECK(e2 == 0, "the expert overlay leaves nothing when off (%d)", e2);
    SAY("mark flash and expert overlay");
}

static void test_panel_cal(void) {
    fh_cfg c;
    cfg_default(&c);
    fh_hud_in in;
    float q[4];
    quat_yaw(0, q);
    new_hud(&c);
    base_in(&in);
    run(&in, q, 20);
    fh_panel_open(&g_h->panel);
    int row = -1;
    run(&in, q, 3);
    CHECK(P(FH_PANEL_BX + 300, FH_PANEL_BY + 20) == 0xff08121fu, "the panel card is drawn");
    dump("panel-0");
    CHECK(g_h->panel.sel == FH_ROW_CHANNEL, "the panel opens on Channel");
    CHECK(fh_hud_panel_key(g_h, TG_UI_DOWN, &row) == FH_PANEL_NONE && g_h->panel.sel == FH_ROW_WIDTH, "down moves to Width");
    CHECK(fh_hud_panel_key(g_h, TG_UI_RIGHT, &row) == FH_PANEL_CHANGED && row == FH_ROW_WIDTH && g_h->cfg.width == 20, "right on Width: 20");
    for (int i = 0; i < 4; i++) fh_hud_panel_key(g_h, TG_UI_DOWN, &row);
    CHECK(g_h->panel.sel == FH_ROW_ARROW, "four more down: Arrow");
    CHECK(fh_hud_panel_key(g_h, TG_UI_RIGHT, &row) == FH_PANEL_CHANGED && row == FH_ROW_ARROW && g_h->cfg.arrow == FH_ARROW_FLAT, "right on Arrow: Flat");
    fh_hud_panel_key(g_h, TG_UI_DOWN, &row);
    CHECK(fh_hud_panel_key(g_h, TG_UI_LEFT, &row) == FH_PANEL_CHANGED && g_h->cfg.minimap == FH_MAP_OFF, "left on Minimap: Off");
    step(&in, q, 1.0 / 30);
    dump("panel-1");
    int moved = g_out.nboxes;
    CHECK(moved != 0, "a panel change redraws the card");
    int total = 0;
    for (int i = 0; i < g_out.nboxes; i++) total += g_out.boxes[i].w * g_out.boxes[i].h;
    CHECK(g_out.nboxes < 0 || total <= 896 * 832, "the panel redraw stays inside the card (%d px)", total);
    for (int i = 0; i < 4; i++) fh_hud_panel_key(g_h, TG_UI_UP, &row);
    CHECK(g_h->panel.sel == FH_ROW_LEARN, "up to Learn antennas");
    for (int i = 0; i < 3; i++) fh_hud_panel_key(g_h, TG_UI_UP, &row);
    CHECK(g_h->panel.sel == FH_ROW_CLOSE, "up wraps to Close");
    CHECK(fh_hud_panel_key(g_h, TG_UI_DOWN, &row) == FH_PANEL_NONE && g_h->panel.sel == 0, "down wraps to the first row");
    CHECK(fh_hud_panel_key(g_h, TG_UI_OK, &row) == FH_PANEL_RUN && row == FH_ROW_CHANNEL && !g_h->panel.open, "OK on Channel asks for PICK and closes the panel");
    fh_panel_open(&g_h->panel);
    g_h->panel.sel = FH_ROW_LEARN;
    CHECK(fh_hud_panel_key(g_h, TG_UI_OK, &row) == FH_PANEL_RUN && row == FH_ROW_LEARN && !g_h->panel.open, "OK on Learn runs it and closes the panel");
    fh_panel_open(&g_h->panel);
    g_h->panel.sel = FH_ROW_PLOG;
    CHECK(fh_hud_panel_key(g_h, TG_UI_OK, &row) == FH_PANEL_RUN && row == FH_ROW_PLOG && !g_h->panel.open, "OK on Phase log opens it and closes the panel");
    fh_panel_open(&g_h->panel);
    g_h->panel.sel = FH_ROW_LOGGING;
    CHECK(fh_hud_panel_key(g_h, TG_UI_OK, &row) == FH_PANEL_CHANGED && g_h->cfg.log == 0, "OK on Logging toggles it");
    CHECK(fh_hud_panel_key(g_h, TG_UI_BACK, &row) == FH_PANEL_CLOSED && !g_h->panel.open, "Back closes");
    fh_panel_open(&g_h->panel);
    CHECK(fh_hud_panel_key(g_h, TG_UI_EXIT, &row) == FH_PANEL_EXIT, "EXIT is passed up");
    g_h->panel.open = 0;
    run(&in, q, 5);
    common("after-panel", &in, q);

    fh_panel_open(&g_h->panel);
    in.lag_ms = 40;
    run(&in, q, 3);
    g_h->panel.open = 0;
    run(&in, q, 3);

    in.state = FH_ST_CAL; in.cal.active = 1;
    g_ncal = 0;
    run(&in, q, 10);
    CHECK(g_ncal > 0, "the calibration screen is drawn while Learn antennas runs");
    CHECK(P(100, 500) == BGC && P(FH_CAL_CX, FH_CAL_CY) != BGC, "the hunt elements are gone under the calibration screen");
    dump("cal");
    in.state = FH_ST_FIX; in.cal.active = 0; in.cal.shown = 1; in.cal.phase = FH_CAL_DONE; in.cal.verdict = FH_CAL_ROUGH;
    g_ncal = 0;
    run(&in, q, 5);
    CHECK(g_ncal > 0 && P(100, 500) == BGC, "the result stays on the screen after the run until it is closed");
    in.cal.shown = 0;
    run(&in, q, 5);
    common("after-cal", &in, q);
    SAY("panel keys and drawing, calibration screen switch");
}

static void test_misc(void) {
    fh_cfg c;
    cfg_default(&c);
    fh_hud_in in;
    float q[4];

    c.horizon = 1;
    new_hud(&c);
    base_in(&in);
    dir_u(20, 8, in.fix_u);
    in.conf = 60;
    for (int i = 0; i < 90; i++) {
        quat_yaw((float)(15 * sin(i * 0.08)), q);
        step(&in, q, 1.0 / 30);
        if (i % 30 == 29) same_as_full("horizon", &in, q);
    }
    CHECK(outside_safe() == 0, "horizon and reticle stay inside the safe area (%d)", outside_safe());
    int line = 0;
    for (int x = 200; x < 1700; x++) for (int y = 440; y < 600; y++) if (P(x, y) != BGC && R_(P(x, y)) < 60 && B_(P(x, y)) > 40) line++;
    CHECK(line > 1000, "the horizon line is drawn (%d)", line);
    common("horizon", &in, q);

    c.horizon = 0;
    c.units = FH_UNITS_FT;
    new_hud(&c);
    base_in(&in);
    quat_yaw(0, q);
    dir_u(10, 0, in.fix_u);
    in.dist_f = 5;
    in.band = 2;
    in.trend = 1;
    run(&in, q, 30);
    common("band", &in, q);
    in.dist_f = 1.5f; in.dist_m = 2400; in.trend = -2;
    run(&in, q, 5);
    common("miles", &in, q);
    in.dist_m = 7;
    run(&in, q, 5);
    common("feet", &in, q);
    SAY("horizon, distance bands and units");
}

static unsigned g_rng = 12345;
static int rnd(int n) { g_rng = g_rng * 1664525u + 1013904223u; return (int)((g_rng >> 8) % (unsigned)n); }
static int rcoord(int range) { return rnd(2 * range + 1) - range; }

static void test_fuzz_raster(void) {
    enum { W = 200, H = 150 };
    static uint32_t px[W * H], keep[W * H];
    static uint8_t layer[40 * 30];
    fh_dirty d;
    fh_canvas c, l;
    fh_dirty_clear(&d);
    fh_cv_init(&c, px, W, H, &d);
    fh_cv_init_a8(&l, layer, 90, 60, 40, 30);
    int bad = 0;
    for (int it = 0; it < 4000; it++) {
        for (int i = 0; i < W * H; i++) px[i] = 0xff000000u | (uint32_t)rnd(0x1000000);
        memcpy(keep, px, sizeof px);
        const int cx = rnd(W), cy = rnd(H), cw = 1 + rnd(W - cx), ch = 1 + rnd(H - cy);
        fh_cv_clip(&c, cx, cy, cw, ch);
        const int big = rnd(4) == 0 ? (1 << 22) : 400;
        const uint32_t argb = (uint32_t)rnd(256) << 24 | (uint32_t)rnd(0x1000000);
        switch (rnd(13)) {
        case 0: fh_fill_rect(&c, rcoord(big), rcoord(big), rnd(big), rnd(big), argb); break;
        case 1: fh_fill_rrect(&c, rcoord(300), rcoord(300), rnd(300), rnd(300), rnd(50), argb); break;
        case 2: fh_stroke_rrect(&c, rcoord(300), rcoord(300), rnd(300), rnd(300), rnd(50), rnd(8), argb); break;
        case 3: fh_hline(&c, rcoord(big), rcoord(big), rnd(big), argb); break;
        case 4: fh_vline(&c, rcoord(big), rcoord(big), rnd(big), argb); break;
        case 5: fh_line_aa(&c, rcoord(big * 16), rcoord(big * 16), rcoord(big * 16), rcoord(big * 16), rnd(200), argb); break;
        case 6: fh_fill_tri(&c, rcoord(big * 16), rcoord(big * 16), rcoord(big * 16), rcoord(big * 16), rcoord(big * 16), rcoord(big * 16), argb); break;
        case 7: {
            int32_t xy[16];
            const int n = 3 + rnd(6);
            for (int i = 0; i < 2 * n; i++) xy[i] = rcoord(big * 16);
            fh_fill_poly(&c, xy, n, argb);
            break;
        }
        case 8: fh_fill_disc(&c, rcoord(big), rcoord(big), rnd(300), argb); break;
        case 9: fh_ring(&c, rcoord(big), rcoord(big), rnd(100), rnd(300), argb); break;
        case 10: fh_arc(&c, rcoord(300), rcoord(300), rnd(100), rnd(300), rcoord(3000), rcoord(3000), argb); break;
        case 11: fh_blit_a8(&c, &l, argb, rnd(300)); break;
        default: fh_blend_px(&c, rcoord(300), rcoord(300), argb); break;
        }
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                if ((x < cx || x >= cx + cw || y < cy || y >= cy + ch) && px[y * W + x] != keep[y * W + x]) bad++;
    }
    CHECK(bad == 0, "4000 random primitives never touch a pixel outside the clip (%d did)", bad);
    SAY("raster fuzz");
}

static void test_fuzz_hud(void) {
    fh_cfg c;
    cfg_default(&c);
    new_hud(&c);
    fh_hud_in in;
    base_in(&in);
    float q[4];
    const float bad[] = { NAN, INFINITY, -INFINITY, 1e30f, -1e30f, 0, 1, -1 };
    for (int i = 0; i < 600; i++) {
        if (i % 7 == 0) {
            in.state = (uint8_t)(rnd(12) == 0 ? 200 : rnd(FH_ST_COUNT));
            in.cal.active = (uint8_t)(rnd(15) == 0);
        }
        if (i % 5 == 0) { dir_u((float)rcoord(180), (float)rcoord(90), in.fix_u); if (rnd(10) == 0) in.fix_u[rnd(3)] = bad[rnd(8)]; }
        if (rnd(8) == 0) in.ant_db[rnd(4)] = rnd(3) ? (float)rcoord(150) : bad[rnd(8)];
        if (rnd(8) == 0) in.level_db = rnd(3) ? (float)rcoord(150) : bad[rnd(8)];
        if (rnd(8) == 0) in.conf = rnd(3) ? (float)rcoord(150) : bad[rnd(8)];
        if (rnd(8) == 0) in.sigma_deg = rnd(3) ? (float)rcoord(200) : bad[rnd(8)];
        if (rnd(8) == 0) { in.dist_m = rnd(3) ? (float)rnd(100000) : bad[rnd(8)]; in.dist_f = rnd(3) ? rnd(10) / 2.0f : bad[rnd(8)]; }
        in.trend = (int8_t)rcoord(3);
        in.band = (uint8_t)rnd(6);
        in.mhz = rnd(3) ? 5658 + rnd(300) : 0;
        in.src_state = (uint8_t)rnd(6);
        in.hub_ok = (uint8_t)rnd(2);
        in.log_level = (uint8_t)rnd(4);
        in.ambiguous = (uint8_t)rnd(2);
        if (rnd(30) == 0) in.mark_no++;
        if (rnd(40) == 0) c.expert = !c.expert, fh_hud_config(g_h, &c);
        if (rnd(60) == 0) c.arrow = rnd(3), c.minimap = rnd(3), c.horizon = rnd(2), c.bars = rnd(2), fh_hud_config(g_h, &c);
        if (rnd(50) == 0) { if (g_h->panel.open) g_h->panel.open = 0; else fh_panel_open(&g_h->panel); }
        if (g_h->panel.open && rnd(2)) fh_hud_panel_key(g_h, 1 + rnd(7), &(int){ 0 });
        if (rnd(80) == 0) fh_hud_rezero(g_h, q);
        const int qk = rnd(10);
        if (qk == 0) { q[0] = q[1] = q[2] = q[3] = 0; }
        else if (qk == 1) { q[0] = bad[rnd(8)]; q[1] = q[2] = q[3] = 0; }
        else quat_yaw((float)rcoord(180), q);
        if (qk > 1 && rnd(3) == 0) { q[1] = rcoord(100) / 100.0f; q[2] = rcoord(100) / 100.0f; }
        step(&in, q, rnd(5) == 0 ? 0.0 : (rnd(20) == 0 ? 0.5 : 1.0 / 30));
        CHECK(outside_safe() == 0 || g_h->screen, "fuzz frame %d stays inside the safe area (%d)", i, outside_safe());
    }
    SAY("HUD fuzz: odd states, NaN and infinite inputs, panel and settings churn");
}

static void test_idle_cost(int picture) {
    fh_cfg c;
    cfg_default(&c);
    c.arrow = FH_ARROW_OFF; c.minimap = FH_MAP_OFF;
    fh_hud_in in;
    float q[4];
    quat_yaw(0, q);
    new_hud(&c);
    base_in(&in);
    run(&in, q, 90);
    int idle = 0;
    for (int i = 0; i < 20; i++) { step(&in, q, 1.0 / 30); idle += g_out.nboxes == 0; }
    CHECK(idle >= 15, "a still scene without the arrow and the map mostly pushes nothing (%d of 20 frames empty)", idle);

    cfg_default(&c);
    new_hud(&c);
    g_h->picture = picture;
    base_in(&in);
    dir_u(30, 0, in.fix_u);
    run(&in, q, 30);
    g_us_sum = 0; g_us_n = 0; g_us_max = 0; g_px_sum = 0; g_px_max = 0;
    for (int i = 0; i < 300; i++) {
        quat_yaw((float)(20 * sin(i * 0.05)), q);
        in.ant_db[0] = -60 + 10 * (float)sin(i * 0.11);
        in.level_db = -55 + 8 * (float)sin(i * 0.07);
        step(&in, q, 1.0 / 30);
    }
    printf("INFO: 300 moving frames (arrow and map mocked): draw %.0f us mean, %d us max, %ld px mean, %ld px max\n", g_us_sum / g_us_n, g_us_max,
           g_px_sum / g_us_n, g_px_max);
    CHECK(g_us_sum / g_us_n < 3000, "mean frame cost %.0f us is under 3 ms", g_us_sum / g_us_n);
    CHECK(g_px_sum / g_us_n < 350000, "mean converted pixels %ld under 350000", g_px_sum / g_us_n);
    if (picture) {
        int clear = 0;
        for (int i = 0; i < TG_UI_W * TG_UI_H; ++i) clear += !(g_px[i] >> 24);
        CHECK(clear > TG_UI_W * TG_UI_H * 3 / 4 && clear < TG_UI_W * TG_UI_H, "picture visible behind HUD: %d clear pixels", clear);
    }
    SAY("idle and moving frame cost");
}

static void test_real_view_clear(void) {
    fh_cfg c;
    fh_hud_in in;
    float q[4];
    cfg_default(&c);
    c.minimap = FH_MAP_OFF;
    quat_yaw(0, q);
    base_in(&in);
    new_hud(&c);
    g_h->panel.view = FH_VIEW_ON;
    fh_hud_invalidate(g_h);
    in.hub_ok = 0;
    in.log_level = 1;
    run(&in, q, 30);
    int bad = 0;
    for (int y = 0; y < FH_RV_AVOID_H; y++)
        for (int x = 0; x < FH_RV_AVOID_W; x++) if (P(x, y) != 0) bad++;
    CHECK(bad == 0, "Real View: %d pixels under DJI's virtual screen", bad);
    for (int e = 0; e < FH_EL_COUNT; e++)
        for (int i = 0; i < g_h->el[e].nrect; i++) {
            const tg_ui_box *b = &g_h->el[e].rect[i];
            if (b->x < FH_RV_AVOID_W && b->y < FH_RV_AVOID_H && b->x + b->w > 0 && b->y + b->h > 0) {
                CHECK(0, "Real View: element %d draws at %d,%d,%d,%d under DJI's virtual screen", e, b->x, b->y, b->w, b->h);
                bad++;
            }
        }
    tg_ui_box t[128];
    const int n = fh_hud_text_boxes(g_h, t, 128);
    for (int i = 0; i < n; i++) {
        if (t[i].x < FH_RV_AVOID_W && t[i].y < FH_RV_AVOID_H && t[i].x + t[i].w > 0 && t[i].y + t[i].h > 0)
            CHECK(0, "Real View: text %d at %d,%d,%d,%d under DJI's virtual screen", i, t[i].x, t[i].y, t[i].w, t[i].h);
        if (t[i].x < FH_SAFE_X0 || t[i].y < FH_SAFE_Y0 || t[i].x + t[i].w > FH_SAFE_X1 || t[i].y + t[i].h > FH_SAFE_Y1)
            CHECK(0, "Real View: text %d outside the safe area (%d,%d,%d,%d)", i, t[i].x, t[i].y, t[i].w, t[i].h);
    }
    int moved = 0;
    for (int i = 0; i < g_h->el[FH_EL_CHAN].nrect; i++)
        moved |= g_h->el[FH_EL_CHAN].rect[i].x == FH_RV_CHAN_X && g_h->el[FH_EL_CHAN].rect[i].y == FH_RV_CHAN_Y;
    CHECK(moved, "Real View: the channel badge moved clear of the virtual screen");
    elements_disjoint("Real View");
    g_h->panel.view = FH_VIEW_OFF;
    fh_hud_invalidate(g_h);
    in.hub_ok = 1;
    in.log_level = FH_LOG_OFF;
    run(&in, q, 10);
    CHECK(g_h->el[FH_EL_CHAN].nrect > 0 && g_h->el[FH_EL_CHAN].rect[0].x == 176 && g_h->el[FH_EL_CHAN].rect[0].y == 106,
          "the channel badge returns to its usual place after Real View");
    SAY("Real View avoids DJI's virtual screen");
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    g_dump = getenv("FH_HUD_DUMP");
    if (!getenv("TG_UI_FONTS")) setenv("TG_UI_FONTS", "device/lib/ui/font", 0);
    test_raster();
    test_dirty();
    g_ui = tg_ui_open("fh_hud_test");
    if (!g_ui) { printf("FAIL: tg_ui_open (run from the repository root or set TG_UI_FONTS)\n"); return 1; }
    g_px = tg_ui_pixels(g_ui);
    g_shadow = malloc((size_t)TG_UI_W * TG_UI_H * 4);
    g_h = calloc(1, sizeof *g_h);
    test_fix();
    test_on_target();
    test_behind();
    test_states();
    test_map_worker();
    test_config_and_notes();
    test_mark_expert();
    test_panel_cal();
    test_misc();
    test_real_view_clear();
    test_fuzz_raster();
    test_fuzz_hud();
    test_idle_cost(0);
    test_idle_cost(1);
    free(g_h);
    free(g_shadow);
    tg_ui_close(g_ui);
    printf("%s: %d checks passed, %d failed\n", g_fail ? "FAIL" : "PASS", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
