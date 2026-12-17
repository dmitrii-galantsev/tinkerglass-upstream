// SPDX-License-Identifier: AGPL-3.0-or-later
/* The arrow, the minimap and the calibration screen on the host: orientation, map bearing, ring fill, what each
 * element touches and that nothing lands outside its box. Without -DFH_TEST_REAL_RASTER this file brings a minimal
 * raster of its own (fh_raster.c and fh_dirty.c are another package's); with it, link those two instead.
 * FH_TEST_PPM=<dir> writes the pictures. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../hud/fh_arrow.h"
#include "../hud/fh_map.h"
#include "../hud/fh_screens.h"

#define W TG_UI_W
#define H TG_UI_H
#define DEG (M_PI / 180)

static int fails;
#define CHECK(cond, ...)                                                                                              \
    do {                                                                                                              \
        int ok_ = !!(cond);                                                                                           \
        printf("%s ", ok_ ? "PASS" : "FAIL");                                                                         \
        printf(__VA_ARGS__);                                                                                          \
        printf("\n");                                                                                                 \
        if (!ok_) fails++;                                                                                            \
    } while (0)

#ifndef FH_TEST_REAL_RASTER
/* ---- a minimal raster: float coverage, no tables ------------------------------------------------------------ */

void fh_dirty_clear(fh_dirty *d) { memset(d, 0, sizeof *d); }
void fh_dirty_add(fh_dirty *d, int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;
    for (int ty = y / FH_TILE; ty <= (y + h - 1) / FH_TILE; ty++)
        for (int tx = x / FH_TILE; tx <= (x + w - 1) / FH_TILE; tx++) d->row[ty] |= 1u << tx;
}
int fh_dirty_count(const fh_dirty *d) {
    int n = 0;
    for (int y = 0; y < FH_TILES_Y; y++) n += __builtin_popcount(d->row[y]);
    return n;
}

static void clipbox(const fh_canvas *c, int *x0, int *y0, int *x1, int *y1) {
    if (*x0 < c->cx0) *x0 = c->cx0;
    if (*y0 < c->cy0) *y0 = c->cy0;
    if (*x1 > c->cx1) *x1 = c->cx1;
    if (*y1 > c->cy1) *y1 = c->cy1;
}

void fh_cv_init(fh_canvas *c, uint32_t *px, int w, int h, fh_dirty *d) {
    memset(c, 0, sizeof *c);
    c->px = px; c->w = w; c->h = h; c->stride = w; c->dirty = d;
    c->cx1 = w; c->cy1 = h;
}
void fh_cv_init_a8(fh_canvas *c, uint8_t *a8, int ox, int oy, int w, int h) {
    memset(c, 0, sizeof *c);
    c->a8 = a8; c->ox = ox; c->oy = oy; c->w = w; c->h = h; c->stride = w;
    c->cx0 = ox; c->cy0 = oy; c->cx1 = ox + w; c->cy1 = oy + h;
}
void fh_cv_clip(fh_canvas *c, int x, int y, int w, int h) {
    c->cx0 = x; c->cy0 = y; c->cx1 = x + w; c->cy1 = y + h;
    if (c->cx0 < c->ox) c->cx0 = c->ox;
    if (c->cy0 < c->oy) c->cy0 = c->oy;
    if (c->cx1 > c->ox + c->w) c->cx1 = c->ox + c->w;
    if (c->cy1 > c->oy + c->h) c->cy1 = c->oy + c->h;
}
void fh_cv_unclip(fh_canvas *c) { c->cx0 = c->ox; c->cy0 = c->oy; c->cx1 = c->ox + c->w; c->cy1 = c->oy + c->h; }
void fh_cv_mark(fh_canvas *c, int x, int y, int w, int h) {
    int x1 = x + w, y1 = y + h;
    clipbox(c, &x, &y, &x1, &y1);
    if (c->dirty && x1 > x && y1 > y) fh_dirty_add(c->dirty, x, y, x1 - x, y1 - y);
}

