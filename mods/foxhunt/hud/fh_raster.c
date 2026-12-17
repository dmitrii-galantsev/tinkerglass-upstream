// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_raster.h"
#include <math.h>
#include <string.h>


static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int iclamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static inline int64_t clamp64(int64_t v, int64_t lo, int64_t hi) { return v < lo ? lo : v > hi ? hi : v; }

static unsigned isqrt64(uint64_t v) {
    if (v < 2) return (unsigned)v;
    uint64_t r = (uint64_t)sqrt((double)v);
    while (r * r > v) r--;
    while ((r + 1) * (r + 1) <= v) r++;
    return (unsigned)r;
}

static int16_t g_sin[FH_ANG_TURN], g_cos[FH_ANG_TURN];
static uint8_t g_atan[1025];
static int g_tables;

static void tables(void) {
    if (g_tables) return;
    for (int i = 0; i < FH_ANG_TURN; i++) {
        const double a = 2 * 3.14159265358979323846 * i / FH_ANG_TURN;
        g_sin[i] = (int16_t)lrint(sin(a) * 16384);
        g_cos[i] = (int16_t)lrint(cos(a) * 16384);
    }
    for (int i = 0; i <= 1024; i++) g_atan[i] = (uint8_t)lrint(atan(i / 1024.0) / (2 * 3.14159265358979323846) * FH_ANG_TURN);
    g_tables = 1;
}

int fh_atan2_ang(int dx, int dy) {
    tables();
    const int X = dx, Y = -dy;
    const int ax = X < 0 ? -X : X, ay = Y < 0 ? -Y : Y;
    if (!ax && !ay) return 0;
    int t;
    if (ax <= ay) t = g_atan[(int)((int64_t)ax * 1024 / ay)];
    else t = 256 - g_atan[(int)((int64_t)ay * 1024 / ax)];
    int a;
    if (X >= 0) a = Y >= 0 ? t : 512 - t;
    else a = Y < 0 ? 512 + t : 1024 - t;
    return a & (FH_ANG_TURN - 1);
}

void fh_cv_init(fh_canvas *c, uint32_t *px, int w, int h, fh_dirty *d) {
    memset(c, 0, sizeof *c);
    c->px = px;
    c->w = w;
    c->h = h;
    c->stride = w;
    c->cx1 = w;
    c->cy1 = h;
    c->dirty = d;
    tables();
}

void fh_cv_init_a8(fh_canvas *c, uint8_t *a8, int ox, int oy, int w, int h) {
    memset(c, 0, sizeof *c);
    c->a8 = a8;
    c->ox = ox;
    c->oy = oy;
    c->w = w;
    c->h = h;
    c->stride = w;
    c->cx0 = ox;
    c->cy0 = oy;
    c->cx1 = ox + w;
    c->cy1 = oy + h;
    tables();
}

void fh_cv_clip(fh_canvas *c, int x, int y, int w, int h) {
    c->cx0 = imax(x, c->ox);
    c->cy0 = imax(y, c->oy);
    c->cx1 = imin(x + w, c->ox + c->w);
    c->cy1 = imin(y + h, c->oy + c->h);
}

void fh_cv_unclip(fh_canvas *c) {
    c->cx0 = c->ox;
    c->cy0 = c->oy;
    c->cx1 = c->ox + c->w;
    c->cy1 = c->oy + c->h;
}

void fh_cv_mark(fh_canvas *c, int x, int y, int w, int h) {
    if (!c->dirty) return;
    const int x0 = imax(x, c->cx0), y0 = imax(y, c->cy0), x1 = imin(x + w, c->cx1), y1 = imin(y + h, c->cy1);
    if (x0 < x1 && y0 < y1) fh_dirty_add(c->dirty, x0, y0, x1 - x0, y1 - y0);
}

#define at fh_cv_at
#define put fh_cv_put
static inline int inside(const fh_canvas *c, int x, int y) { return x >= c->cx0 && x < c->cx1 && y >= c->cy0 && y < c->cy1; }

