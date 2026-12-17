// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_hud.h"
#include "fh_screens.h"
#include "../core/fh_math.h"
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BG FH_MAP_BG
#define PLATE 0xbd060e1au
#define EDGE 0x4d50d7ffu
#define INK 0xffe8f6ffu
#define DIM 0xff7f9bb0u
#define DEG (FH_PI / 180.0)

#define ARROW_SIZE 1.3f
#define SWAY_MIN_HZ 25
#define AMBIG_FADE 0.55f
#define MAP_TURN_S 0.045
#define MAP_IDLE_S 0.095
#define BARS_MIN_S 0.1
#define CAL_MIN_S (1.0 / 15)
#define PLOG_MIN_S 0.1
#define PLOG_HEAD_MIN_S 0.05
#define MARK_FLASH_S 1.0
#define ARROW_RING_MIN_Q 0.05f

typedef struct { float x, y, z; } v3;
enum { IC_SEARCH, IC_TURN, IC_FIX, IC_BEHIND, IC_NEAR, IC_LOST, IC_NOCAL, IC_STALE, IC_UP, IC_DOWN, IC_LEFT, IC_RIGHT,
       IC_COUNT };

static const struct { const char *s[4]; const char *f[1]; } ICONS[IC_COUNT] = {
    [IC_SEARCH] = { { "M4 8.5 L13.5 18 M4 8.5 A9.5 9.5 0 0 0 13.5 18", "M9 15.5 L6 21 M4 21 H10",
                      "M15.5 5 A5 5 0 0 1 19 8.5", "M15.5 1.5 A8.5 8.5 0 0 1 22.5 8.5" }, { NULL } },
    [IC_TURN] = { { "M12 7.5 A4.5 4.5 0 1 0 12 16.5 A4.5 4.5 0 1 0 12 7.5 Z", "M12 7.5 V5.5", "M3.5 7 A10 10 0 0 0 3.5 17",
                    "M2 14.5 L3.5 17.3 L6.3 15.8" }, { NULL } },
    [IC_FIX] = { { "M12 6.5 A5.5 5.5 0 1 0 12 17.5 A5.5 5.5 0 1 0 12 6.5 Z", "M12 1.5 V6 M12 18 V22.5 M1.5 12 H6 M18 12 H22.5" },
                 { "M12 10 A2 2 0 1 0 12 14 A2 2 0 1 0 12 10 Z" } },
    [IC_BEHIND] = { { "M7.5 21 V10.5 A5 5 0 0 1 17.5 10.5 V14.5", "M13.8 11.8 L17.5 15.8 L21.2 11.8" }, { NULL } },
    [IC_NEAR] = { { "M12 7 A5 5 0 1 0 12 17 A5 5 0 1 0 12 7 Z", "M12 2.5 A9.5 9.5 0 1 0 12 21.5 A9.5 9.5 0 1 0 12 2.5 Z" },
                  { "M12 9.5 A2.5 2.5 0 1 0 12 14.5 A2.5 2.5 0 1 0 12 9.5 Z" } },
    [IC_LOST] = { { "M12 3.5 A8.5 8.5 0 1 0 12 20.5 A8.5 8.5 0 1 0 12 3.5 Z", "M5.5 18.5 L18.5 5.5" }, { NULL } },
    [IC_NOCAL] = { { "M12 2.5 A3 3 0 1 0 12 8.5 A3 3 0 1 0 12 2.5 Z", "M12 15.5 A3 3 0 1 0 12 21.5 A3 3 0 1 0 12 15.5 Z",
                     "M2.5 12 A3 3 0 1 0 8.5 12 A3 3 0 1 0 2.5 12 Z", "M15.5 12 A3 3 0 1 0 21.5 12 A3 3 0 1 0 15.5 12 Z" },
                   { NULL } },
    [IC_STALE] = { { "M12 3 L22 20.5 H2 Z", "M12 9.5 V14.5" }, { "M12 16.6 A1.2 1.2 0 1 0 12 19 A1.2 1.2 0 1 0 12 16.6 Z" } },
    [IC_UP] = { { "M4.5 15.5 L12 8 L19.5 15.5" }, { NULL } },
    [IC_DOWN] = { { "M4.5 8.5 L12 16 L19.5 8.5" }, { NULL } },
    [IC_LEFT] = { { "M15.5 4.5 L8 12 L15.5 19.5" }, { NULL } },
    [IC_RIGHT] = { { "M8.5 4.5 L16 12 L8.5 19.5" }, { NULL } },
};

static const float C_CYAN[3] = { 52, 229, 255 }, C_AMBER[3] = { 255, 163, 26 }, C_GREEN[3] = { 53, 255, 147 }, C_RED[3] = { 255, 64, 86 },
                   C_GREY[3] = { 140, 152, 168 }, C_SEARCH[3] = { 120, 170, 200 };
static const float ST_COL[4][2][3] = {
    { { 38, 98, 255 }, { 86, 236, 255 } },
    { { 28, 190, 104 }, { 160, 255, 200 } },
    { { 255, 140, 20 }, { 255, 224, 130 } },
    { { 110, 120, 136 }, { 165, 176, 192 } },
};
static const uint32_t ANT_COL[4] = { 0xffff5fd2u, 0xffd6ff4au, 0xff2fe6c8u, 0xff8f7dffu };
static const float ANT_AZ[4] = { -45, 45, 135, -135 };
static const float RAMP[5][4] = { { 0, 5, 10, 44 }, { 0.25f, 10, 58, 176 }, { 0.5f, 22, 224, 255 }, { 0.78f, 255, 225, 72 },
                                  { 1, 255, 255, 255 } };

static inline float clampf(float v, float lo, float hi) { return !(v >= lo) ? lo : v > hi ? hi : v; }
static inline int fin(float v) { return v == v && v > -1e30f && v < 1e30f; }
static inline int iround(double v) { return !(v > -1e9 && v < 1e9) ? 0 : (int)(v < 0 ? v - 0.5 : v + 0.5); }
static inline uint32_t hk(uint32_t k, uint32_t v) { return (k ^ v) * 16777619u; }
static inline uint32_t hf(uint32_t k, float f, float s) { return hk(k, (uint32_t)(int32_t)iround(fin(f) ? f * s : 0)); }
static inline uint32_t hs(uint32_t k, const char *s) {
    while (*s) k = hk(k, (uint8_t)*s++);
    return k;
}

static uint32_t col(float r, float g, float b, float a) {
    return (uint32_t)iround(clampf(a, 0, 1) * 255) << 24 | (uint32_t)iround(clampf(r, 0, 255)) << 16 |
           (uint32_t)iround(clampf(g, 0, 255)) << 8 | (uint32_t)iround(clampf(b, 0, 255));
}
static uint32_t col3(const float c[3], float a) { return col(c[0], c[1], c[2], a); }
/* the background is black and opaque: a colour at alpha over it, as one opaque colour */
static uint32_t over_bg(const float c[3], float a) {
    return col(c[0] * a + 3 * (1 - a), c[1] * a + 6 * (1 - a), c[2] * a + 11 * (1 - a), 1);
}

static uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static void prof_add(fh_hud *h, int i, uint32_t us) {
    h->prof.sum_us[i] += us;
    if (us > h->prof.max_us[i]) h->prof.max_us[i] = us;
    h->prof.n[i]++;
}

/* ---- elements: erase what was drawn, draw, remember the boxes -------------------------------------------------- */

static void reg(fh_hud *h, int x, int y, int w, int hh) {
    fh_hud_el *el = &h->el[h->cur];
    if (el->nrect < FH_EL_RECTS && w > 0 && hh > 0) {
        tg_ui_box b = { (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)hh };
        el->rect[el->nrect++] = b;
    }
}

/* Elements that redraw at most every min_dt take turns: at most THROTTLED_PER_FRAME of them in one frame, so their
 * redraws spread over the frames instead of piling onto one. */
#define THROTTLED_PER_FRAME 2
static int due(fh_hud *h, int e, uint32_t key, double t, double min_dt) {
    const fh_hud_el *el = &h->el[e];
    if (!el->valid) return 1;
    if (el->key == key || t - el->t_drawn < min_dt) return 0;
    if (min_dt > 0 && h->throttled++ >= THROTTLED_PER_FRAME) return 0;
    return 1;
}

static uint32_t background(const fh_hud *h) {
    return h->picture || h->panel.view == FH_VIEW_ON ? 0 : BG;
}

/* DJI's type-1 virtual screen sits over the top-left of the camera picture; keep the HUD clear of it. */
static int real_view(const fh_hud *h) { return h->panel.view == FH_VIEW_ON; }

static void begin(fh_hud *h, int e) {
    fh_hud_el *el = &h->el[e];
    for (int i = 0; i < el->nrect; i++) fh_cv_clear(&h->cv, el->rect[i].x, el->rect[i].y, el->rect[i].w, el->rect[i].h, background(h));
    el->nrect = el->ntext = 0;
    h->cur = e;
}

static void end(fh_hud *h, uint32_t key, double t) {
    fh_hud_el *el = &h->el[h->cur];
    el->key = key;
    el->valid = 1;
    el->t_drawn = t;
}

static void clear_all(fh_hud *h) {
    fh_cv_clear(&h->cv, 0, 0, TG_UI_W, TG_UI_H, background(h));
    for (int i = 0; i < FH_EL_ALL; i++) { h->el[i].valid = 0; h->el[i].nrect = h->el[i].ntext = 0; }
}

static void invalidate_hunt(fh_hud *h) {
    for (int i = 0; i < FH_EL_COUNT; i++) if (i != FH_EL_PANEL && i != FH_EL_CAL && i != FH_EL_PLOG) h->el[i].valid = 0;
}

/* align: 0 left, 1 right, 2 centre; cy is the vertical centre of the line; reg: 0 when a plate box already covers it */
static int txt(fh_hud *h, int font, int x, int cy, const char *s, uint32_t argb, int align, int regbox) {
    const int w = tg_ui_text_width(h->ui, font, s), lh = tg_ui_line_height(h->ui, font);
    if (align == 1) x -= w;
    else if (align == 2) x -= w / 2;
    const int y = cy - lh / 2;
    const uint64_t t0 = mono_us();
    tg_ui_text(h->ui, font, x, y, s, argb);
    prof_add(h, FH_PROF_TEXT, (uint32_t)(mono_us() - t0));
    fh_cv_mark(&h->cv, x, y, w, lh);
    fh_hud_el *el = &h->el[h->cur];
    if (el->ntext < FH_EL_TEXTS) {
        tg_ui_box b = { (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)lh };
        el->text[el->ntext++] = b;
    }
    if (regbox) reg(h, x, y, w, lh);
    return w;
}