static void cover(fh_canvas *c, int x, int y, uint32_t argb, float cov) {
    if (x < c->cx0 || y < c->cy0 || x >= c->cx1 || y >= c->cy1 || cov <= 0) return;
    float a = ((argb >> 24) & 255) / 255.f * (cov > 1 ? 1 : cov);
    if (c->a8) {
        uint8_t *p = &c->a8[(y - c->oy) * c->stride + (x - c->ox)];
        *p = (uint8_t)(a * 255 + *p * (1 - a) + 0.5f);
        return;
    }
    uint32_t *p = &c->px[(y - c->oy) * c->stride + (x - c->ox)], d = *p;
    float r = ((argb >> 16) & 255) * a + ((d >> 16) & 255) * (1 - a);
    float g = ((argb >> 8) & 255) * a + ((d >> 8) & 255) * (1 - a);
    float b = (argb & 255) * a + (d & 255) * (1 - a);
    *p = 0xff000000u | (uint32_t)(r + 0.5f) << 16 | (uint32_t)(g + 0.5f) << 8 | (uint32_t)(b + 0.5f);
}
void fh_blend_px(fh_canvas *c, int x, int y, uint32_t argb) { cover(c, x, y, argb, 1); }
void fh_cv_clear(fh_canvas *c, int x, int y, int w, int h, uint32_t argb) {
    int x1 = x + w, y1 = y + h;
    clipbox(c, &x, &y, &x1, &y1);
    for (int j = y; j < y1; j++)
        for (int i = x; i < x1; i++) c->px[(j - c->oy) * c->stride + (i - c->ox)] = argb;
    fh_cv_mark(c, x, y, x1 - x, y1 - y);
}
void fh_fill_rect(fh_canvas *c, int x, int y, int w, int h, uint32_t argb) {
    int x1 = x + w, y1 = y + h;
    clipbox(c, &x, &y, &x1, &y1);
    for (int j = y; j < y1; j++)
        for (int i = x; i < x1; i++) cover(c, i, j, argb, 1);
    fh_cv_mark(c, x, y, x1 - x, y1 - y);
}
void fh_fill_rrect(fh_canvas *c, int x, int y, int w, int h, int r, uint32_t argb) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) {
            float px = i + 0.5f, py = j + 0.5f;
            float qx = fmaxf(fmaxf(x + r - px, px - (x + w - r)), 0), qy = fmaxf(fmaxf(y + r - py, py - (y + h - r)), 0);
            cover(c, i, j, argb, r + 0.5f - sqrtf(qx * qx + qy * qy));
        }
    fh_cv_mark(c, x, y, w, h);
}
void fh_hline(fh_canvas *c, int x, int y, int w, uint32_t argb) { fh_fill_rect(c, x, y, w, 1, argb); }
void fh_vline(fh_canvas *c, int x, int y, int h, uint32_t argb) { fh_fill_rect(c, x, y, 1, h, argb); }
void fh_line_aa(fh_canvas *c, int x0q, int y0q, int x1q, int y1q, int wq, uint32_t argb) {
    float x0 = x0q / 16.f, y0 = y0q / 16.f, x1 = x1q / 16.f, y1 = y1q / 16.f, hw = wq / 32.f;
    int bx0 = (int)floorf(fminf(x0, x1) - hw - 1), bx1 = (int)ceilf(fmaxf(x0, x1) + hw + 1);
    int by0 = (int)floorf(fminf(y0, y1) - hw - 1), by1 = (int)ceilf(fmaxf(y0, y1) + hw + 1);
    float dx = x1 - x0, dy = y1 - y0, ll = dx * dx + dy * dy;
    for (int j = by0; j < by1; j++)
        for (int i = bx0; i < bx1; i++) {
            float px = i + 0.5f - x0, py = j + 0.5f - y0, s = ll > 0 ? (px * dx + py * dy) / ll : 0;
            s = s < 0 ? 0 : s > 1 ? 1 : s;
            float ex = px - s * dx, ey = py - s * dy;
            cover(c, i, j, argb, hw + 0.5f - sqrtf(ex * ex + ey * ey));
        }
    fh_cv_mark(c, bx0, by0, bx1 - bx0, by1 - by0);
}
void fh_fill_tri(fh_canvas *c, int x0q, int y0q, int x1q, int y1q, int x2q, int y2q, uint32_t argb) {
    float a[2] = { x0q / 16.f, y0q / 16.f }, b[2] = { x1q / 16.f, y1q / 16.f }, d[2] = { x2q / 16.f, y2q / 16.f };
    float area = (b[0] - a[0]) * (d[1] - a[1]) - (d[0] - a[0]) * (b[1] - a[1]);
    if (area == 0) return;
    if (area < 0) { float t[2] = { b[0], b[1] }; b[0] = d[0]; b[1] = d[1]; d[0] = t[0]; d[1] = t[1]; }
    int bx0 = (int)floorf(fminf(a[0], fminf(b[0], d[0]))), bx1 = (int)ceilf(fmaxf(a[0], fmaxf(b[0], d[0])));
    int by0 = (int)floorf(fminf(a[1], fminf(b[1], d[1]))), by1 = (int)ceilf(fmaxf(a[1], fmaxf(b[1], d[1])));
    for (int j = by0; j < by1; j++)
        for (int i = bx0; i < bx1; i++) {
            float px = i + 0.5f, py = j + 0.5f;
            if ((b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]) >= 0 &&
                (d[0] - b[0]) * (py - b[1]) - (d[1] - b[1]) * (px - b[0]) >= 0 &&
                (a[0] - d[0]) * (py - d[1]) - (a[1] - d[1]) * (px - d[0]) >= 0)
                cover(c, i, j, argb, 1);
        }
    fh_cv_mark(c, bx0, by0, bx1 - bx0, by1 - by0);
}
void fh_fill_poly(fh_canvas *c, const int32_t *xy, int n, uint32_t argb) {
    for (int i = 1; i + 1 < n; i++) fh_fill_tri(c, xy[0], xy[1], xy[2 * i], xy[2 * i + 1], xy[2 * i + 2], xy[2 * i + 3], argb);
}
int fh_atan2_ang(int dx, int dy) {
    double a = atan2(dx, -dy) / (2 * M_PI);
    if (a < 0) a += 1;
    int v = (int)lround(a * FH_ANG_TURN);
    return v >= FH_ANG_TURN ? 0 : v;
}
void fh_arc(fh_canvas *c, int cx, int cy, int r0, int r1, int a0, int a1, uint32_t argb) {
    for (int j = cy - r1 - 1; j <= cy + r1; j++)
        for (int i = cx - r1 - 1; i <= cx + r1; i++) {
            float dx = i + 0.5f - cx, dy = j + 0.5f - cy, r = sqrtf(dx * dx + dy * dy);
            float cov = fminf(r - r0 + 0.5f, r1 + 0.5f - r);
            if (cov <= 0) continue;
            double a = atan2(dx, -dy) / (2 * M_PI) * FH_ANG_TURN;
            if (a < 0) a += FH_ANG_TURN;
            if (a0 <= a1 ? a >= a0 && a <= a1 : a >= a0 || a <= a1) cover(c, i, j, argb, cov);
        }
    fh_cv_mark(c, cx - r1 - 1, cy - r1 - 1, 2 * r1 + 2, 2 * r1 + 2);
}
void fh_ring(fh_canvas *c, int cx, int cy, int r0, int r1, uint32_t argb) { fh_arc(c, cx, cy, r0, r1, 0, FH_ANG_TURN, argb); }
void fh_fill_disc(fh_canvas *c, int cx, int cy, int r, uint32_t argb) { fh_arc(c, cx, cy, -1, r, 0, FH_ANG_TURN, argb); }
void fh_blit_a8(fh_canvas *c, const fh_canvas *l, uint32_t rgb, int alpha) {
    for (int j = 0; j < l->h; j++)
        for (int i = 0; i < l->w; i++) {
            int v = l->a8[j * l->stride + i];
            if (v) cover(c, l->ox + i, l->oy + j, 0xff000000u | (rgb & 0xffffff), v / 255.f * alpha / 255.f);
        }
    fh_cv_mark(c, l->ox, l->oy, l->w, l->h);
}
#endif