void fh_blend_px(fh_canvas *c, int x, int y, uint32_t argb) {
    if (!inside(c, x, y)) return;
    put(c, x, y, argb, 255);
    fh_cv_mark(c, x, y, 1, 1);
}

static void span(fh_canvas *c, int y, int x0, int x1, uint32_t argb) {
    const unsigned a = argb >> 24;
    if (!a) return;
    if (a == 255 && c->px) {
        uint32_t *p = c->px + at(c, x0, y);
        const uint32_t v = argb | 0xff000000u;
        for (int x = x0; x < x1; x++) *p++ = v;
        return;
    }
    if (a == 255 && c->a8) { memset(c->a8 + at(c, x0, y), 255, (size_t)(x1 - x0)); return; }
    for (int x = x0; x < x1; x++) put(c, x, y, argb, 255);
}

void fh_fill_rect(fh_canvas *c, int x, int y, int w, int h, uint32_t argb) {
    const int x0 = imax(x, c->cx0), y0 = imax(y, c->cy0), x1 = imin(x + w, c->cx1), y1 = imin(y + h, c->cy1);
    if (x0 >= x1 || y0 >= y1) return;
    if (c->px && argb >> 24 == 255 && x1 - x0 >= 64) {
        span(c, y0, x0, x1, argb);
        const uint32_t *first = c->px + at(c, x0, y0);
        for (int yy = y0 + 1; yy < y1; yy++) memcpy(c->px + at(c, x0, yy), first, (size_t)(x1 - x0) * 4);
    } else for (int yy = y0; yy < y1; yy++) span(c, yy, x0, x1, argb);
    fh_cv_mark(c, x0, y0, x1 - x0, y1 - y0);
}

void fh_cv_clear(fh_canvas *c, int x, int y, int w, int h, uint32_t argb) {
    const int x0 = imax(x, c->cx0), y0 = imax(y, c->cy0), x1 = imin(x + w, c->cx1), y1 = imin(y + h, c->cy1);
    if (x0 >= x1 || y0 >= y1) return;
    for (int yy = y0; yy < y1; yy++) {
        if (c->a8) memset(c->a8 + at(c, x0, yy), (int)(argb >> 24), (size_t)(x1 - x0));
        else {
            uint32_t *p = c->px + at(c, x0, yy);
            for (int xx = x0; xx < x1; xx++) *p++ = argb;
        }
    }
    fh_cv_mark(c, x0, y0, x1 - x0, y1 - y0);
}

void fh_hline(fh_canvas *c, int x, int y, int w, uint32_t argb) { fh_fill_rect(c, x, y, w, 1, argb); }
void fh_vline(fh_canvas *c, int x, int y, int h, uint32_t argb) { fh_fill_rect(c, x, y, 1, h, argb); }

/* coverage of an edge at squared distance d2 from the centre, radius r2, both in half pixels (pixel centres sit on
 * odd values of the doubled coordinates) */
/* 128 + num * 255 / den clamped to 0..255 (den > 0), dividing only inside the antialiased band */
static inline int edge_cov(int64_t num, int64_t den) {
    const int64_t n = num * 255;
    if (n >= 127 * den) return 255;
    if (n <= -128 * den) return 0;
    return 128 + (int)(n / den);
}

static inline int edge_out(int d2, int r2) { return edge_cov((int64_t)r2 * r2 - d2, 4 * (int64_t)r2); }

static inline int edge_in(int d2, int r2) {
    if (r2 <= 0) return 255;
    return edge_cov((int64_t)d2 - (int64_t)r2 * r2, 4 * (int64_t)r2);
}

static int rrect_cov(int x, int y, int w, int h, int r, int px, int py) {
    if (px < x || px >= x + w || py < y || py >= y + h) return 0;
    int cx, cy;
    if (px < x + r) cx = x + r; else if (px >= x + w - r) cx = x + w - r; else return 255;
    if (py < y + r) cy = y + r; else if (py >= y + h - r) cy = y + h - r; else return 255;
    const int dx = 2 * px + 1 - 2 * cx, dy = 2 * py + 1 - 2 * cy;
    return edge_out(dx * dx + dy * dy, 2 * r);
}