/* ---- icons: SVG path strings of hud/proto/icons.js, flattened and stroked into a coverage layer -------------------- */

#define PATH_PTS 160
typedef struct { float x[PATH_PTS], y[PATH_PTS]; int n; } polyl;

static void poly_add(polyl *p, float x, float y) {
    if (p->n < PATH_PTS) { p->x[p->n] = x; p->y[p->n] = y; p->n++; }
}

static void poly_flush(fh_canvas *lay, polyl *p, int closed, int fill, float x0, float y0, float sc, int lw_q4) {
    int32_t q[2 * PATH_PTS];
    for (int i = 0; i < p->n; i++) {
        q[2 * i] = iround((x0 + p->x[i] * sc) * FH_Q4);
        q[2 * i + 1] = iround((y0 + p->y[i] * sc) * FH_Q4);
    }
    if (fill) { if (p->n >= 3) fh_fill_poly(lay, q, p->n, 0xff000000u); }
    else {
        if (p->n == 1) fh_line_aa(lay, q[0], q[1], q[0], q[1], lw_q4, 0xff000000u);
        for (int i = 0; i + 1 < p->n; i++) fh_line_aa(lay, q[2 * i], q[2 * i + 1], q[2 * i + 2], q[2 * i + 3], lw_q4, 0xff000000u);
        if (closed && p->n > 2) fh_line_aa(lay, q[2 * p->n - 2], q[2 * p->n - 1], q[0], q[1], lw_q4, 0xff000000u);
    }
    p->n = 0;
}

static const char *num(const char *p, float *v) {
    while (*p == ' ' || *p == ',') p++;
    char *e;
    *v = strtof(p, &e);
    return e;
}

static void arc_points(polyl *pl, float x0, float y0, float rx, float ry, int large, int sweep, float x, float y) {
    const float x1 = (x0 - x) / 2, y1 = (y0 - y) / 2;
    const float lam = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
    if (lam > 1) { rx *= sqrtf(lam); ry *= sqrtf(lam); }
    const float num_ = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    float k = den > 0 ? sqrtf(num_ / den > 0 ? num_ / den : 0) : 0;
    if (large == sweep) k = -k;
    const float cxp = k * rx * y1 / ry, cyp = -k * ry * x1 / rx;
    const float cx = cxp + (x0 + x) / 2, cy = cyp + (y0 + y) / 2;
    const float t1 = atan2f((y1 - cyp) / ry, (x1 - cxp) / rx);
    float dt = atan2f((-y1 - cyp) / ry, (-x1 - cxp) / rx) - t1;
    if (!sweep && dt > 0) dt -= 2 * (float)FH_PI;
    else if (sweep && dt < 0) dt += 2 * (float)FH_PI;
    int n = (int)ceilf(fabsf(dt) / ((float)FH_PI / 18));
    if (n < 2) n = 2;
    for (int i = 1; i <= n; i++) {
        const float t = t1 + dt * i / n;
        poly_add(pl, cx + rx * cosf(t), cy + ry * sinf(t));
    }
}

static void run_path(fh_canvas *lay, const char *d, float x0, float y0, float sc, int lw_q4, int fill) {
    polyl pl = { .n = 0 };
    float cx = 0, cy = 0, sx = 0, sy = 0;
    char cmd = 0;
    const char *p = d;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        if (isalpha((unsigned char)*p)) {
            cmd = *p++;
            if (cmd == 'Z') { poly_flush(lay, &pl, 1, fill, x0, y0, sc, lw_q4); cx = sx; cy = sy; continue; }
        }
        float a, b, e, f, x, y;
        if (cmd != 'M' && pl.n == 0) poly_add(&pl, cx, cy);
        switch (cmd) {
        case 'M':
            poly_flush(lay, &pl, 0, fill, x0, y0, sc, lw_q4);
            p = num(p, &x); p = num(p, &y);
            poly_add(&pl, x, y);
            cx = sx = x; cy = sy = y;
            cmd = 'L';
            break;
        case 'L': p = num(p, &x); p = num(p, &y); poly_add(&pl, x, y); cx = x; cy = y; break;
        case 'H': p = num(p, &x); poly_add(&pl, x, cy); cx = x; break;
        case 'V': p = num(p, &y); poly_add(&pl, cx, y); cy = y; break;
        case 'A':
            p = num(p, &a); p = num(p, &b); p = num(p, &x); p = num(p, &e); p = num(p, &f); p = num(p, &x); p = num(p, &y);
            arc_points(&pl, cx, cy, a, b, e != 0, f != 0, x, y);
            cx = x; cy = y;
            break;
        default: return;
        }
    }
    poly_flush(lay, &pl, 0, fill, x0, y0, sc, lw_q4);
}

static void icon(fh_hud *h, int ic, int x, int y, int size, float lw, uint32_t argb) {
    const float sc = size / 24.0f, hw = lw * sc / 2;
    int mg = (int)ceilf(hw) + 2, side = size + 2 * mg;
    if (side > FH_ICON_BUF) { side = FH_ICON_BUF; mg = (side - size) / 2; }
    fh_canvas lay;
    fh_cv_init_a8(&lay, h->icon, x - mg, y - mg, side, side);
    memset(h->icon, 0, (size_t)side * side);
    const int lw_q4 = iround(lw * sc * FH_Q4);
    for (int i = 0; i < 4 && ICONS[ic].s[i]; i++) run_path(&lay, ICONS[ic].s[i], (float)x, (float)y, sc, lw_q4, 0);
    for (int i = 0; i < 1 && ICONS[ic].f[i]; i++) run_path(&lay, ICONS[ic].f[i], (float)x, (float)y, sc, lw_q4, 1);
    fh_blit_a8(&h->cv, &lay, argb, (int)(argb >> 24));
    reg(h, x - mg, y - mg, side, side);
}

static void plate(fh_hud *h, int x, int y, int w, int hh, int r, uint32_t edge) {
    fh_fill_rrect(&h->cv, x, y, w, hh, r, PLATE);
    fh_stroke_rrect(&h->cv, x, y, w, hh, r, 2, edge);
    reg(h, x, y, w, hh);
}

/* ---- maths --------------------------------------------------------------------------------------------------- */

static fh_r3 rot_from_q(const float q[4]) {
    double w = q[0], x = q[1], y = q[2], z = q[3];
    const double n = sqrt(w * w + x * x + y * y + z * z);
    if (!(n > 1e-6 && n < 1e6)) { w = 1; x = y = z = 0; }
    else { w /= n; x /= n; y /= n; z /= n; }
    fh_r3 r = { { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
                  2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
                  2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } };
    return r;
}

static v3 slerp3(v3 a, v3 b, float t) {
    float d = clampf(a.x * b.x + a.y * b.y + a.z * b.z, -1, 1);
    v3 o;
    if (d > 0.9995f) {
        o.x = a.x * (1 - t) + b.x * t; o.y = a.y * (1 - t) + b.y * t; o.z = a.z * (1 - t) + b.z * t;
        const float l = sqrtf(o.x * o.x + o.y * o.y + o.z * o.z);
        if (l > 0) { o.x /= l; o.y /= l; o.z /= l; }
        return o;
    }
    if (d < -0.9995f) {
        v3 p = fabsf(a.z) < 0.9f ? (v3){ a.y, -a.x, 0 } : (v3){ 0, a.z, -a.y };
        const float l = sqrtf(p.x * p.x + p.y * p.y + p.z * p.z);
        p.x /= l; p.y /= l; p.z /= l;
        const float th = (float)FH_PI * t;
        o.x = a.x * cosf(th) + p.x * sinf(th); o.y = a.y * cosf(th) + p.y * sinf(th); o.z = a.z * cosf(th) + p.z * sinf(th);
        return o;
    }
    const float th = acosf(d), s = sinf(th), wa = sinf((1 - t) * th) / s, wb = sinf(t * th) / s;
    o.x = a.x * wa + b.x * wb; o.y = a.y * wa + b.y * wb; o.z = a.z * wa + b.z * wb;
    return o;
}

static int unit_ok(const float u[3]) {
    const float n = u[0] * u[0] + u[1] * u[1] + u[2] * u[2];
    return fin(u[0]) && fin(u[1]) && fin(u[2]) && n > 0.25f && n < 4;
}

static int has_fix_state(int ds) { return ds == FH_ST_FIX || ds == FH_ST_BEHIND || ds == FH_ST_NEAR || ds == FH_ST_STALE || ds == FH_ST_LOST; }

/* ---- the HUD's own logic ---------------------------------------------------------------------------------------- */

void fh_hud_rel(const float q[4], const float u[3], float *az, float *el) {
    const fh_r3 R = rot_from_q(q);
    const fh_v3 hv = fh_unrot(&R, fh_v(u[0], u[1], u[2]));
    *az = (float)(atan2(hv.y, hv.x) / DEG);
    *el = (float)(asin(clampf((float)-hv.z, -1, 1)) / DEG);
}