/* ---- helpers ------------------------------------------------------------------------------------------------- */

static tg_ui *ui;
static uint32_t *px;
static fh_dirty dirty;
static fh_canvas cv;
static const char *ppm_dir;

static void reset(void) {
    memset(px, 0, (size_t)W * H * 4);
    fh_dirty_clear(&dirty);
    fh_cv_init(&cv, px, W, H, &dirty);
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

typedef struct { int x, y, w, h; } box;

static long lit(void) {
    long n = 0;
    for (long i = 0; i < (long)W * H; i++) n += (px[i] & 0xffffff) != 0;
    return n;
}
static long outside(const box *b, int n) {
    long bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            if (!(px[y * W + x] & 0xffffff)) continue;
            int in = 0;
            for (int i = 0; i < n && !in; i++) in = x >= b[i].x && x < b[i].x + b[i].w && y >= b[i].y && y < b[i].y + b[i].h;
            bad += !in;
        }
    return bad;
}
static void centroid(const box *b, double *cx, double *cy, double rgb[3]) {
    double sw = 0, sx = 0, sy = 0;
    rgb[0] = rgb[1] = rgb[2] = 0;
    for (int y = b->y; y < b->y + b->h; y++)
        for (int x = b->x; x < b->x + b->w; x++) {
            uint32_t p = px[y * W + x];
            double w = ((p >> 16) & 255) + ((p >> 8) & 255) + (p & 255);
            sw += w; sx += w * x; sy += w * y;
            rgb[0] += ((p >> 16) & 255) * w; rgb[1] += ((p >> 8) & 255) * w; rgb[2] += (p & 255) * w;
        }
    *cx = sw > 0 ? sx / sw : -1;
    *cy = sw > 0 ? sy / sw : -1;
    for (int i = 0; i < 3; i++) rgb[i] = sw > 0 ? rgb[i] / sw : 0;
}