void fh_fill_rrect(fh_canvas *c, int x, int y, int w, int h, int r, uint32_t argb) {
    if (w <= 0 || h <= 0) return;
    r = imax(0, imin(r, imin(w, h) / 2));
    if (!r) { fh_fill_rect(c, x, y, w, h, argb); return; }
    const int x0 = imax(x, c->cx0), y0 = imax(y, c->cy0), x1 = imin(x + w, c->cx1), y1 = imin(y + h, c->cy1);
    if (x0 >= x1 || y0 >= y1) return;
    for (int yy = y0; yy < y1; yy++) {
        if (yy >= y + r && yy < y + h - r) { span(c, yy, x0, x1, argb); continue; }
        const int m0 = imax(x0, x + r), m1 = imin(x1, x + w - r);
        for (int xx = x0; xx < imin(x1, x + r); xx++) {
            const int cv = rrect_cov(x, y, w, h, r, xx, yy);
            if (cv) put(c, xx, yy, argb, (unsigned)cv);
        }
        if (m0 < m1) span(c, yy, m0, m1, argb);
        for (int xx = imax(x0, x + w - r); xx < x1; xx++) {
            const int cv = rrect_cov(x, y, w, h, r, xx, yy);
            if (cv) put(c, xx, yy, argb, (unsigned)cv);
        }
    }
    fh_cv_mark(c, x0, y0, x1 - x0, y1 - y0);
}

void fh_stroke_rrect(fh_canvas *c, int x, int y, int w, int h, int r, int t, uint32_t argb) {
    if (w <= 0 || h <= 0 || t <= 0) return;
    r = imax(0, imin(r, imin(w, h) / 2));
    const int x0 = imax(x, c->cx0), y0 = imax(y, c->cy0), x1 = imin(x + w, c->cx1), y1 = imin(y + h, c->cy1);
    if (x0 >= x1 || y0 >= y1) return;
    const int ri = imax(0, r - t);
    for (int yy = y0; yy < y1; yy++) {
        const int band = yy < y + t || yy >= y + h - t;
        const int zone = imax(t, r);
        for (int xx = x0; xx < x1; xx++) {
            const int inner_x = xx >= x + zone && xx < x + w - zone;
            if (!band && inner_x) { xx = x + w - zone - 1; continue; }
            int co = rrect_cov(x, y, w, h, r, xx, yy);
            int ci = rrect_cov(x + t, y + t, w - 2 * t, h - 2 * t, ri, xx, yy);
            const int cv = imin(co, 255 - ci);
            if (cv > 0) put(c, xx, yy, argb, (unsigned)cv);
        }
    }
    fh_cv_mark(c, x0, y0, x1 - x0, y1 - y0);
}

/* A segment with round caps, q4 coordinates. The loop runs along the longer axis; `sw` plots transposed. */
static void line_core(fh_canvas *c, int64_t ax, int64_t ay, int64_t bx, int64_t by, int hw, uint32_t argb, int sw) {
    const int64_t dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
    const int64_t len = (int64_t)isqrt64((uint64_t)len2);
    const int reach = hw + FH_Q4;
    const int cmin = sw ? c->cy0 : c->cx0, cmax = sw ? c->cy1 : c->cx1;
    const int omin = sw ? c->cx0 : c->cy0, omax = sw ? c->cx1 : c->cy1;
    const int64_t lo = (ax < bx ? ax : bx) - reach, hi = (ax > bx ? ax : bx) + reach;
    const int p0 = (int)clamp64(lo >> 4, cmin, cmax), p1 = (int)clamp64((hi >> 4) + 1, cmin, cmax);
    const int64_t adx = dx < 0 ? -dx : dx;
    const int64_t ext = (adx ? ((int64_t)reach * len + adx - 1) / adx : 0) + FH_Q4;
    for (int p = p0; p < p1; p++) {
        const int64_t X = (int64_t)p * 16 + 8;
        int64_t o0l, o1l;
        if (adx) {
            const int64_t yc = ay + dy * (X - ax) / dx;
            o0l = (yc - ext) >> 4;
            o1l = ((yc + ext) >> 4) + 1;
        } else {
            o0l = ((ay < by ? ay : by) - reach) >> 4;
            o1l = (((ay > by ? ay : by) + reach) >> 4) + 1;
        }
        const int o0 = (int)clamp64(o0l, omin, omax), o1 = (int)clamp64(o1l, omin, omax);
        for (int o = o0; o < o1; o++) {
            const int64_t Y = (int64_t)o * 16 + 8;
            const int64_t px = X - ax, py = Y - ay;
            const int64_t t = px * dx + py * dy;
            int64_t dist;
            if (t <= 0) dist = isqrt64((uint64_t)(px * px + py * py));
            else if (t >= len2) {
                const int64_t qx = X - bx, qy = Y - by;
                dist = isqrt64((uint64_t)(qx * qx + qy * qy));
            } else {
                int64_t cr = px * dy - py * dx;
                if (cr < 0) cr = -cr;
                dist = len ? cr / len : 0;
            }
            const int64_t v = 128 + (hw - dist) * 255 / FH_Q4;
            if (v <= 0) continue;
            const unsigned cov = v > 255 ? 255 : (unsigned)v;
            if (sw) put(c, o, p, argb, cov); else put(c, p, o, argb, cov);
        }
    }
}