static void update(fh_hud *h, const fh_hud_in *in, const float q[4], double t, double dt) {
    const fh_r3 R = rot_from_q(q);
    h->yaw_deg = (float)(atan2(R.m[3], R.m[0]) / DEG);
    h->pitch_deg = (float)(asin(clampf((float)-R.m[6], -1, 1)) / DEG);

    int raw = in->state < FH_ST_COUNT ? in->state : FH_ST_SEARCH;
    const int fixlike = raw == FH_ST_FIX || raw == FH_ST_NEAR || raw == FH_ST_STALE || raw == FH_ST_BEHIND;
    if (fixlike && unit_ok(in->fix_u)) { memcpy(h->u_last, in->fix_u, sizeof h->u_last); h->conf_last = in->conf; }
    const float *tu = in->fix_u;
    if (raw == FH_ST_LOST && unit_ok(h->u_last)) tu = h->u_last;
    if (unit_ok(tu)) {
        v3 b = { tu[0], tu[1], tu[2] };
        const float l = sqrtf(b.x * b.x + b.y * b.y + b.z * b.z);
        b.x /= l; b.y /= l; b.z /= l;
        if (!h->started) { h->u_s[0] = b.x; h->u_s[1] = b.y; h->u_s[2] = b.z; }
        else {
            v3 a = { h->u_s[0], h->u_s[1], h->u_s[2] };
            const v3 s = slerp3(a, b, (float)(dt / 0.15 < 1 ? dt / 0.15 : 1));
            h->u_s[0] = s.x; h->u_s[1] = s.y; h->u_s[2] = s.z;
        }
    } else if (!h->started) { h->u_s[0] = 1; h->u_s[1] = h->u_s[2] = 0; }

    if (raw != h->prev_state || !h->started) { h->t_state = t; h->prev_state = raw; }
    fh_hud_rel(q, h->u_s, &h->rel_az, &h->rel_el);

    if (fixlike && raw != FH_ST_NEAR) {
        const float a = fabsf(h->rel_az);
        h->behind = h->behind ? a > 80 : a > 90;
    } else h->behind = 0;
    int ds = raw;
    if (raw == FH_ST_FIX || raw == FH_ST_STALE) ds = h->behind ? FH_ST_BEHIND : raw;
    h->state = ds;

    const float conf = ds == FH_ST_LOST ? h->conf_last : in->conf;
    const int on = fixlike && !h->behind && fabsf(h->rel_az) < 5 && fabsf(h->rel_el) < 10 && in->conf > 50;
    if (on && !h->on_target) h->t_target = t;
    if (!on) h->t_target = -1;
    h->on_target = on;

    const float lo = FH_RANGE_LO_DBM;
    const float k = (float)(dt / 0.08 < 1 ? dt / 0.08 : 1);
    for (int i = 0; i < 4; i++) {
        const float v = fin(in->ant_db[i]) ? in->ant_db[i] : lo;
        h->ant_s[i] = h->started ? h->ant_s[i] + (v - h->ant_s[i]) * k : v;
    }
    {
        const float v = fin(in->level_db) ? in->level_db : lo;
        h->level_s = h->started ? h->level_s + (v - h->level_s) * k : v;
    }
    if (!h->started || h->cfg.peak_hold_s <= 0 || h->level_s >= h->peak_db) { h->peak_db = h->level_s; h->peak_t = t; }
    else if (t - h->peak_t > h->cfg.peak_hold_s) {
        h->peak_db -= (float)(12 * dt);
        if (h->peak_db < h->level_s) h->peak_db = h->level_s;
    }

    int tc = FH_COL_CYAN;
    if (ds == FH_ST_BEHIND) tc = FH_COL_AMBER;
    if (on) tc = FH_COL_GREEN;
    if (conf < 20 || ds == FH_ST_TURN || ds == FH_ST_LOST) tc = FH_COL_GREY;
    static const float CY[2][3] = { { 38, 98, 255 }, { 86, 236, 255 } };
    const float (*tgt)[3] = tc == FH_COL_CYAN ? CY : ST_COL[tc == FH_COL_GREEN ? 1 : tc == FH_COL_AMBER ? 2 : 3];
    const float ck = (float)(dt / 0.18 < 1 ? dt / 0.18 : 1);
    for (int j = 0; j < 2; j++)
        for (int c = 0; c < 3; c++) h->colour[j][c] = h->started ? h->colour[j][c] + (tgt[j][c] - h->colour[j][c]) * ck : tgt[j][c];
    const float show = ds == FH_ST_FIX || ds == FH_ST_BEHIND || ds == FH_ST_NEAR || ds == FH_ST_STALE || ds == FH_ST_LOST ||
                       ds == FH_ST_TURN ? 1.0f : 0.0f;
    const float fk = (float)(dt / 0.25 < 1 ? dt / 0.25 : 1);
    h->fade = h->started ? h->fade + (show - h->fade) * fk : show;

    if (in->mark_no != h->mark_prev || (in->mark_flash && !h->flash_prev)) {
        if (h->started && (in->mark_no || in->mark_flash)) h->t_mark = t;
    }
    h->mark_prev = in->mark_no;
    h->flash_prev = in->mark_flash;
    h->anim_ok = dt < 1.0 / SWAY_MIN_HZ;
}

static const char *race_name(int mhz, char *buf) {
    static const struct { char c; int f[8]; } T[5] = {
        { 'R', { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 } },
        { 'F', { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 } },
        { 'A', { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 } },
        { 'B', { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 } },
        { 'E', { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 } },
    };
    for (int t = 0; t < 5; t++)
        for (int i = 0; i < 8; i++)
            if (abs(T[t].f[i] - mhz) <= 3) { snprintf(buf, 4, "%c%d", T[t].c, i + 1); return buf; }
    return NULL;
}

static int round2(double m) {
    if (m < 10) { const int v = iround(m); return v < 1 ? 1 : v; }
    if (m < 100) return iround(m / 5) * 5;
    if (m < 1000) return iround(m / 10) * 10;
    return iround(m / 100) * 100;
}

static void fmt_len(double m, int ft, char *n, size_t nmax, const char **u) {
    if (ft) {
        const double f = m * 3.28084;
        if (f >= 2640) { snprintf(n, nmax, "%.1f", f / 5280); *u = "mi"; return; }
        snprintf(n, nmax, "%d", round2(f));
        *u = "ft";
        return;
    }
    if (m >= 1000) { snprintf(n, nmax, "%.1f", m / 1000); *u = "km"; return; }
    snprintf(n, nmax, "%d", round2(m));
    *u = "m";
}

static float norm_db(float db) { return clampf((db - FH_RANGE_LO_DBM) / (FH_RANGE_HI_DBM - FH_RANGE_LO_DBM), 0, 1); }

static void state_colour(const fh_hud *h, float c[3]) {
    const float *s = C_CYAN;
    switch (h->state) {
    case FH_ST_BEHIND: case FH_ST_NOCAL: case FH_ST_STALE: s = C_AMBER; break;
    case FH_ST_LOST: s = C_GREY; break;
    case FH_ST_SEARCH: s = C_SEARCH; break;
    default: s = h->on_target ? C_GREEN : C_CYAN;
    }
    memcpy(c, s, 3 * sizeof(float));
}

static float conf_for(const fh_hud *h, const fh_hud_in *in) { return h->state == FH_ST_LOST ? h->conf_last : in->conf; }

/* ---- the elements --------------------------------------------------------------------------------------------- */

static void el_chan(fh_hud *h, const fh_hud_in *in, double t) {
    const int rv = real_view(h);
    uint32_t k = hk(hk(hk(2166136261u, h->radio_mhz ? (uint32_t)in->mhz : 0), (uint32_t)h->radio_mhz), (uint32_t)h->radio_bw);
    k = hk(hk(k, in->bearing_source), in->has_cal);
    k = hk(k, (uint32_t)rv);
    if (!due(h, FH_EL_CHAN, k, t, 0)) return;
    begin(h, FH_EL_CHAN);
    const int px = rv ? FH_RV_CHAN_X : 176, py = rv ? FH_RV_CHAN_Y : 106, cy = py + 29;
    plate(h, px, py, 420, 56, 14, EDGE);
    char nm[8], f[16];
    if (h->radio_mhz > 0 && (in->mhz <= 0 || abs(in->mhz - h->radio_mhz) <= 3)) {
        int x = px + 20;
        if (race_name(h->radio_mhz, nm)) x += txt(h, TG_FONT_STRONG, x, cy, nm, col3(C_CYAN, 1), 0, 0) + 14;
        snprintf(f, sizeof f, "%d  \xc2\xb7  %d", h->radio_mhz, h->radio_bw);
        txt(h, TG_FONT_STRONG, x, cy, f, INK, 0, 0);
        if (in->bearing_source) txt(h, TG_FONT_SMALL, px + 402, cy,
                                    in->bearing_source == FH_PHASE_FIX && !in->has_cal ? "Phase only" : fh_bearing_source(in->bearing_source),
                                    col3(in->bearing_source == FH_PHASE_FIX ? C_CYAN : C_AMBER, 1), 1, 0);
    } else if (h->radio_mhz > 0) txt(h, TG_FONT_STRONG, px + 20, cy, "No channel", col3(C_AMBER, 1), 0, 0);
    else txt(h, TG_FONT_STRONG, px + 20, cy, "Searching", DIM, 0, 0);
    end(h, k, t);
}

static void el_state(fh_hud *h, const fh_hud_in *in, double t) {
    const int ds = h->state;
    const float conf = conf_for(h, in);
    int pips = ds == FH_ST_SEARCH || ds == FH_ST_NOCAL ? 0 : (int)ceilf(conf / 20 - 0.0001f);
    pips = pips < 0 ? 0 : pips > 5 ? 5 : pips;
    const int sig = iround(clampf(in->sigma_deg, 0, 999));
    uint32_t k = hk(hk(hk(2166136261u, (uint32_t)ds), (uint32_t)pips), (uint32_t)sig);
    k = hk(k, (uint32_t)h->on_target);
    if (!due(h, FH_EL_STATE, k, t, 0)) return;
    begin(h, FH_EL_STATE);
    plate(h, 1344, 106, 400, 56, 14, EDGE);
    float sc[3];
    state_colour(h, sc);
    static const int ICON_OF[FH_ST_COUNT] = { IC_SEARCH, IC_TURN, IC_FIX, IC_BEHIND, IC_NEAR, IC_LOST, IC_NOCAL, IC_STALE,
                                              IC_SEARCH, IC_NOCAL };
    icon(h, ICON_OF[ds], 1358, 114, 40, 2.2f, col3(sc, 1));
    for (int i = 0; i < 5; i++) {
        const int hh = 12 + i * 5;
        fh_fill_rrect(&h->cv, 1416 + i * 28, 142 - hh, 20, hh, 4, i < pips ? col3(sc, 0.95f) : 0x407f9bb0u);
    }
    char s[16];
    const uint32_t tc = ds == FH_ST_LOST ? DIM : INK;
    if (ds == FH_ST_SEARCH || ds == FH_ST_NOCAL) { snprintf(s, sizeof s, "--"); txt(h, TG_FONT_STRONG, 1344 + 400 - 18, 135, s, tc, 1, 0); }
    else {
        snprintf(s, sizeof s, "%d", sig);
        const int w = txt(h, TG_FONT_STRONG, 1344 + 400 - 18, 135, s, tc, 1, 0), gx = 1344 + 400 - 18 - w - 8;
        fh_fill_rect(&h->cv, gx - 14, 128, 14, 3, tc);
        fh_fill_rect(&h->cv, gx - 8, 122, 3, 15, tc);
        fh_fill_rect(&h->cv, gx - 14, 140, 14, 3, tc);
    }
    end(h, k, t);
}