static void dump(const char *name) {
    if (!ppm_dir) return;
    char p[512];
    snprintf(p, sizeof p, "%s/%s.ppm", ppm_dir, name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (long i = 0; i < (long)W * H; i++) {
        uint8_t rgb[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static double now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

typedef struct { const char *name; long plan, tiles_px, box_px, drawn; double us; } budget;
static budget table[8];
static int nbudget;
static void account(const char *name, long plan, long box_px, double us) {
    budget *b = &table[nbudget++];
    b->name = name; b->plan = plan; b->tiles_px = (long)fh_dirty_count(&dirty) * FH_TILE * FH_TILE;
    b->box_px = box_px; b->drawn = lit(); b->us = us;
}

/* ---- the arrow ----------------------------------------------------------------------------------------------- */

static fh_arrow arrow;
static const box ABOX = { FH_ARROW_BOX_X, FH_ARROW_BOX_Y, FH_ARROW_BOX_W, FH_ARROW_BOX_H };

static void arrow_in(fh_arrow_in *a, double yaw, double pitch, double roll, double az, double el, int col) {
    memset(a, 0, sizeof *a);
    quat(yaw, pitch, roll, a->q_head);
    dir(az, el, a->u);
    a->conf = 80; a->style = FH_ARROW_SOLID; a->size = 1.3f; a->fade = 1; a->halo = 1;
    fh_arrow_palette(col, a->colour);
}

static double nose_angle(const float xy[FH_ARROW_VERTS][2]) {
    double tx = (xy[3][0] + xy[4][0] + xy[10][0] + xy[11][0]) / 4, ty = (xy[3][1] + xy[4][1] + xy[10][1] + xy[11][1]) / 4;
    double nx = (xy[0][0] + xy[7][0]) / 2, ny = (xy[0][1] + xy[7][1]) / 2;
    return atan2(nx - tx, -(ny - ty)) / DEG;                 /* screen angle from up, clockwise */
}

static int render_arrow(const char *name, fh_arrow_in *a, double *cx, double *cy, double rgb[3]) {
    reset();
    double t0 = now_us();
    fh_arrow_draw(&arrow, &cv, a);
    double us = now_us() - t0;
    centroid(&ABOX, cx, cy, rgb);
    long out = outside(&ABOX, 1);
    CHECK(out == 0, "%s: nothing outside the arrow box (%ld pixels)", name, out);
    if (!strcmp(name, "arrow-right60")) account("arrow, halo (+60)", 187000, (long)ABOX.w * ABOX.h, us);
    dump(name);
    return 0;
}

static void test_arrow(void) {
    fh_arrow_in a;
    float xy[FH_ARROW_VERTS][2];
    double cx, cy, rgb[3];

    arrow_in(&a, 0, 0, 0, 0, 0, FH_COL_CYAN);
    int nf = fh_arrow_project(&a, xy);
    CHECK(nf >= 2 && nf <= 5, "ahead: %d front faces", nf);
    CHECK(fabs(xy[0][0] - 960) < 2 && xy[0][1] < xy[3][1], "ahead: nose on the centre line, above the tail (%.1f, %.1f)",
          xy[0][0], xy[0][1]);
    render_arrow("arrow-ahead", &a, &cx, &cy, rgb);

    arrow_in(&a, 0, 0, 0, 60, 0, FH_COL_CYAN);
    fh_arrow_project(&a, xy);
    double ang = nose_angle(xy);
    CHECK(ang > 30 && ang < 120, "+60: nose points right (%.0f degrees from up)", ang);
    render_arrow("arrow-right60", &a, &cx, &cy, rgb);
    CHECK(xy[0][0] > 960 + 100 && (xy[0][0] + xy[7][0]) / 2 > (xy[3][0] + xy[4][0] + xy[10][0] + xy[11][0]) / 4 + 150,
          "+60: nose right of the anchor and of the tail (%.0f; the near tail holds the centroid at %.0f)", xy[0][0], cx);
    CHECK(rgb[2] > rgb[0] + 60, "+60: cyan body and rim (r %.0f b %.0f)", rgb[0], rgb[2]);

    arrow_in(&a, 0, 0, 0, -60, 0, FH_COL_CYAN);
    fh_arrow_project(&a, xy);
    ang = nose_angle(xy);
    CHECK(ang < -30 && ang > -120, "-60: nose points left (%.0f)", ang);

    arrow_in(&a, 0, 0, 0, 180, 0, FH_COL_AMBER);
    fh_arrow_project(&a, xy);
    ang = nose_angle(xy);
    CHECK(fabs(ang) > 150, "behind: nose points down the screen (%.0f)", ang);
    render_arrow("arrow-behind", &a, &cx, &cy, rgb);
    CHECK(cy > 330, "behind: centroid below the anchor (%.0f)", cy);
    CHECK(rgb[0] > rgb[2] + 60 && rgb[1] > rgb[2], "behind: amber (r %.0f g %.0f b %.0f)", rgb[0], rgb[1], rgb[2]);

    arrow_in(&a, 0, 0, 0, 10, 55, FH_COL_CYAN);
    fh_arrow_project(&a, xy);
    ang = nose_angle(xy);
    CHECK(fabs(ang) < 30 && xy[0][1] < 330, "above: nose up (%.0f degrees, y %.0f)", ang, xy[0][1]);
    render_arrow("arrow-above", &a, &cx, &cy, rgb);

    arrow_in(&a, 0, 0, 0, 20, -50, FH_COL_CYAN);
    fh_arrow_project(&a, xy);
    ang = nose_angle(xy);
    CHECK(fabs(ang) > 120 && xy[0][1] > 330, "below: nose down (%.0f degrees, y %.0f)", ang, xy[0][1]);
    render_arrow("arrow-below", &a, &cx, &cy, rgb);

    arrow_in(&a, 0, 0, 0, 30, 5, FH_COL_CYAN);
    fh_arrow_project(&a, xy);
    double a0 = nose_angle(xy);
    arrow_in(&a, 0, 0, 30, 30, 5, FH_COL_CYAN);
    fh_arrow_project(&a, xy);
    double a30 = nose_angle(xy), d = a0 - a30;
    CHECK(d > 15 && d < 50, "roll 30: the arrow turns against the roll, %.0f to %.0f degrees", a0, a30);
    render_arrow("arrow-roll30", &a, &cx, &cy, rgb);

    arrow_in(&a, 0, 0, 0, 40, 0, FH_COL_GREY);
    a.conf = 15; a.style = FH_ARROW_OUTLINE;
    render_arrow("arrow-lowconf", &a, &cx, &cy, rgb);
    CHECK(lit() < 20000, "outline: no body (%ld pixels)", lit());

    reset();
    arrow_in(&a, 0, 0, 0, 215, 0, FH_COL_GREY);
    a.style = FH_ARROW_DASHED; a.size = 1.3f * 0.8f; a.fade = 0.7f; a.conf = 60;
    fh_arrow_draw(&arrow, &cv, &a);
    arrow_in(&a, 0, 0, 0, 35, 0, FH_COL_CYAN);
    a.conf = 60;
    fh_arrow_draw(&arrow, &cv, &a);
    CHECK(outside(&ABOX, 1) == 0, "ambiguous: both arrows inside the box");
    dump("arrow-ambiguous");

    reset();
    arrow_in(&a, 0, 0, 0, 45, 0, FH_COL_AMBER);
    a.style = FH_ARROW_FLAT_RING; a.conf = 0; a.fade = 0.5f;
    fh_arrow_project(&a, xy);
    ang = atan2(xy[0][0] - 960, -(xy[0][1] - 330)) / DEG;
    CHECK(fabs(ang - 45) < 1, "flat ring arrow: nose at the relative azimuth (%.1f)", ang);
    fh_arrow_draw(&arrow, &cv, &a);
    CHECK(outside(&ABOX, 1) == 0 && lit() > 500, "flat ring arrow: dashed outline inside the box (%ld)", lit());
    dump("arrow-flat-nocal");

    float u[3], s[3];
    dir(30, 10, u);
    fh_arrow_sway(u, 20, 0.5, s);
    double saz = atan2(s[1], s[0]) / DEG, sel = asin(-s[2]) / DEG;
    CHECK(fabs(saz - 50) < 0.1 && fabs(sel - 10) < 0.1, "sway: +sigma at a quarter period (%.2f, %.2f)", saz, sel);
}

/* ---- the minimap ---------------------------------------------------------------------------------------------- */

static fh_map map;
static fh_hud_in hin;

static void map_in(int state, double heat_az) {
    memset(&hin, 0, sizeof hin);
    hin.state = (uint8_t)state; hin.has_cal = 1; hin.conf = 80; hin.dist_m = 100; hin.dist_f = 1.6f; hin.level_db = -60;
    dir(heat_az, 0, hin.fix_u);
    for (int b = 0; b < 72; b++) {
        double d = fmod(b * 5 - heat_az + 540, 360) - 180;
        hin.heat_az[b] = (float)exp(-0.5 * (d / 12) * (d / 12));
        hin.ring_seen[b] = b < 60;
        hin.ring_db[b] = (float)(-60 - 10 * (1 - cos((b * 5 - heat_az) * DEG)));
    }
}

static void heat_centroid(int north, float yaw, float zero, const char *name, double *dx, double *dy) {
    static uint32_t base[W * H];
    int bx, by, bw, bh;
    fh_map_box(&map, &bx, &by, &bw, &bh);
    fh_map_init(&map, 1);
    map.ui = ui;
    reset();
    fh_hud_in quiet = hin;
    memset(quiet.heat_az, 0, sizeof quiet.heat_az);
    fh_map_draw(&map, &cv, &quiet, yaw, zero, north, 0, 1.0);
    memcpy(base, px, sizeof base);
    fh_map_init(&map, 1);
    map.ui = ui;
    reset();
    double t0 = now_us();
    fh_map_draw(&map, &cv, &hin, yaw, zero, north, 0, 1.0);
    double us = now_us() - t0;
    if (!nbudget || strcmp(table[nbudget - 1].name, "minimap")) account("minimap", 90000, (long)bw * bh, us);
    double sw = 0, sx = 0, sy = 0;
    for (int y = by; y < by + bh; y++)
        for (int x = bx; x < bx + bw; x++) {
            uint32_t p = px[y * W + x], q = base[y * W + x];
            double w = fabs((double)((p >> 16) & 255) - ((q >> 16) & 255)) + fabs((double)((p >> 8) & 255) - ((q >> 8) & 255));
            double r = hypot(x + 0.5 - map.cx, y + 0.5 - map.cy);
            if (r > 125) continue;
            sw += w; sx += w * (x + 0.5 - map.cx); sy += w * (y + 0.5 - map.cy);
        }
    *dx = sw > 0 ? sx / sw : 0;
    *dy = sw > 0 ? sy / sw : 0;
    box b = { bx, by, bw, bh };
    long out = outside(&b, 1);
    CHECK(out == 0, "%s: nothing outside the map box (%ld)", name, out);
    dump(name);
}

static void test_map(void) {
    double dx, dy;
    fh_map_init(&map, 1);
    CHECK(map.cx == 1600 && map.cy == 830, "map centre (%d, %d)", map.cx, map.cy);
    map_in(FH_ST_FIX, 90);
    heat_centroid(FH_MAP_HEADING_UP, 0, 0, "map-heading-yaw0", &dx, &dy);
    CHECK(dx > 30 && fabs(dy) < dx / 3, "heading up, yaw 0: the lobe at azimuth 90 is on the right (%.0f, %.0f)", dx, dy);
    heat_centroid(FH_MAP_HEADING_UP, 90, 0, "map-heading-yaw90", &dx, &dy);
    CHECK(dy < -30 && fabs(dx) < -dy / 3, "heading up, yaw 90: the lobe is ahead, at the top (%.0f, %.0f)", dx, dy);
    heat_centroid(FH_MAP_HEADING_UP, 180, 0, "map-heading-yaw180", &dx, &dy);
    CHECK(dx < -30 && fabs(dy) < -dx / 3, "heading up, yaw 180: the lobe is on the left (%.0f, %.0f)", dx, dy);
    heat_centroid(FH_MAP_NORTH_UP, 90, 0, "map-north-yaw90", &dx, &dy);
    CHECK(dx > 30 && fabs(dy) < dx / 3, "north up, yaw 90: the lobe stays on the right (%.0f, %.0f)", dx, dy);

    map_in(FH_ST_NOCAL, 90);
    hin.has_cal = 0;
    fh_map_init(&map, 1);
    reset();
    fh_map_draw(&map, &cv, &hin, 0, 0, FH_MAP_HEADING_UP, 30, 1.0);
    uint32_t right = px[map.cy * W + map.cx + 135], left = px[map.cy * W + map.cx - 135];
    CHECK(((right >> 16) & 255) + ((right >> 8) & 255) > ((left >> 16) & 255) + ((left >> 8) & 255),
          "no calibration: the rim is brightest toward the ring's peak (%06x right, %06x left)", right & 0xffffff,
          left & 0xffffff);
    dump("map-nocal");
    hin.state = FH_ST_FIX;
    hin.bearing_source = FH_PHASE_FIX;
    fh_map_draw(&map, &cv, &hin, 0, 0, FH_MAP_HEADING_UP, 30, 1.1);
    CHECK(map.peak_cell >= 0 && map.peak_cell / FH_MAP_CELLS == 18, "Phase heats the right lobe without a calibration");
    hin.state = FH_ST_NOCAL;
    hin.bearing_source = FH_LEVELS;
    fh_map_draw(&map, &cv, &hin, 0, 0, FH_MAP_HEADING_UP, 30, 1.2);
    CHECK(map.peak_cell < 0 && map.ring_hold[18] >= 0, "fallback drops Phase heat, not level history");

    memset(hin.ring_seen, 0, sizeof hin.ring_seen);
    hin.ring_seen[71] = hin.ring_seen[1] = 1;
    hin.ring_db[71] = hin.ring_db[1] = -55;
    fh_map_init(&map, 1);
    reset();
    fh_map_draw(&map, &cv, &hin, 0, 0, FH_MAP_NORTH_UP, 30, 1.0);
    CHECK((px[(map.cy - 135) * W + map.cx] & 255) > 180 && map.ring_hold[0] < 0,
          "bridge a skipped rim bin across north without recording a look");
    CHECK((px[map.cy * W + map.cx + 135] & 255) < 90, "leave the unswept arc grey");

    map_in(FH_ST_FIX, 180);
    memset(hin.heat_az, 0, sizeof hin.heat_az);
    hin.heat_az[17] = hin.heat_az[19] = 1;
    fh_map_init(&map, 1);
    reset();
    fh_map_draw(&map, &cv, &hin, 0, 0, FH_MAP_NORTH_UP, 30, 1.0);
    CHECK(((px[map.cy * W + map.cx + 72] >> 8) & 255) > 100 && map.heat_hold[18 * FH_MAP_CELLS + 12] == 0,
          "bridge an isolated heat gap only in the picture");
    CHECK(((px[map.cy * W + map.cx - 72] >> 8) & 255) < 100, "no heat on the opposite side");
    hin.mhz = 5695;
    memset(hin.ring_seen, 0, sizeof hin.ring_seen);
    memset(hin.heat_az, 0, sizeof hin.heat_az);
    reset();
    fh_map_draw(&map, &cv, &hin, 0, 0, FH_MAP_NORTH_UP, 30, 1.1);
    CHECK(map.ring_hold[17] < 0 && map.peak_cell < 0 && map.heat_hold[17 * FH_MAP_CELLS + 12] == 0,
          "changing the channel clears both holds and the peak");

    map_in(FH_ST_SEARCH, 0);
    fh_map_init(&map, 1);
    reset();
    fh_map_draw(&map, &cv, &hin, 0, 0, FH_MAP_HEADING_UP, 30, 2.0);
    dump("map-search");
}

/* ---- the calibration screen ----------------------------------------------------------------------------------- */

static uint32_t at(double deg, double r) {
    int x = (int)floor(FH_CAL_CX + sin(deg * DEG) * r), y = (int)floor(FH_CAL_CY - cos(deg * DEG) * r);
    return px[y * W + x] & 0xffffff;
}

static void test_cal(void) {
    memset(&hin, 0, sizeof hin);
    hin.state = FH_ST_CAL;
    hin.cal.active = 1; hin.cal.phase = FH_CAL_TURN; hin.cal.mode = FH_CAL_FULL; hin.cal.want = FH_CAL_WANT_DOWN;
    hin.cal.beacon_az = -40; hin.cal.beacon_el = 5; hin.cal.rate_dps = 30; hin.cal.progress = 0.4f;
    hin.best = 1; hin.level_db = -48;
    for (int i = 0; i < 4; i++) hin.ant_db[i] = -60 - 5 * i;
    for (int s = 0; s < 12; s++) hin.cal.fill[24 + s] = 1;
    hin.cal.fill[3] = 0.6f;
    hin.cal.fill[6] = 1;
    hin.cal.fill[48 + 6] = 1;
    reset();
    double t0 = now_us();
    fh_screens_cal(&cv, ui, &hin, 1.0);
    double us = now_us() - t0;
    account("calibration screen", 0, 0, us);
    uint32_t full = at(-75, 195), empty = at(90, 195), part = at(-45, 105), gap = at(-7.5, 195);
    CHECK(((full >> 16) & 255) > 120 && (full & 255) > 230, "full cell filled light cyan (%06x)", full);
    CHECK(((empty >> 16) & 255) < 20 && (empty & 255) < 40, "empty cell left dark (%06x)", empty);
    CHECK((part & 255) > ((part >> 16) & 255) + 60 && (part & 255) < (full & 255) + 1 && part != full,
          "half-filled cell in a blue step (%06x)", part);
    CHECK(gap == 0, "the gap between sectors stays clear (%06x)", gap);
    CHECK(at(-90, 105) == 0 && at(-90, 285) == 0, "Full leaves out the side cells that never count");
    CHECK(((at(-15, 195) >> 16) & 255) > 120 && at(15, 195) == 0 && ((at(-165, 195) >> 16) & 255) > 120,
          "cells 0, 1, 11 sit at 0, -15, -165 degrees: they fill clockwise as the head turns right");
    uint32_t nose = at(40, 334), cursor = at(40, fh_cal_el_to_r(5));
    CHECK((nose >> 16 & 255) < 90 && (nose >> 8 & 255) > 180 && (nose & 255) > 220,
          "turning right moves the nose marker clockwise: head at -beacon_az = 40 degrees (%06x)", nose);
    CHECK(at(-40, 334) == 0 && (cursor >> 16 & 255) > 200, "the cursor points at the cell being learned (%06x)", cursor);
    const box boxes[] = { { 168, 100, 468, 500 }, { 1344, 106, 400, 56 }, { 636, 176, 648, 668 }, { 520, 460, 130, 120 },
                          { 1270, 460, 130, 120 }, { 1496, 372, 248, 240 }, { 660, 850, 600, 24 }, { 260, 886, 1400, 104 } };
    long out = outside(boxes, 8);
    CHECK(out == 0, "calibration screen: nothing outside its boxes (%ld)", out);
    CHECK(!strcmp(fh_cal_now_text(&hin), "Look down a little, keep turning") && fh_cal_step(&hin) == 3, "a Full with the level band done asks for the turn looking down");
    dump("cal-turning");

    hin.cal.mode = FH_CAL_QUICK; hin.cal.want = 0; hin.cal.hint = FH_CAL_HINT_FAST;
    reset();
    fh_screens_cal(&cv, ui, &hin, 1.1);
    uint32_t quick = at(-75, 230), inner = at(-75, 110);
    CHECK(((quick >> 16) & 255) > 120 && (quick & 255) > 230 && inner == 0, "Quick draws one band (%06x, %06x inside it)", quick, inner);
    CHECK(outside(boxes, 8) == 0 && !strcmp(fh_cal_now_text(&hin), "Too fast: slow down"), "a hint takes the line that says what to do");
    char next[128];
    fh_cal_next_text(&hin, next, sizeof next);
    CHECK(!strcmp(next, "Paused at 40%"), "and the line under it says the count stands still (%s)", next);
    hin.cal.hint = FH_CAL_HINT_CLOSE;
    fh_cal_next_text(&hin, next, sizeof next);
    CHECK(strstr(next, "40%") && !strstr(next, "step back"), "a strong signal does not ask the user to walk during the turn");
    hin.cal.hint = FH_CAL_HINT_SIGNAL;
    fh_cal_next_text(&hin, next, sizeof next);
    CHECK(!strcmp(fh_cal_now_text(&hin), "Turn the drone on") && !strcmp(next, "Paused at 40%"), "the signal gone in the turn: Turn the drone on, %s", next);
    hin.cal.hint = 0;
    fh_cal_next_text(&hin, next, sizeof next);
    CHECK(!strcmp(fh_cal_now_text(&hin), "Turn slowly in place") && fh_cal_step(&hin) == 2 && !strcmp(next, "Keep turning: 40%. It ends by itself"),
          "Quick: the turn is step 3 (%s)", next);
    dump("cal-quick-fast");

    memset(&hin.cal, 0, sizeof hin.cal);
    hin.cal.active = 1; hin.cal.hint = FH_CAL_HINT_SIGNAL;
    reset();
    fh_screens_cal(&cv, ui, &hin, 1.0);
    out = outside(boxes, 8);
    CHECK(out == 0 && !strcmp(fh_cal_now_text(&hin), "Turn the drone on") && fh_cal_step(&hin) == 0, "ready without a signal: Turn the drone on (%ld outside, step %d)", out, fh_cal_step(&hin));
    hin.cal.hint = FH_CAL_HINT_RADIO;
    CHECK(!strcmp(fh_cal_now_text(&hin), "No radio levels") && fh_cal_step(&hin) == 0 && !fh_src_fix(&hin), "ready without radio levels: No radio levels");
    hin.src_state = FH_SRC_ST_FULL;
    reset();
    fh_screens_cal(&cv, ui, &hin, 1.0);
    CHECK(outside(boxes, 8) == 0 && !strcmp(fh_cal_now_text(&hin), "Radio log full") && !strcmp(fh_src_fix(&hin), "Restart goggles") &&
          !strcmp(fh_state_word(&hin), "Radio log full"), "the radio log full: Radio log full, Restart goggles");
    dump("cal-log-full");
    hin.src_state = FH_SRC_ST_OK; hin.cal.hint = 0;
    CHECK(!strcmp(fh_cal_now_text(&hin), "Face the drone, press OK") && fh_cal_step(&hin) == 1, "ready with a signal: Face the drone, press OK");
    hin.cal.hint = FH_CAL_HINT_STEEP;
    reset();
    fh_screens_cal(&cv, ui, &hin, 1.0);
    fh_cal_next_text(&hin, next, sizeof next);
    CHECK(outside(boxes, 8) == 0 && !strcmp(fh_cal_now_text(&hin), "Too steep: step back") && !strstr(next, "OK"),
          "do not ask for OK when tilt prevents starting");
    hin.cal.hint = FH_CAL_HINT_FAR;
    reset();
    fh_screens_cal(&cv, ui, &hin, 1.0);
    fh_cal_next_text(&hin, next, sizeof next);
    CHECK(outside(boxes, 8) == 0 && !strcmp(fh_cal_now_text(&hin), "Face the drone, press OK") && !strcmp(next, "Too far: go closer. Back leaves"),
          "ready with a weak signal: OK still starts, the line under it says %s", next);
    hin.cal.hint = 0;
    dump("cal-ready");

    for (int i = 0; i < 72; i++) hin.cal.fill[i] = 1;
    hin.cal.active = 0; hin.cal.shown = 1; hin.cal.phase = FH_CAL_DONE; hin.cal.mode = FH_CAL_FULL;
    hin.cal.verdict = FH_CAL_USABLE;
    hin.cal.resid = 5.1f; hin.cal.split = 1.6f; hin.cal.discr = 3.4f; hin.cal.fb = 6; hin.cal.cover = 92; hin.cal.xerr = 15;
    reset();
    fh_screens_cal(&cv, ui, &hin, 1.3);
    out = outside(boxes, 8);
    CHECK(out == 0 && fh_cal_step(&hin) == 9, "the result: nothing outside the boxes (%ld)", out);
    dump("cal-done");
    hin.cal.verdict = -1; hin.cal.why = FH_CAL_WHY_TURN; hin.cal.cover = 50;
    reset();
    fh_screens_cal(&cv, ui, &hin, 1.3);
    CHECK(outside(boxes, 8) == 0 && !strcmp(fh_cal_now_text(&hin), "Turn more") && !strcmp(fh_cal_why_fix(hin.cal.why), "Go all the way round"),
          "a failure says why in two words and what to do");
    dump("cal-failed");
    CHECK(fabs(fh_cal_el_to_r(90) - 70) < 0.01 && fabs(fh_cal_el_to_r(0) - 195) < 0.01 &&
          fabs(fh_cal_el_to_r(-90) - 320) < 0.01, "elevation to radius");
}

int main(void) {
    ppm_dir = getenv("FH_TEST_PPM");
    if (!getenv("TG_UI_FONTS")) {
        static char p[1024];
        const char *f = __FILE__, *sl = strrchr(f, '/');
        snprintf(p, sizeof p, "%.*s/../../../device/lib/ui/font", sl ? (int)(sl - f) : 1, sl ? f : ".");
        setenv("TG_UI_FONTS", p, 1);
    }
    ui = tg_ui_open("fh_arrow_test");
    if (!ui) { printf("FAIL tg_ui_open (fonts in TG_UI_FONTS?)\n"); return 1; }
    px = tg_ui_pixels(ui);

    test_arrow();
    test_map();
    test_cal();

    printf("\nelement               plan px  box px   tiles px  drawn px  host us\n");
    for (int i = 0; i < nbudget; i++)
        printf("%-20s %8ld %8ld %9ld %9ld %8.0f\n", table[i].name, table[i].plan, table[i].box_px, table[i].tiles_px,
               table[i].drawn, table[i].us);
    for (int i = 0; i < nbudget; i++) {
        if (!strcmp(table[i].name, "minimap"))
            CHECK(table[i].tiles_px <= 6 * 6 * FH_TILE * FH_TILE, "minimap converts at most 6 x 6 tiles");
        if (!strncmp(table[i].name, "arrow", 5))
            CHECK(table[i].tiles_px <= 9 * 6 * FH_TILE * FH_TILE, "arrow converts at most its box's 9 x 6 tiles");
    }
    tg_ui_close(ui);
    printf("%s: %d failed\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