void fh_line_aa(fh_canvas *c, int x0, int y0, int x1, int y1, int width_q4, uint32_t argb) {
    const int hw = imax(width_q4, 1) / 2;
    const int reach = hw + FH_Q4;
    const int bx0 = ((x0 < x1 ? x0 : x1) - reach) >> 4, bx1 = (((x0 > x1 ? x0 : x1) + reach) >> 4) + 1;
    const int by0 = ((y0 < y1 ? y0 : y1) - reach) >> 4, by1 = (((y0 > y1 ? y0 : y1) + reach) >> 4) + 1;
    fh_cv_mark(c, bx0, by0, bx1 - bx0, by1 - by0);
    const int adx = x1 > x0 ? x1 - x0 : x0 - x1, ady = y1 > y0 ? y1 - y0 : y0 - y1;
    if (adx >= ady) line_core(c, x0, y0, x1, y1, hw, argb, 0);
    else line_core(c, y0, x0, y1, x1, hw, argb, 1);
}

static inline int64_t edge_fn(int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py) {
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

static inline int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
    return q;
}

/* top-left rule for a triangle that is positive under edge_fn: a point on the edge counts on the top or left side */
static inline int is_tl(int64_t ax, int64_t ay, int64_t bx, int64_t by) { return by < ay || (by == ay && bx > ax); }

static void tri_core(fh_canvas *c, int64_t x0, int64_t y0, int64_t x1, int64_t y1, int64_t x2, int64_t y2, uint32_t argb) {
    int64_t area = edge_fn(x0, y0, x1, y1, x2, y2);
    if (!area) return;
    if (area < 0) {
        int64_t t = x1; x1 = x2; x2 = t;
        t = y1; y1 = y2; y2 = t;
    }
    const int64_t minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    const int64_t maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    const int64_t miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    const int64_t maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    const int bx0 = imax((int)(minx >> 4) - 1, c->cx0), bx1 = imin((int)(maxx >> 4) + 2, c->cx1);
    const int by0 = imax((int)(miny >> 4) - 1, c->cy0), by1 = imin((int)(maxy >> 4) + 2, c->cy1);
    if (bx0 >= bx1 || by0 >= by1) return;
    const int64_t vx[3] = { x0, x1, x2 }, vy[3] = { y0, y1, y2 };
    for (int y = by0; y < by1; y++) {
        const int64_t Y = (int64_t)y * 16 + 8;
        int kmin = 0, kmax = bx1 - bx0 - 1;
        for (int i = 0; i < 3 && kmin <= kmax; i++) {
            const int j = (i + 1) % 3, k = (i + 2) % 3;
            const int64_t ax = vx[j], ay = vy[j], bx = vx[k], by = vy[k];
            const int64_t bias = is_tl(ax, ay, bx, by) ? 0 : 1;
            const int64_t X0 = (int64_t)bx0 * 16 + 8;
            const int64_t v = edge_fn(ax, ay, bx, by, X0, Y);
            const int64_t s = -(by - ay) * 16;
            if (s == 0) { if (v < bias) kmin = kmax + 1; continue; }
            if (s > 0) { const int64_t k0 = -floor_div(v - bias, s); kmin = imax(kmin, (int)(k0 < -1000000 ? -1000000 : k0 > 1000000 ? 1000000 : k0)); }
            else {
                const int64_t k1 = floor_div(v - bias, -s);
                kmax = imin(kmax, (int)(k1 < -1000000 ? -1000000 : k1 > 1000000 ? 1000000 : k1));
            }
        }
        if (kmin > kmax) continue;
        span(c, y, bx0 + kmin, bx0 + kmax + 1, argb);
    }
}