static void el_notes(fh_hud *h, const fh_hud_in *in, double t) {
    const int trk = !in->hub_ok, lg = in->log_level != FH_LOG_OFF && in->log_level > 0, rv = real_view(h);
    uint32_t k = hk(hk(2166136261u, (uint32_t)trk), (uint32_t)lg);
    k = hk(k, (uint32_t)rv);
    if (!due(h, FH_EL_NOTES, k, t, 0)) return;
    begin(h, FH_EL_NOTES);
    if (trk) {
        const int x = rv ? FH_RV_CHAN_X + 20 : 640, y = rv ? FH_RV_NOTE_Y : 106;
        plate(h, x, y, 330, 40, 12, col3(C_AMBER, 0.7f));
        txt(h, TG_FONT_SMALL, x + 165, y + 23, "No head tracker", col3(C_AMBER, 1), 2, 0);
    }
    if (lg) {
        const int x = rv ? FH_RV_CHAN_X + 20 : 990, y = rv ? FH_RV_NOTE_Y + 44 : 106;
        plate(h, x, y, 250, 40, 12, col3(C_AMBER, 0.7f));
        txt(h, TG_FONT_SMALL, x + 125, y + 23, "Log full", col3(C_AMBER, 1), 2, 0);
    }
    end(h, k, t);
}

/* pinhole of a head frame direction (x forward, y right, z down) */
static int project(fh_v3 hv, double *x, double *y) {
    if (hv.x < 0.05) return 0;
    *x = 960 + FH_F * hv.y / hv.x;
    *y = 540 + FH_F * hv.z / hv.x;
    return 1;
}

static void dash_ring(fh_hud *h, int cx, int cy, int r, uint32_t argb, int dashed) {
    if (!dashed) { fh_ring(&h->cv, cx, cy, r - 1, r + 2, argb); return; }
    const int n = r * 6 / 28 > 8 ? r * 6 / 28 : 8;
    for (int i = 0; i < n; i++) {
        const double a0 = 2 * FH_PI * i / n, a1 = a0 + 2 * FH_PI / n * (16.0 / 28);
        const int pieces = (int)(r * (a1 - a0) / 20) + 1;
        for (int p = 0; p < pieces; p++) {
            const double s = a0 + (a1 - a0) * p / pieces, e = a0 + (a1 - a0) * (p + 1) / pieces;
            fh_line_aa(&h->cv, iround((cx + r * sin(s)) * 16), iround((cy - r * cos(s)) * 16), iround((cx + r * sin(e)) * 16),
                       iround((cy - r * cos(e)) * 16), 3 * 16, argb);
        }
    }
}

static void horizon(fh_hud *h, const fh_r3 *R, const float *rel_h, const fh_hud_in *in, int ds) {
    fh_cv_clip(&h->cv, FH_SAFE_X0, 176, FH_SAFE_X1 - FH_SAFE_X0, 394);
    double ymin = 1e9, ymax = -1e9;
    const float yaw = h->yaw_deg;
    int have = 0;
    double fx = 0, fy = 0, lx = 0, ly = 0;
    for (int a = -60; a <= 60; a++) {
        double x, y;
        if (!project(fh_unrot(R, fh_dir((yaw + a) * DEG, 0)), &x, &y)) continue;
        if (!have) { fx = x; fy = y; have = 1; }
        lx = x; ly = y;
    }
    const float hz[3] = { 120, 200, 235 };
    if (have) {
        fh_line_aa(&h->cv, iround(fx * 16), iround(fy * 16), iround(lx * 16), iround(ly * 16), 32, over_bg(hz, 0.30f));
        ymin = fy < ly ? fy : ly; ymax = fy > ly ? fy : ly;
    }
    for (int a = (int)ceilf((yaw - 40) / 5) * 5; a <= yaw + 40; a += 5) {
        const int big = a % 45 == 0, mid = a % 15 == 0;
        double x0, y0, x1, y1;
        if (!project(fh_unrot(R, fh_dir(a * DEG, 0)), &x0, &y0)) continue;
        if (!project(fh_unrot(R, fh_dir(a * DEG, (big ? 1.4 : mid ? 0.9 : 0.45) * DEG)), &x1, &y1)) continue;
        fh_line_aa(&h->cv, iround(x0 * 16), iround(y0 * 16), iround(x1 * 16), iround(y1 * 16), 32,
                   over_bg(hz, big ? 0.6f : mid ? 0.4f : 0.22f));
        if (y0 < ymin) ymin = y0;
        if (y1 < ymin) ymin = y1;
        if (y0 > ymax) ymax = y0;
        if (y1 > ymax) ymax = y1;
    }
    if (ymax >= ymin) {
        int y0 = (int)ymin - 4, y1 = (int)ymax + 5;
        if (y0 < 176) y0 = 176;
        if (y1 > 570) y1 = 570;
        reg(h, FH_SAFE_X0, y0, FH_SAFE_X1 - FH_SAFE_X0, y1 - y0);
    }
    if ((ds == FH_ST_FIX || ds == FH_ST_NEAR || ds == FH_ST_STALE || ds == FH_ST_LOST) && !h->behind) {
        double x, y;
        const fh_v3 rv = fh_v(rel_h[0], rel_h[1], rel_h[2]);
        if (project(rv, &x, &y) && x >= FH_SAFE_X0 && x <= FH_SAFE_X1 && y >= 176 && y <= 570) {
            const float conf = conf_for(h, in);
            const float sig = ds == FH_ST_LOST ? (in->sigma_deg > 20 ? in->sigma_deg : 20) : in->sigma_deg;
            float rad = (float)(FH_F * tan(clampf(sig, 0, 80) * DEG));
            rad = clampf(rad < 40 ? 40 : rad, 40, 420);
            const float *cc = h->on_target ? C_GREEN : ds == FH_ST_LOST ? C_GREY : C_CYAN;
            const float a = ds == FH_ST_LOST ? 0.45f : 0.35f + 0.5f * (conf / 100);
            const int cx = iround(x), cy = iround(y), r = iround(rad);
            dash_ring(h, cx, cy, r, over_bg(cc, a * 0.8f), conf < 40 || ds == FH_ST_LOST);
            const uint32_t cr = over_bg(cc, a + 0.2f > 1 ? 1 : a + 0.2f);
            fh_fill_rect(&h->cv, cx - 26, cy - 1, 16, 3, cr);
            fh_fill_rect(&h->cv, cx + 10, cy - 1, 16, 3, cr);
            fh_fill_rect(&h->cv, cx - 1, cy - 26, 3, 16, cr);
            fh_fill_rect(&h->cv, cx - 1, cy + 10, 3, 16, cr);
            fh_fill_disc(&h->cv, cx, cy, 3, over_bg(cc, 0.9f));
            int bx = cx - r - 3, by = cy - r - 3, bw = 2 * r + 6, bh = 2 * r + 6;
            if (bx < FH_SAFE_X0) { bw -= FH_SAFE_X0 - bx; bx = FH_SAFE_X0; }
            if (by < 176) { bh -= 176 - by; by = 176; }
            if (bx + bw > FH_SAFE_X1) bw = FH_SAFE_X1 - bx;
            if (by + bh > 570) bh = 570 - by;
            reg(h, bx, by, bw, bh);
        }
    }
    fh_cv_unclip(&h->cv);
}