void fh_fill_tri(fh_canvas *c, int x0, int y0, int x1, int y1, int x2, int y2, uint32_t argb) {
    const int mnx = imin(x0, imin(x1, x2)), mxx = imax(x0, imax(x1, x2));
    const int mny = imin(y0, imin(y1, y2)), mxy = imax(y0, imax(y1, y2));
    fh_cv_mark(c, (mnx >> 4) - 1, (mny >> 4) - 1, ((mxx - mnx) >> 4) + 3, ((mxy - mny) >> 4) + 3);
    tri_core(c, x0, y0, x1, y1, x2, y2, argb);
}

void fh_fill_poly(fh_canvas *c, const int32_t *xy, int n, uint32_t argb) {
    if (n < 3) return;
    int32_t mnx = xy[0], mxx = xy[0], mny = xy[1], mxy = xy[1];
    int64_t area2 = 0;
    for (int i = 0; i < n; i++) {
        const int j = (i + 1) % n;
        mnx = xy[2 * i] < mnx ? xy[2 * i] : mnx;
        mxx = xy[2 * i] > mxx ? xy[2 * i] : mxx;
        mny = xy[2 * i + 1] < mny ? xy[2 * i + 1] : mny;
        mxy = xy[2 * i + 1] > mxy ? xy[2 * i + 1] : mxy;
        area2 += (int64_t)xy[2 * i] * xy[2 * j + 1] - (int64_t)xy[2 * j] * xy[2 * i + 1];
    }
    fh_cv_mark(c, (mnx >> 4) - 1, (mny >> 4) - 1, ((mxx - mnx) >> 4) + 3, ((mxy - mny) >> 4) + 3);
    for (int i = 1; i + 1 < n; i++) {
        if (area2 >= 0) tri_core(c, xy[0], xy[1], xy[2 * i], xy[2 * i + 1], xy[2 * i + 2], xy[2 * i + 3], argb);
        else tri_core(c, xy[0], xy[1], xy[2 * i + 2], xy[2 * i + 3], xy[2 * i], xy[2 * i + 1], argb);
    }
}

/* r0 == 0 for a disc; the hollow of a ring is skipped row by row */
static void ring_core(fh_canvas *c, int cx, int cy, int r0, int r1, uint32_t argb,
                      int a0, int a1, int arc) {
    if (r1 <= 0 || r1 <= r0) return;
    const int y0 = imax(cy - r1 - 1, c->cy0), y1 = imin(cy + r1 + 2, c->cy1);
    const int xa = imax(cx - r1 - 1, c->cx0), xb = imin(cx + r1 + 2, c->cx1);
    if (y0 >= y1 || xa >= xb) return;
    const int r2o = 2 * r1, r2i = 2 * r0;
    const int64_t out2 = (int64_t)(r2o + 2) * (r2o + 2);
    const int64_t hole2 = r2i > 2 ? (int64_t)(r2i - 2) * (r2i - 2) : -1;
    int sweep = 0, n0x = 0, n0y = 0, n1x = 0, n1y = 0;
    if (arc) {
        sweep = a1 - a0;
        if (sweep >= FH_ANG_TURN) arc = 0;
        else if (sweep <= 0) return;
        else {
            const int i0 = a0 & (FH_ANG_TURN - 1), i1 = a1 & (FH_ANG_TURN - 1);
            n0x = g_cos[i0]; n0y = g_sin[i0];
            n1x = -g_cos[i1]; n1y = -g_sin[i1];
        }
    }
    for (int y = y0; y < y1; y++) {
        const int dy = y - cy, dy2 = 2 * dy;
        const int64_t rem = out2 - (int64_t)dy2 * dy2;
        if (rem <= 0) continue;
        const int xo = (int)(isqrt64((uint64_t)rem) / 2) + 1;
        int xi = -1;
        if (hole2 > 0) {
            const int64_t hr = hole2 - (int64_t)dy2 * dy2;
            if (hr > 0) xi = (int)(isqrt64((uint64_t)hr) / 2);
        }
        for (int x = imax(cx - xo, xa); x < imin(cx + xo + 1, xb); x++) {
            const int dx = x - cx;
            if (xi >= 0 && dx >= -xi && dx <= xi) { x = cx + xi; continue; }
            const int dx2 = 2 * dx;
            const int d2 = dx2 * dx2 + dy2 * dy2;
            int cov = edge_out(d2, r2o);
            if (!cov) continue;
            if (r2i) cov = imin(cov, edge_in(d2, r2i));
            if (arc && cov) {
                const int s1 = (int)(((int64_t)dx * n0x + (int64_t)dy * n0y) * 255 >> 14);
                const int s2 = (int)(((int64_t)dx * n1x + (int64_t)dy * n1y) * 255 >> 14);
                const int c1 = iclamp(128 + s1, 0, 255), c2 = iclamp(128 + s2, 0, 255);
                cov = cov * (sweep <= FH_ANG_TURN / 2 ? imin(c1, c2) : imax(c1, c2)) / 255;
            }
            if (cov) put(c, x, y, argb, (unsigned)cov);
        }
    }
}

void fh_fill_disc(fh_canvas *c, int cx, int cy, int r, uint32_t argb) {
    fh_cv_mark(c, cx - r - 1, cy - r - 1, 2 * r + 3, 2 * r + 3);
    ring_core(c, cx, cy, 0, r, argb, 0, 0, 0);
}

void fh_ring(fh_canvas *c, int cx, int cy, int r0, int r1, uint32_t argb) {
    fh_cv_mark(c, cx - r1 - 1, cy - r1 - 1, 2 * r1 + 3, 2 * r1 + 3);
    ring_core(c, cx, cy, r0, r1, argb, 0, 0, 0);
}

void fh_arc(fh_canvas *c, int cx, int cy, int r0, int r1, int a0, int a1, uint32_t argb) {
    fh_cv_mark(c, cx - r1 - 1, cy - r1 - 1, 2 * r1 + 3, 2 * r1 + 3);
    ring_core(c, cx, cy, r0, r1, argb, a0, a1, 1);
}

static inline void blend_run(uint32_t *px, const uint8_t *cov, int n, unsigned cr, unsigned cg, unsigned cb, unsigned alpha) {
    for (int i = 0; i < n; i++) {
        const unsigned a = (unsigned)DIV255(cov[i] * alpha), ia = 255 - a;
        const uint32_t p = px[i];
        px[i] = (a ? 0xff000000u : p & 0xff000000u) | (uint32_t)DIV255(cr * a + ((p >> 16) & 255) * ia) << 16 |
                (uint32_t)DIV255(cg * a + ((p >> 8) & 255) * ia) << 8 | (uint32_t)DIV255(cb * a + (p & 255) * ia);
    }
}

#ifdef __aarch64__
#include <arm_neon.h>

/* DIV255 of eight 16 bit values, exactly: (x + 128 + ((x + 128) >> 8)) >> 8 */
static inline uint8x8_t div255_8(uint16x8_t x) { return vrshrn_n_u16(vrsraq_n_u16(x, x, 8), 8); }