static void el_stage(fh_hud *h, const fh_hud_in *in, const float q[4], double t) {
    const int ds = h->state;
    const fh_r3 R = rot_from_q(q);
    const fh_v3 rh = fh_unrot(&R, fh_v(h->u_s[0], h->u_s[1], h->u_s[2]));
    const float rel_h[3] = { (float)rh.x, (float)rh.y, (float)rh.z };
    const int mode = h->cfg.arrow;
    const float conf = conf_for(h, in);
    const int outline = conf < 20 || ds == FH_ST_TURN || ds == FH_ST_LOST;

    fh_arrow_in a, alt;
    memset(&a, 0, sizeof a);
    memset(&alt, 0, sizeof alt);
    int draw_arrow = 0, draw_alt = 0, search_icon = 0;
    if (mode != FH_ARROW_OFF) {
        if (ds == FH_ST_SEARCH) search_icon = 1;
        else if (ds == FH_ST_NOCAL) {
            if (in->ring_quality > ARROW_RING_MIN_Q && fin(in->ring_az_deg)) {
                const double az = in->ring_az_deg * DEG;
                a.u[0] = (float)cos(az); a.u[1] = (float)sin(az);
                a.style = FH_ARROW_FLAT_RING;
                a.fade = 0.5f;
                memcpy(a.colour, ST_COL[2], sizeof a.colour);
                a.size = ARROW_SIZE;
                draw_arrow = 1;
            }
        } else if (h->fade >= 0.02f) {
            v3 us = { h->u_s[0], h->u_s[1], h->u_s[2] };
            float sw = 0;
            if (ds != FH_ST_LOST && h->anim_ok) sw = clampf(in->sigma_deg, 0, 60) * (float)sin(2 * FH_PI * 0.5 * t);
            if (sw != 0) {
                const double az = atan2(us.y, us.x) / DEG + sw, el = asin(clampf(-us.z, -1, 1));
                us.x = (float)(cos(el) * cos(az * DEG)); us.y = (float)(cos(el) * sin(az * DEG)); us.z = (float)-sin(el);
            }
            a.u[0] = us.x; a.u[1] = us.y; a.u[2] = us.z;
            a.bob_px = (float)(8 * sin(2 * FH_PI * 0.8 * t));
            float pulse = 1;
            int halo = 1;
            if (h->t_target >= 0 && t - h->t_target < 0.5) {
                pulse = 1 + 0.12f * (float)sin(FH_PI * (t - h->t_target) / 0.5);
                halo = 2;
            }
            a.size = ARROW_SIZE * pulse;
            a.halo = outline ? 0 : halo;
            a.fade = h->fade;
            a.style = mode == FH_ARROW_FLAT ? FH_ARROW_FLAT_RING : ds == FH_ST_LOST ? FH_ARROW_DASHED : outline ? FH_ARROW_OUTLINE : FH_ARROW_SOLID;
            memcpy(a.colour, h->colour, sizeof a.colour);
            draw_arrow = 1;
            if (in->ambiguous && !outline && mode == FH_ARROW_3D && unit_ok(in->alt_u)) {
                memcpy(alt.u, in->alt_u, sizeof alt.u);
                alt.size = ARROW_SIZE * 0.8f;
                alt.bob_px = a.bob_px;
                alt.fade = h->fade * AMBIG_FADE;
                alt.style = FH_ARROW_OUTLINE;
                memcpy(alt.colour, ST_COL[3], sizeof alt.colour);
                draw_alt = 1;
            }
        }
    }
    a.conf = alt.conf = conf;
    memcpy(a.q_head, q, sizeof a.q_head);
    memcpy(alt.q_head, q, sizeof alt.q_head);

    const int hint = mode != FH_ARROW_OFF && (ds == FH_ST_FIX || ds == FH_ST_STALE || ds == FH_ST_NEAR || ds == FH_ST_BEHIND);
    const double wel = asin(clampf(-h->u_s[2], -1, 1)) / DEG;
    const int hint_on = hint && fabs(wel) > 30;
    const int edge = ds == FH_ST_BEHIND;
    const float edge_ph = (float)(t * 6);

    uint32_t k = hk(hk(hk(2166136261u, (uint32_t)ds), (uint32_t)mode), (uint32_t)h->cfg.horizon);
    k = hk(k, (uint32_t)(draw_arrow | draw_alt << 1 | search_icon << 2 | hint_on << 3 | edge << 4));
    if (draw_arrow) {
        for (int i = 0; i < 3; i++) k = hf(k, a.u[i], 2000);
        k = hf(k, a.conf, 1); k = hk(k, (uint32_t)a.style); k = hf(k, a.fade, 100); k = hf(k, a.size, 1000);
        k = hf(k, a.bob_px, 1); k = hk(k, (uint32_t)a.halo);
        for (int j = 0; j < 2; j++) for (int c = 0; c < 3; c++) k = hf(k, a.colour[j][c], 1);
        for (int i = 0; i < 4; i++) k = hf(k, q[i], 3000);
    }
    if (draw_alt) for (int i = 0; i < 3; i++) k = hf(k, alt.u[i], 2000);
    if (h->cfg.horizon) {
        for (int i = 0; i < 4; i++) k = hf(k, q[i], 3000);
        for (int i = 0; i < 3; i++) k = hf(k, h->u_s[i], 2000);
        k = hf(k, in->sigma_deg, 4); k = hf(k, conf, 1); k = hk(k, (uint32_t)h->on_target);
    }
    if (hint_on) { k = hf(k, (float)wel, 1); for (int j = 0; j < 3; j++) k = hf(k, h->colour[1][j], 1); }
    if (edge) { k = hf(k, edge_ph, 30); k = hk(k, (uint32_t)(h->rel_az > 0)); }
    if (!due(h, FH_EL_STAGE, k, t, 0)) return;

    begin(h, FH_EL_STAGE);
    if (h->cfg.horizon) horizon(h, &R, rel_h, in, ds);
    if (search_icon) {
        icon(h, IC_SEARCH, 960 - 80, 330 - 80, 160, 1.3f, col(120, 170, 200, 0.32f));
        reg(h, FH_ARROW_BOX_X, FH_ARROW_BOX_Y, FH_ARROW_BOX_W, FH_ARROW_BOX_H);
    }
    if (draw_alt || draw_arrow) {
        const uint64_t t0 = mono_us();
        h->arrow.drawn.w = 0;
        fh_dirty_clear(&h->arrow.tiles);
        if (draw_alt) fh_arrow_draw(&h->arrow, &h->cv, &alt);
        if (draw_arrow) fh_arrow_draw(&h->arrow, &h->cv, &a);
        /* only what the arrows covered is erased next time (an arrow that reports nothing: the whole box); the tiles the
         * arrows wrote and the previous frame's are pushed without comparing, the rest of the box is compared */
        const tg_ui_box d = h->arrow.drawn;
        if (d.w > 0) {
            reg(h, d.x, d.y, d.w, d.h);
            fh_dirty_merge(&h->force, &h->arrow.tiles);
            fh_dirty_merge(&h->force, &h->arrow_prev);
            h->arrow_prev = h->arrow.tiles;
        }
        else reg(h, FH_ARROW_BOX_X, FH_ARROW_BOX_Y, FH_ARROW_BOX_W, FH_ARROW_BOX_H);
        prof_add(h, FH_PROF_ARROW, (uint32_t)(mono_us() - t0));
    }
    if (hint_on) {
        const int up = wel > 0, x = 1256, y = 330;
        const uint32_t c1 = col3(h->colour[1], 0.95f), c2 = col3(h->colour[1], 0.55f);
        icon(h, up ? IC_UP : IC_DOWN, x, y - 40 + (up ? 0 : 6), 44, 2.6f, c1);
        icon(h, up ? IC_UP : IC_DOWN, x, y - 18 + (up ? 0 : 6), 44, 2.6f, c2);
        char s[16];
        snprintf(s, sizeof s, "%d", iround(fabs(wel)));
        txt(h, TG_FONT_STRONG, x + 54, y + 6, s, c1, 0, 1);
    }
    if (edge) {
        const int right = h->rel_az > 0;
        for (int i = 0; i < 3; i++) {
            const float al = 0.25f + 0.75f * fmaxf(0, sinf(edge_ph - i * 0.9f));
            const int x = right ? 1696 + i * 18 : 224 - i * 18;
            icon(h, right ? IC_RIGHT : IC_LEFT, x - 28, 540 - 28, 56, 2.8f, col3(C_AMBER, al));
        }
    }
    end(h, k, t);
}

static void el_msg(fh_hud *h, const fh_hud_in *in, double t) {
    const int ds = h->state;
    const char *s = NULL, *hint = NULL;
    int ic = IC_SEARCH;
    const float *c = C_CYAN;
    float cs[3] = { 140, 180, 205 };
    switch (ds) {
    case FH_ST_SEARCH: ic = IC_SEARCH; s = "No signal"; c = cs; break;
    case FH_ST_TURN: ic = IC_TURN; s = "Turn head"; break;
    case FH_ST_BEHIND: ic = IC_BEHIND; s = "Behind"; c = C_AMBER; break;
    case FH_ST_NEAR: ic = IC_NEAR; s = "Very near"; break;
    case FH_ST_LOST: ic = IC_LOST; s = "Lost"; c = C_GREY; break;
    case FH_ST_NOCAL: ic = IC_NOCAL; s = "Calibrate"; c = C_AMBER; break;
    case FH_ST_STALE: ic = IC_STALE; s = "Check cal"; c = C_AMBER; break;
    default: break;
    }
    if (h->picture && in->src_state != FH_SRC_ST_OK) { s = "Waiting for levels"; ic = IC_STALE; c = C_AMBER; }
    else if (in->src_state == FH_SRC_ST_NOFILE || in->src_state == FH_SRC_ST_DENIED) { s = "No radio log"; ic = IC_STALE; c = C_AMBER; }
    else if (in->src_state == FH_SRC_ST_LATE) { s = "Radio log late"; ic = IC_STALE; c = C_AMBER; }
    else if (in->src_state == FH_SRC_ST_FULL) { s = "Radio log full"; hint = "Restart goggles"; ic = IC_STALE; c = C_RED; }
    else if (in->src_state == FH_SRC_ST_STOPPED) { s = "Radio log stopped"; hint = "Open Fox Hunt again"; ic = IC_STALE; c = C_RED; }
    else if (in->src_state == FH_SRC_ST_NOCHAN) { s = "No channel"; hint = "Analog FPV, pick a channel"; ic = IC_STALE; c = C_AMBER; }
    if (h->panel.view == FH_VIEW_FAILED) { s = "Real View unavailable"; hint = NULL; ic = IC_STALE; c = C_AMBER; }
    const int lost = ds == FH_ST_LOST && in->src_state == FH_SRC_ST_OK && h->panel.view != FH_VIEW_FAILED;
    const int lost_s = lost ? (int)(t - h->t_state > 0 ? t - h->t_state : 0) : 0;
    const double mk = t - h->t_mark;
    const int flash = h->mark_prev != 0 && mk >= 0 && mk < MARK_FLASH_S;
    const int fade = flash ? (mk > MARK_FLASH_S - 0.3 ? (int)((MARK_FLASH_S - mk) / 0.3 * 10) : 10) : -1;
    uint32_t k = hs(hk(hk(2166136261u, (uint32_t)ds), (uint32_t)in->src_state), s ? s : "");
    k = hk(hk(hk(k, (uint32_t)lost_s), (uint32_t)(fade + 1)), (uint32_t)(flash ? h->mark_prev : 0));
    if (!due(h, FH_EL_MSG, k, t, 0)) return;
    begin(h, FH_EL_MSG);
    if (s) {
        char timer[16] = "";
        if (lost) snprintf(timer, sizeof timer, "%d:%02d", lost_s / 60, lost_s % 60);
        const int tw = tg_ui_text_width(h->ui, TG_FONT_STRONG, s);
        const int extra = timer[0] ? tg_ui_text_width(h->ui, TG_FONT_STRONG, timer) + 28 : 0;
        const int total = 48 + 14 + tw + extra, x0 = 960 - total / 2;
        icon(h, ic, x0, 600 - 24, 48, 2.2f, col3(c, 1));
        txt(h, TG_FONT_STRONG, x0 + 62, 601, s, col3(c, 1), 0, 1);
        if (timer[0]) txt(h, TG_FONT_STRONG, x0 + 62 + tw + 28, 601, timer, INK, 0, 1);
        if (hint && !flash) txt(h, TG_FONT_SMALL, 960, 656, hint, DIM, 2, 1);
    }
    if (flash) {
        const float a = fade < 10 ? fade / 10.0f : 1;
        char m[16];
        snprintf(m, sizeof m, "M %u", (unsigned)h->mark_prev);
        const int w = 180;
        fh_fill_rrect(&h->cv, 960 - w / 2, 632, w, 56, 16, col3(C_CYAN, 0.85f * a));
        reg(h, 960 - w / 2, 632, w, 56);
        txt(h, TG_FONT_STRONG, 960, 660, m, col(3, 6, 11, a), 2, 0);
    }
    end(h, k, t);
}

static void el_dist(fh_hud *h, const fh_hud_in *in, double t) {
    const int ds = h->state;
    const int known = has_fix_state(ds) && in->dist_m > 0;
    const int units = h->cfg.units == FH_UNITS_FT;
    char num_[16] = "", lo[16] = "", hi[16] = "", band[16] = "";
    const char *u = "m", *ulo = "m", *uhi = "m";
    const int honest = known && in->dist_f <= 3;
    if (honest) {
        fmt_len(in->dist_m, units, num_, sizeof num_, &u);
        fmt_len(in->dist_m / in->dist_f, units, lo, sizeof lo, &ulo);
        fmt_len(in->dist_m * in->dist_f, units, hi, sizeof hi, &uhi);
    } else if (known) {
        static const char *const W[4] = { "Very near", "Near", "Mid", "Far" };
        snprintf(band, sizeof band, "%s", W[in->band > 3 ? 3 : in->band]);
    }
    const int tr = ds == FH_ST_LOST ? 0 : in->trend;
    uint32_t k = hk(hk(hk(hk(2166136261u, (uint32_t)ds), (uint32_t)known), (uint32_t)honest), (uint32_t)(tr + 8));
    k = hs(hs(hs(hs(hs(k, num_), lo), hi), band), u);
    if (!due(h, FH_EL_DIST, k, t, BARS_MIN_S)) return;
    begin(h, FH_EL_DIST);
    reg(h, 640, 752, 640, 140);
    const int cy = 800;
    const uint32_t c = ds == FH_ST_LOST ? 0xccb0bccau : INK;
    int trend_x = 0;
    if (!known) {
        if (ds != FH_ST_SEARCH) txt(h, TG_FONT_TITLE, 960, cy, "--", 0x807f9bb0u, 2, 0);
    } else if (!honest) {
        const int w = txt(h, TG_FONT_TITLE, 960, cy, band, c, 2, 0);
        trend_x = 960 + w / 2 + 40;
    } else {
        char main_[24];
        snprintf(main_, sizeof main_, "~%s", num_);
        const int tw = tg_ui_text_width(h->ui, TG_FONT_TITLE, main_), uw = tg_ui_text_width(h->ui, TG_FONT_STRONG, u);
        const int total = tw + 12 + uw, x0 = 960 - total / 2;
        txt(h, TG_FONT_TITLE, x0, cy, main_, c, 0, 0);
        txt(h, TG_FONT_STRONG, x0 + tw + 12, cy + 12, u, DIM, 0, 0);
        char r[48];
        if (strcmp(ulo, uhi)) snprintf(r, sizeof r, "%s %s to %s %s", lo, ulo, hi, uhi);
        else snprintf(r, sizeof r, "%s to %s", lo, hi);
        txt(h, TG_FONT_SMALL, 960, cy + 58, r, DIM, 2, 0);
        trend_x = x0 + total + 44;
    }
    if (known && tr) {
        const int closing = tr < 0, n = closing ? -tr : tr;
        for (int i = 0; i < n && i < 2; i++)
            icon(h, closing ? IC_UP : IC_DOWN, trend_x, cy - 26 + i * (closing ? -16 : 16) + (closing ? 8 : -8), 48, 3,
                 col3(closing ? C_GREEN : C_AMBER, 0.95f - i * 0.2f));
    }
    end(h, k, t);
}

static void el_level(fh_hud *h, double t) {
    const int x = 660, y = 900, w = 600, hh = 24;
    const int wv = iround(norm_db(h->level_s) * (w - 8)), pv = iround(norm_db(h->peak_db) * (w - 8));
    const uint32_t k = hk(hk(2166136261u, (uint32_t)wv), (uint32_t)pv);
    if (!due(h, FH_EL_LEVEL, k, t, BARS_MIN_S)) return;
    begin(h, FH_EL_LEVEL);
    plate(h, x, y, w, hh, 12, EDGE);
    if (wv > 1) {
        const int r = 8, ix = x + 4, iy = y + 4, ih = hh - 8;
        for (int i = 0; i < wv; i++) {
            const int e = i < wv - 1 - i ? i : wv - 1 - i;
            const uint32_t cc = h->heat_ramp[i * 255 / (w - 9)];
            if (e >= r) { fh_fill_rect(&h->cv, ix + i, iy, 1, ih, cc); continue; }
            const float dx = r - e - 0.5f, hh2 = sqrtf((float)(r * r) - dx * dx);
            const float top = iy + ih / 2.0f - hh2, bot = iy + ih / 2.0f + hh2;
            const int t0 = (int)ceilf(top), b0 = (int)floorf(bot);
            fh_fill_rect(&h->cv, ix + i, t0, 1, b0 - t0, cc);
            if (t0 > top) fh_blend_px(&h->cv, ix + i, t0 - 1, (cc & 0x00ffffffu) | (uint32_t)iround((t0 - top) * 255) << 24);
            if (bot > b0) fh_blend_px(&h->cv, ix + i, b0, (cc & 0x00ffffffu) | (uint32_t)iround((bot - b0) * 255) << 24);
        }
    }
    fh_fill_rect(&h->cv, x + 4 + pv - 2, y + 1, 4, hh - 2, 0xf2ffffffu);
    fh_fill_rect(&h->cv, x + 4, y + 2, 2, hh - 4, 0xb37f9bb0u);
    end(h, k, t);
}

#define MAP_X (1740 - 140 - FH_MAP_BOX / 2)
#define MAP_Y (970 - 140 - FH_MAP_BOX / 2)

static void map_into(fh_map *m, uint32_t *buf, const fh_hud_in *in, float yaw, float zero, int north_up, int peak, double t) {
    fh_canvas c;
    fh_cv_init(&c, buf, FH_MAP_BOX, FH_MAP_BOX, NULL);
    c.ox = c.cx0 = MAP_X; c.oy = c.cy0 = MAP_Y;
    c.cx1 = MAP_X + FH_MAP_BOX; c.cy1 = MAP_Y + FH_MAP_BOX;
    for (int i = 0; i < FH_MAP_BOX * FH_MAP_BOX; i++) buf[i] = BG;
    fh_map_draw(m, &c, in, yaw, zero, north_up, peak, t);
}

static void *map_main(void *arg) {
    fh_hud *h = arg;
    fh_hud_mapw *w = &h->mapw;
    pthread_mutex_lock(&w->mu);
    for (;;) {
        while (!w->quit && w->state != FH_MAPW_BUSY) pthread_cond_wait(&w->cv, &w->mu);
        if (w->quit) break;
        pthread_mutex_unlock(&w->mu);
        const uint64_t t0 = mono_us();
        map_into(&h->map, w->buf, &w->in, w->yaw, w->zero, w->north_up, w->peak, w->t);
        const uint32_t us = (uint32_t)(mono_us() - t0);
        pthread_mutex_lock(&w->mu);
        w->us = us;
        w->state = FH_MAPW_DONE;
    }
    pthread_mutex_unlock(&w->mu);
    return NULL;
}

void fh_hud_async(fh_hud *h, int on) {
    fh_hud_mapw *w = &h->mapw;
    if (on == w->on) return;
    if (on) {
        pthread_mutex_init(&w->mu, NULL);
        pthread_cond_init(&w->cv, NULL);
        w->quit = 0; w->state = FH_MAPW_IDLE;
        if (pthread_create(&w->th, NULL, map_main, h) != 0) return;
        w->on = 1;
        h->el[FH_EL_MAP].valid = 0;
        return;
    }
    pthread_mutex_lock(&w->mu);
    w->quit = 1;
    pthread_cond_signal(&w->cv);
    pthread_mutex_unlock(&w->mu);
    pthread_join(w->th, NULL);
    w->on = 0;
    h->el[FH_EL_MAP].valid = 0;
}

static void map_show(fh_hud *h, uint32_t key, double t) {
    h->cur = FH_EL_MAP;
    h->el[FH_EL_MAP].nrect = 0;
    reg(h, MAP_X, MAP_Y, FH_MAP_BOX, FH_MAP_BOX);
    const uint32_t *src = h->mapw.buf;
    for (int y = 0; y < FH_MAP_BOX; y++)
        memcpy(&h->cv.px[(size_t)(MAP_Y + y) * TG_UI_W + MAP_X], src + (size_t)y * FH_MAP_BOX, FH_MAP_BOX * 4);
    fh_cv_mark(&h->cv, MAP_X, MAP_Y, FH_MAP_BOX, FH_MAP_BOX);
    end(h, key, t);
}

static void el_map(fh_hud *h, const fh_hud_in *in, double t) {
    const int off = h->cfg.minimap == FH_MAP_OFF;
    fh_hud_mapw *w = &h->mapw;
    const double min_s = fabsf(h->yaw_deg - w->yaw) >= 0.5f ? MAP_TURN_S : MAP_IDLE_S;
    const uint32_t k = off ? 0 : h->frame_no;
    if (w->on && !off) {
        pthread_mutex_lock(&w->mu);
        const int st = w->state;
        if (st == FH_MAPW_DONE) {
            w->state = FH_MAPW_IDLE;
            prof_add(h, FH_PROF_MAP, w->us);
        }
        pthread_mutex_unlock(&w->mu);
        if (st == FH_MAPW_DONE && t - w->t < 0.2 && w->zero == h->zero_yaw_deg && w->in.mhz == in->mhz && w->in.bearing_source == in->bearing_source &&
            w->north_up == (h->cfg.minimap == FH_MAP_NORTH_UP)) map_show(h, w->key, w->t);
        const fh_hud_el *el = &h->el[FH_EL_MAP];
        if (el->valid && el->key) prof_add(h, FH_PROF_MAP_AGE, (uint32_t)(1e6 * (t - el->t_drawn)));
        if (st != FH_MAPW_BUSY && due(h, FH_EL_MAP, k, t, min_s)) {
            pthread_mutex_lock(&w->mu);
            w->in = *in;
            w->yaw = h->yaw_deg; w->zero = h->zero_yaw_deg;
            w->north_up = h->cfg.minimap == FH_MAP_NORTH_UP; w->peak = h->cfg.peak_hold_s;
            w->t = t; w->key = k;
            w->state = FH_MAPW_BUSY;
            pthread_cond_signal(&w->cv);
            pthread_mutex_unlock(&w->mu);
        }
        return;
    }
    if (!due(h, FH_EL_MAP, k, t, off ? 0 : min_s)) return;
    begin(h, FH_EL_MAP);
    if (!off) {
        w->yaw = h->yaw_deg;
        reg(h, MAP_X - 1, MAP_Y - 1, FH_MAP_BOX + 3, FH_MAP_BOX + 3);
        const uint64_t t0 = mono_us();
        fh_map_draw(&h->map, &h->cv, in, h->yaw_deg, h->zero_yaw_deg, h->cfg.minimap == FH_MAP_NORTH_UP, h->cfg.peak_hold_s, t);
        prof_add(h, FH_PROF_MAP, (uint32_t)(mono_us() - t0));
    }
    end(h, k, t);
}