/* eight pixels at alpha a, colour (r, g, b) per pixel: fh_cv_put's arithmetic */
static inline void blend8(uint32_t *px, uint8x8_t a, uint8x8_t r, uint8x8_t g, uint8x8_t b) {
    uint8x8x4_t d = vld4_u8((const uint8_t *)px);          /* b, g, r, a */
    const uint8x8_t ia = vmvn_u8(a);
    d.val[0] = div255_8(vmlal_u8(vmull_u8(b, a), d.val[0], ia));
    d.val[1] = div255_8(vmlal_u8(vmull_u8(g, a), d.val[1], ia));
    d.val[2] = div255_8(vmlal_u8(vmull_u8(r, a), d.val[2], ia));
    d.val[3] = vorr_u8(d.val[3], vtst_u8(a, a));
    vst4_u8((uint8_t *)px, d);
}
#endif

/* runs of 8 empty coverage bytes are skipped */
void fh_blend_row_a8(uint32_t *px, const uint8_t *cov, int n, uint32_t rgb, int alpha) {
    const unsigned cr = (rgb >> 16) & 255, cg = (rgb >> 8) & 255, cb = rgb & 255;
    int i = 0;
#ifdef __aarch64__
    const uint8x8_t vr = vdup_n_u8((uint8_t)cr), vg = vdup_n_u8((uint8_t)cg), vb = vdup_n_u8((uint8_t)cb),
                    va = vdup_n_u8((uint8_t)alpha);
    for (; i + 8 <= n; i += 8) {
        const uint8x8_t c = vld1_u8(cov + i);
        if (!vget_lane_u64(vreinterpret_u64_u8(c), 0)) continue;
        blend8(px + i, div255_8(vmull_u8(c, va)), vr, vg, vb);
    }
#else
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, cov + i, 8);
        if (w) blend_run(px + i, cov + i, 8, cr, cg, cb, (unsigned)alpha);
    }
#endif
    blend_run(px + i, cov + i, n - i, cr, cg, cb, (unsigned)alpha);
}

void fh_blend_row_ids(uint32_t *px, const uint8_t *ids, int n, const uint32_t pal[16]) {
    int i = 0;
#ifdef __aarch64__
    uint8_t t[4][16];
    for (int k = 0; k < 16; k++)
        for (int c = 0; c < 4; c++) t[c][k] = (uint8_t)(pal[k] >> (8 * c));
    const uint8x16_t tb = vld1q_u8(t[0]), tg = vld1q_u8(t[1]), tr = vld1q_u8(t[2]), ta = vld1q_u8(t[3]);
    for (; i + 8 <= n; i += 8) {
        const uint8x8_t id = vld1_u8(ids + i);
        if (!vget_lane_u64(vreinterpret_u64_u8(id), 0)) continue;
        blend8(px + i, vqtbl1_u8(ta, id), vqtbl1_u8(tr, id), vqtbl1_u8(tg, id), vqtbl1_u8(tb, id));
    }
#endif
    for (; i < n; i++) {
        if (!ids[i]) continue;
        const uint32_t c = pal[ids[i] & 15];
        const uint8_t a = (uint8_t)(c >> 24);
        blend_run(px + i, &a, 1, (c >> 16) & 255, (c >> 8) & 255, c & 255, 255);
    }
}

void fh_blit_a8(fh_canvas *c, const fh_canvas *layer, uint32_t rgb, int alpha) {
    const int x0 = imax(c->cx0, layer->cx0), y0 = imax(c->cy0, layer->cy0);
    const int x1 = imin(c->cx1, layer->cx1), y1 = imin(c->cy1, layer->cy1);
    if (x0 >= x1 || y0 >= y1) return;
    alpha = iclamp(alpha, 0, 255);
    const uint32_t col = rgb & 0x00ffffffu;
    for (int y = y0; y < y1; y++) {
        const uint8_t *src = layer->a8 + at(layer, x0, y);
        if (c->px) { fh_blend_row_a8(c->px + at(c, x0, y), src, x1 - x0, col, alpha); continue; }
        for (int x = x0; x < x1; x++, src++) {
            if (!*src) continue;
            const unsigned a = (unsigned)DIV255(*src * alpha);
            if (a) put(c, x, y, col | (a << 24), 255);
        }
    }
    fh_cv_mark(c, x0, y0, x1 - x0, y1 - y0);
}