static void el_bars(fh_hud *h, double t) {
    const int y0 = 716, hh = 180;
    int best = 0, bh[4];
    for (int i = 1; i < 4; i++) if (h->ant_s[i] > h->ant_s[best]) best = i;
    uint32_t k = hk(2166136261u, (uint32_t)h->cfg.bars);
    k = hk(k, (uint32_t)(h->state == FH_ST_SEARCH));
    for (int i = 0; i < 4; i++) {
        bh[i] = iround(norm_db(h->ant_s[i]) * (hh - 8));
        k = hk(k, (uint32_t)bh[i]);
        k = hk(k, (uint32_t)iround(norm_db(h->ant_s[i]) * 12));
    }
    k = hk(k, (uint32_t)best);
    if (!due(h, FH_EL_BARS, k, t, BARS_MIN_S)) return;
    begin(h, FH_EL_BARS);
    if (h->cfg.bars) {
        reg(h, 184, 694, 130, 246);
        for (int i = 0; i < 4; i++) {
            const int x = 184 + i * 36;
            fh_fill_rrect(&h->cv, x, y0, 22, hh, 7, PLATE);
            fh_stroke_rrect(&h->cv, x, y0, 22, hh, 7, 2, EDGE);
            if (bh[i] > 1) {
                fh_cv_clip(&h->cv, x + 3, y0 + hh - 4 - bh[i], 16, bh[i]);
                fh_fill_rrect(&h->cv, x + 3, y0 + hh - 4 - bh[i], 16, bh[i] + 8, 5,
                              i == best ? ANT_COL[i] : (ANT_COL[i] & 0x00ffffffu) | 0xb3000000u);
                fh_cv_unclip(&h->cv);
            }
            char n[2] = { (char)('1' + i), 0 };
            txt(h, TG_FONT_SMALL, x + 11, 918, n, ANT_COL[i], 2, 0);
        }
        const int cx = 388, cy = 806;
        reg(h, cx - 48, cy - 48, 96, 96);
        for (int i = 0; i < 4; i++) {
            const int a = iround(ANT_AZ[i] * FH_ANG_TURN / 360.0f), span = iround(25 * FH_ANG_TURN / 360.0f);
            const int lit = i == best && h->state != FH_ST_SEARCH;
            const int r1 = iround(34 + 12 * norm_db(h->ant_s[i]));
            if (lit) fh_arc(&h->cv, cx, cy, 26, r1 + 5, a - span, a + span, (ANT_COL[i] & 0x00ffffffu) | 0x40000000u);
            fh_arc(&h->cv, cx, cy, 26, r1, a - span, a + span, lit ? ANT_COL[i] : (ANT_COL[i] & 0x00ffffffu) | 0x66000000u);
        }
        fh_fill_disc(&h->cv, cx, cy, 19, 0xf2081018u);
        fh_ring(&h->cv, cx, cy, 16, 19, 0xe6c8e6fau);
        fh_line_aa(&h->cv, cx * 16, (cy - 19) * 16, cx * 16, (cy - 25) * 16, 64, 0xf2ebf8ffu);
    }
    end(h, k, t);
}

static void el_lvltxt(fh_hud *h, double t) {
    char s[24];
    snprintf(s, sizeof s, "%d", iround(h->level_s));
    const uint32_t k = hs(2166136261u, s);
    if (!due(h, FH_EL_LVLTXT, k, t, BARS_MIN_S)) return;
    begin(h, FH_EL_LVLTXT);
    reg(h, 184, 948, 300, 40);
    const int w = txt(h, TG_FONT_SMALL, 184, 968, s, INK, 0, 0);
    txt(h, TG_FONT_SMALL, 184 + w + 8, 968, "dBm", DIM, 0, 0);
    end(h, k, t);
}

static void el_ladder(fh_hud *h, double t) {
    const int x = 1436, y = 710, w = 12, hh = 240, cy = y + hh / 2;
    const float scale = (hh / 2) / 45.0f;
    const int ds = h->state, has = has_fix_state(ds);
    const float el = (float)(asin(clampf(-h->u_s[2], -1, 1)) / DEG);
    const int ey = cy - iround(clampf(el, -45, 45) * scale);
    const float pa = clampf(h->pitch_deg + 11.2f, -45, 45), pb = clampf(h->pitch_deg - 11.2f, -45, 45);
    const int wy0 = cy - iround(pa * scale), wy1 = cy - iround(pb * scale);
    uint32_t k = hk(hk(hk(2166136261u, (uint32_t)wy0), (uint32_t)wy1), (uint32_t)has);
    if (has) k = hk(hk(hk(k, (uint32_t)ey), (uint32_t)iround(el)), (uint32_t)(ds * 4 + h->on_target));
    if (!due(h, FH_EL_LADDER, k, t, BARS_MIN_S)) return;
    begin(h, FH_EL_LADDER);
    reg(h, 1330, 690, 129, 280);
    plate(h, x, y, w, hh, 6, EDGE);
    for (int e = -30; e <= 30; e += 30) {
        const int ty = cy - iround(e * scale);
        fh_fill_rect(&h->cv, x + w + 2, ty - 1, e == 0 ? 8 : 5, 3, 0xb3a0c8e1u);
    }
    fh_fill_rect(&h->cv, x + 2, wy0, w - 4, wy1 - wy0, 0x3896e6ffu);
    if (has) {
        float cc[3];
        memcpy(cc, ds == FH_ST_LOST ? C_GREY : h->on_target ? C_GREEN : ds == FH_ST_BEHIND ? C_AMBER : C_CYAN, sizeof cc);
        const uint32_t c = col3(cc, 1);
        fh_fill_tri(&h->cv, (x - 4) * 16, ey * 16, (x - 24) * 16, (ey - 13) * 16, (x - 24) * 16, (ey + 13) * 16, c);
        fh_fill_rect(&h->cv, x, ey - 2, w, 4, c);
        char s[16];
        snprintf(s, sizeof s, "%s%d", el > 0.5f ? "+" : el < -0.5f ? "-" : "", iround(fabsf(el)));
        txt(h, TG_FONT_SMALL, x - 32, ey, s, c, 1, 0);
    }
    end(h, k, t);
}

static void el_expert(fh_hud *h, const fh_hud_in *in, double t) {
    char a[96], b[96];
    const int on = h->cfg.expert;
    if (on) {
        snprintf(a, sizeof a, "ant %d %d %d %d dBm  conf %d  sig %d  az %d  el %d", iround(h->ant_s[0]), iround(h->ant_s[1]),
                 iround(h->ant_s[2]), iround(h->ant_s[3]), iround(in->conf), iround(in->sigma_deg), iround(h->rel_az), iround(h->rel_el));
        char lag[16] = "--";
        if (in->lag_ms != INT_MIN) snprintf(lag, sizeof lag, "%d", in->lag_ms);
        if (in->log_level == FH_LOG_OFF) snprintf(b, sizeof b, "ring %d q %.2f  lag %s ms  No log", iround(in->ring_az_deg), (double)in->ring_quality, lag);
        else snprintf(b, sizeof b, "ring %d q %.2f  lag %s ms  log %u MB  free %u MB", iround(in->ring_az_deg), (double)in->ring_quality, lag,
                 (unsigned)in->log_mb, (unsigned)in->free_mb);
    } else a[0] = b[0] = 0;
    const uint32_t k = hs(hs(hk(2166136261u, (uint32_t)on), a), b);
    if (!due(h, FH_EL_EXPERT, k, t, BARS_MIN_S)) return;
    begin(h, FH_EL_EXPERT);
    if (on) {
        reg(h, 500, 696, 820, 44);
        reg(h, 500, 932, 820, 44);
        txt(h, TG_FONT_SMALL, 500, 718, a, DIM, 0, 0);
        txt(h, TG_FONT_SMALL, 500, 954, b, DIM, 0, 0);
    }
    end(h, k, t);
}

static void el_panel(fh_hud *h, const fh_hud_in *in, double t) {
    uint32_t k = hk(hk(hk(2166136261u, (uint32_t)h->panel.sel), (uint32_t)h->cfg.arrow), (uint32_t)h->cfg.minimap);
    k = hk(hk(hk(k, (uint32_t)h->cfg.target), (uint32_t)h->cfg.log), (uint32_t)in->has_cal << 8 | (uint32_t)in->cal_mode << 4 | in->cal_grade);
    k = hk(hk(hk(k, in->log_mb), in->free_mb), (uint32_t)in->lag_ms);
    k = hk(k, (uint32_t)h->panel.view);
    if (!due(h, FH_EL_PANEL, k, t, 0)) return;
    begin(h, FH_EL_PANEL);
    reg(h, FH_PANEL_BX, FH_PANEL_BY, FH_PANEL_BW, FH_PANEL_BH);
    fh_panel_draw(&h->panel, &h->cv, h->ui, &h->cfg, in);
    end(h, k, t);
}

static void el_cal(fh_hud *h, const fh_hud_in *in, double t) {
    uint32_t k = hk(hk(hk(2166136261u, in->cal.phase), in->cal.mode), (uint32_t)in->src_state << 16 | (uint32_t)in->cal.hint << 8 | in->cal.want);
    for (int i = 0; i < 72; i++) k = hf(k, in->cal.fill[i], 16);
    k = hf(k, in->cal.beacon_az, 1); k = hf(k, in->cal.beacon_el, 1); k = hf(k, in->cal.rate_dps, 1);
    k = hf(k, in->cal.progress, 100); k = hf(k, in->level_db, 1);
    k = hf(k, in->cal.xerr, 1); k = hf(k, in->cal.resid, 10); k = hf(k, in->cal.discr, 10); k = hf(k, in->cal.cover, 1);
    k = hk(hk(k, (uint32_t)in->cal.verdict + 8), (uint32_t)in->cal.why << 2 | in->cal.kept);
    if (!due(h, FH_EL_CAL, k, t, CAL_MIN_S)) return;
    begin(h, FH_EL_CAL);
    reg(h, FH_SAFE_X0, FH_SAFE_Y0, FH_SAFE_X1 - FH_SAFE_X0, FH_SAFE_Y1 - FH_SAFE_Y0);
    fh_screens_cal(&h->cv, h->ui, in, t);
    end(h, k, t);
}

/* The Phase log: each part in its own box, redrawn when what it shows changes, the head views at 20 Hz and the rest at
 * 10 Hz at most */
static void el_plog(fh_hud *h, double t) {
    for (int part = 0; part < FH_PL_PARTS; part++) {
        const int e = FH_EL_COUNT + part;
        const uint32_t k = fh_screens_plog_key(h->plog, part, t);
        const double min = part >= FH_PL_YAW && part <= FH_PL_ROLL ? PLOG_HEAD_MIN_S : part == FH_PL_KEYS || part == FH_PL_TITLE || part == FH_PL_MAP ? 0 : PLOG_MIN_S;
        if (!due(h, e, k, t, min)) continue;
        const uint64_t t0 = mono_us();
        begin(h, e);
        tg_ui_box b;
        fh_screens_plog_box(part, &b);
        if (part == FH_PL_MAP && h->plog->state == FH_PLOG_REC && !h->plog->map.on && !h->plog->axes.on) {
            reg(h, 820, 206, 280, 326);
            reg(h, 610, 306, 210, 112);
            reg(h, 1100, 306, 210, 112);
            if (h->plog->arrow.spread_high) reg(h, 1100, 206, 210, 54);
        } else if (part == FH_PL_ROW && !h->plog->map.on && !h->plog->axes.on && !h->plog->find) {
            reg(h, 670, 538, 540, 80);
        } else if (part == FH_PL_YAW) {
            reg(h, 1380, 236, 160, 164);
            reg(h, 1480, 206, 160, 50);
            reg(h, 1560, 270, 200, 100);
        } else reg(h, b.x, b.y, b.w, b.h);
        fh_cv_clip(&h->cv, b.x, b.y, b.w, b.h);
        fh_screens_plog(&h->cv, h->ui, h->plog, part, t);
        fh_cv_unclip(&h->cv);
        end(h, k, t);
        prof_add(h, FH_EL_PLOG, (uint32_t)(mono_us() - t0));
    }
}

/* Keeps only the tiles whose pixels differ from what was last presented: a redraw that gives the same pixels pushes
 * nothing. After fh_hud_invalidate, and on the first frame, everything is pushed. Tiles of the moving arrow are pushed
 * without comparing (they change every frame); their shadow is brought up to date when they are next compared. */
static void diff_tiles(fh_hud *h) {
    if (h->send_all) {
        fh_dirty_all(&h->frame);
        memcpy(h->shadow, h->cv.px, sizeof h->shadow);
        fh_dirty_clear(&h->stale);
        fh_dirty_clear(&h->force);
        h->send_all = 0;
        return;
    }
    for (int ty = 0; ty < FH_TILES_Y; ty++) {
        const uint32_t forced = h->frame.row[ty] & h->force.row[ty];
        h->stale.row[ty] |= forced;
        for (int tx = 0; tx < FH_TILES_X; tx++) {
            if (!(h->frame.row[ty] >> tx & 1) || (forced >> tx & 1)) continue;
            const int x0 = tx * FH_TILE, y0 = ty * FH_TILE;
            const int w = x0 + FH_TILE > TG_UI_W ? TG_UI_W - x0 : FH_TILE, hh = y0 + FH_TILE > TG_UI_H ? TG_UI_H - y0 : FH_TILE;
            int same = !(h->stale.row[ty] >> tx & 1);
            h->stale.row[ty] &= ~(1u << tx);
            for (int y = y0; y < y0 + hh && same; y++)
                same = !memcmp(&h->cv.px[(size_t)y * TG_UI_W + x0], &h->shadow[(size_t)y * TG_UI_W + x0], (size_t)w * 4);
            if (same) { h->frame.row[ty] &= ~(1u << tx); continue; }
            for (int y = y0; y < y0 + hh; y++)
                memcpy(&h->shadow[(size_t)y * TG_UI_W + x0], &h->cv.px[(size_t)y * TG_UI_W + x0], (size_t)w * 4);
        }
    }
}

/* ---- the frame -------------------------------------------------------------------------------------------------- */

void fh_hud_init(fh_hud *h, tg_ui *ui, const fh_cfg *c) {
    memset(h, 0, sizeof *h);
    h->ui = ui;
    h->cfg = *c;
    fh_cv_init(&h->cv, tg_ui_pixels(ui), TG_UI_W, TG_UI_H, &h->frame);
    for (int i = 0; i < 256; i++) {
        const float v = i / 255.0f;
        int j = 1;
        while (j < 4 && v > RAMP[j][0]) j++;
        const float u = (v - RAMP[j - 1][0]) / (RAMP[j][0] - RAMP[j - 1][0]);
        h->heat_ramp[i] = col(RAMP[j - 1][1] + (RAMP[j][1] - RAMP[j - 1][1]) * u, RAMP[j - 1][2] + (RAMP[j][2] - RAMP[j - 1][2]) * u,
                              RAMP[j - 1][3] + (RAMP[j][3] - RAMP[j - 1][3]) * u, 1);
    }
    fh_arrow_init(&h->arrow);
    fh_map_init(&h->map, 1.0f);
    h->t_target = -1;
    h->t_mark = -1e9;
}

void fh_hud_config(fh_hud *h, const fh_cfg *c) {
    h->cfg = *c;
    invalidate_hunt(h);
    h->el[FH_EL_PANEL].valid = 0;
}

void fh_hud_rezero(fh_hud *h, const float q_now[4]) {
    const fh_r3 R = rot_from_q(q_now);
    h->zero_yaw_deg = (float)(atan2(R.m[3], R.m[0]) / DEG);
    h->peak_db = h->level_s;
    h->peak_t = h->t_last;
}

void fh_hud_invalidate(fh_hud *h) { h->full = 1; h->send_all = 1; }

int fh_hud_panel_key(fh_hud *h, int key, int *row) {
    int r = FH_ROW_CLOSE;
    const int res = fh_panel_key(&h->panel, &h->cfg, key, &r);
    if (row) *row = r;
    return res;
}

int fh_hud_text_boxes(const fh_hud *h, tg_ui_box *out, int max) {
    int n = 0;
    if (h->screen) return 0;
    for (int e = 0; e < FH_EL_COUNT && !h->panel.open; e++)
        for (int i = 0; i < h->el[e].ntext && n < max; i++) out[n++] = h->el[e].text[i];
    return n;
}

void fh_hud_frame(fh_hud *h, const fh_hud_in *in, const float q_now[4], double t_s, fh_hud_out *out) {
    const uint64_t t0 = mono_us();
    double dt = h->started ? t_s - h->t_last : 0;
    if (dt < 0) dt = 0;
    if (dt > 0.25) dt = 0.25;
    if (!h->started) h->send_all = 1;
    if (!h->started || h->full) { clear_all(h); h->full = 0; }
    update(h, in, q_now, t_s, dt);
    h->started = 1;
    h->t_last = t_s;
    h->frame_no++;
    h->throttled = 0;

    const int cal = in->state == FH_ST_CAL || in->cal.active || in->cal.shown;
    const int scr = h->plog ? 2 : cal;
    if (scr != h->screen) { h->screen = scr; clear_all(h); }
#define TIMED(e, call) do { const uint64_t t_ = mono_us(); const uint32_t k_ = h->el[e].key, v_ = (uint32_t)h->el[e].valid; \
        call; if (h->el[e].key != k_ || (uint32_t)h->el[e].valid != v_) prof_add(h, e, (uint32_t)(mono_us() - t_)); } while (0)
    if (h->plog) el_plog(h, t_s);
    else if (cal) TIMED(FH_EL_CAL, el_cal(h, in, t_s));
    else if (h->panel.open) {
        TIMED(FH_EL_PANEL, el_panel(h, in, t_s));
        h->panel_was_open = 1;
    } else {
        if (h->panel_was_open) {
            begin(h, FH_EL_PANEL);
            h->el[FH_EL_PANEL].valid = 0;
            invalidate_hunt(h);
            h->panel_was_open = 0;
        }
        TIMED(FH_EL_CHAN, el_chan(h, in, t_s));
        TIMED(FH_EL_STATE, el_state(h, in, t_s));
        TIMED(FH_EL_NOTES, el_notes(h, in, t_s));
        TIMED(FH_EL_STAGE, el_stage(h, in, q_now, t_s));
        TIMED(FH_EL_MSG, el_msg(h, in, t_s));
        TIMED(FH_EL_DIST, el_dist(h, in, t_s));
        TIMED(FH_EL_LEVEL, el_level(h, t_s));
        TIMED(FH_EL_MAP, el_map(h, in, t_s));
        TIMED(FH_EL_BARS, el_bars(h, t_s));
        TIMED(FH_EL_LVLTXT, el_lvltxt(h, t_s));
        TIMED(FH_EL_LADDER, el_ladder(h, t_s));
        TIMED(FH_EL_EXPERT, el_expert(h, in, t_s));
    }
#undef TIMED

    const uint64_t td = mono_us();
    diff_tiles(h);
    prof_add(h, FH_PROF_DIFF, (uint32_t)(mono_us() - td));
    out->nboxes = fh_dirty_boxes(&h->frame, out->boxes, FH_HUD_BOXES);
    out->px = out->nboxes < 0 ? (uint32_t)(TG_UI_W * TG_UI_H) : (uint32_t)fh_dirty_pixels(out->boxes, out->nboxes);
    fh_dirty_clear(&h->frame);
    fh_dirty_clear(&h->force);
    out->draw_us = (uint32_t)(mono_us() - t0);
}

void fh_hud_rebind(fh_hud *h, tg_ui *ui) {
    h->ui = ui;
    h->cv.px = tg_ui_pixels(ui);
    fh_hud_invalidate(h);
}

void fh_icon_paths(fh_canvas *c, uint8_t *buf, const char *const *strokes, int x, int y, int size, float lw, uint32_t argb) {
    const float sc = size / 24.0f;
    int mg = (int)ceilf(lw * sc / 2) + 2, side = size + 2 * mg;
    if (side > FH_ICON_BUF) { side = FH_ICON_BUF; mg = (side - size) / 2; }
    fh_canvas lay;
    fh_cv_init_a8(&lay, buf, x - mg, y - mg, side, side);
    memset(buf, 0, (size_t)side * side);
    for (int i = 0; i < 4 && strokes[i]; i++) run_path(&lay, strokes[i], (float)x, (float)y, sc, iround(lw * sc * FH_Q4), 0);
    fh_blit_a8(c, &lay, argb, (int)(argb >> 24));
}
