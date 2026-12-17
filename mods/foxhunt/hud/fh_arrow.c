// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_arrow.h"
#include <math.h>
#include <stdint.h>
#include <string.h>

#define NV 7
#define THICK 0.12f
#define CAM_F 1080.0f
#define CAM_Z0 6.0f
#define CAM_CX 960.0f
#define CAM_CY 330.0f
#define FLAT_PX 150.0f
#define DASH_ON 14.0f
#define DASH_PERIOD 24.0f
#define LOW_CONF 20.0f

static const float OUTLINE[NV][2] = { { 1, 0 }, { -0.1f, 0.8f }, { 0.1f, 0.3f }, { -1, 0.3f }, { -1, -0.3f },
                                      { 0.1f, -0.3f }, { -0.1f, -0.8f } };
static const uint8_t CAP_TRIS[5][3] = { { 0, 1, 2 }, { 0, 2, 5 }, { 0, 5, 6 }, { 2, 3, 4 }, { 2, 4, 5 } };
static const float PALETTE[4][2][3] = {
    { { 38, 98, 255 }, { 86, 236, 255 } },
    { { 28, 190, 104 }, { 160, 255, 200 } },
    { { 255, 140, 20 }, { 255, 224, 130 } },
    { { 110, 120, 136 }, { 165, 176, 192 } },
};
/* the prototype's four halo strokes (60/.04 40/.06 24/.09 12/.13) add up to about 0.29 (1 - d/32)^1.5 */
#define HALO_PEAK 0.29f
#define D2_STEP 4                                   /* the coverage tables take d squared in 1/4 pixel squared */
#define RIM_EXT 6.5f
static uint8_t halo_lut[(FH_ARROW_HALO_PX + 1) * (FH_ARROW_HALO_PX + 1) * D2_STEP + 1];
static uint8_t rim_lut[7 * 7 * D2_STEP + 1];
#define FIT_PAD 12.0f

typedef struct {
    float c[FH_ARROW_VERTS][3];
    float xy[FH_ARROW_VERTS][2];
    int front[FH_ARROW_FACES];
    float shade[FH_ARROW_FACES], z[FH_ARROW_FACES];
    int order[FH_ARROW_FACES], nvis;
} proj;

static float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }

static void cross(const float a[3], const float b[3], float o[3]) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
static float len3(const float a[3]) { return sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }
static void norm3(float a[3]) {
    float l = len3(a);
    if (l <= 0) l = 1;
    a[0] /= l; a[1] /= l; a[2] /= l;
}

static void quat_rot(const float q[4], float R[3][3]) {
    float w = q[0], x = q[1], y = q[2], z = q[3];
    float n = w * w + x * x + y * y + z * z;
    if (n <= 0) { w = 1; x = y = z = 0; n = 1; }
    float s = 2 / n;
    R[0][0] = 1 - s * (y * y + z * z); R[0][1] = s * (x * y - w * z); R[0][2] = s * (x * z + w * y);
    R[1][0] = s * (x * y + w * z); R[1][1] = 1 - s * (x * x + z * z); R[1][2] = s * (y * z - w * x);
    R[2][0] = s * (x * z - w * y); R[2][1] = s * (y * z + w * x); R[2][2] = 1 - s * (x * x + y * y);
}
static void rot_t(float R[3][3], const float v[3], float o[3]) {
    for (int i = 0; i < 3; i++) o[i] = R[0][i] * v[0] + R[1][i] * v[1] + R[2][i] * v[2];
}

static void basis(const float q[4], const float u[3], float f[3], float r[3], float t[3]) {
    float R[3][3], down[3] = { 0, 0, -1 }, upw[3], up[3], fu[3];
    quat_rot(q, R);
    float uu[3] = { u[0], u[1], u[2] };
    norm3(uu);
    rot_t(R, uu, f);
    rot_t(R, down, upw);
    cross(f, upw, fu);
    float m = len3(fu);
    float s = clampf((m - 0.1f) / 0.2f, 0, 1);
    s = s * s * (3 - 2 * s);
    for (int i = 0; i < 3; i++) up[i] = down[i] + (upw[i] - down[i]) * s;
    norm3(up);
    cross(f, up, r);
    if (len3(r) < 1e-4f) {
        r[0] = -f[1] * f[0]; r[1] = 1 - f[1] * f[1]; r[2] = -f[1] * f[2];
    }
    norm3(r);
    cross(r, f, t);
}

static void to_cam(const float p[3], float o[3]) {
    static const float CT = 0.906307787f, ST = 0.422618262f;      /* cos and sin of the 25 degree tilt */
    float X = p[1], Y = p[2], Z = p[0];
    o[0] = X;
    o[1] = Y * CT - Z * ST;
    o[2] = Y * ST + Z * CT;
}

static int face_verts(int k, int out[NV]) {
    if (k < 2) {
        for (int i = 0; i < NV; i++) out[i] = i + k * NV;
        return NV;
    }
    int i = k - 2, j = (i + 1) % NV;
    out[0] = i; out[1] = j; out[2] = j + NV; out[3] = i + NV;
    return 4;
}

static void face_normal(int k, float n[3]) {
    if (k < 2) { n[0] = 0; n[1] = 0; n[2] = k ? -1.f : 1.f; return; }
    int i = k - 2, j = (i + 1) % NV;
    float dx = OUTLINE[j][0] - OUTLINE[i][0], dy = OUTLINE[j][1] - OUTLINE[i][1], l = sqrtf(dx * dx + dy * dy);
    n[0] = dy / l; n[1] = -dx / l; n[2] = 0;
}

static void project3d(const fh_arrow_in *in, proj *p) {
    static const float LIGHT[3] = { -0.4977f, -0.5972f, -0.6171f };
    float f[3], r[3], t[3];
    basis(in->q_head, in->u, f, r, t);
    for (int k = 0; k < FH_ARROW_VERTS; k++) {
        const float *o = OUTLINE[k % NV];
        float az = k < NV ? THICK : -THICK, h[3];
        for (int i = 0; i < 3; i++) h[i] = in->size * (o[0] * f[i] + o[1] * r[i] + az * t[i]);
        to_cam(h, p->c[k]);
        p->c[k][2] += CAM_Z0;
        float zz = p->c[k][2] > 0.05f ? p->c[k][2] : 0.05f;
        p->xy[k][0] = CAM_CX + CAM_F * p->c[k][0] / zz;
        p->xy[k][1] = CAM_CY + CAM_F * p->c[k][1] / zz + in->bob_px;
    }
    p->nvis = 0;
    for (int k = 0; k < FH_ARROW_FACES; k++) {
        float n[3], nh[3], nc[3], g[3] = { 0, 0, 0 };
        int v[NV], m = face_verts(k, v);
        face_normal(k, n);
        for (int i = 0; i < 3; i++) nh[i] = n[0] * f[i] + n[1] * r[i] + n[2] * t[i];
        to_cam(nh, nc);
        for (int a = 0; a < m; a++)
            for (int i = 0; i < 3; i++) g[i] += p->c[v[a]][i] / m;
        p->front[k] = nc[0] * g[0] + nc[1] * g[1] + nc[2] * g[2] < 0;
        float lam = nc[0] * LIGHT[0] + nc[1] * LIGHT[1] + nc[2] * LIGHT[2];
        p->shade[k] = 0.35f + 0.65f * (lam > 0 ? lam : 0);
        p->z[k] = g[2];
        if (p->front[k]) p->order[p->nvis++] = k;
    }
    for (int a = 1; a < p->nvis; a++)
        for (int b = a; b > 0 && p->z[p->order[b]] > p->z[p->order[b - 1]]; b--) {
            int s = p->order[b]; p->order[b] = p->order[b - 1]; p->order[b - 1] = s;
        }
}

/* Shrinks the arrow about the anchor until its outline fits the box: the prototype let a steep arrow overflow it. */
static void project_fit(const fh_arrow_in *in, proj *p) {
    fh_arrow_in f = *in;
    const float lim[4] = { FH_ARROW_BOX_X + FIT_PAD, FH_ARROW_BOX_Y + FIT_PAD,
                           FH_ARROW_BOX_X + FH_ARROW_BOX_W - FIT_PAD, FH_ARROW_BOX_Y + FH_ARROW_BOX_H - FIT_PAD };
    for (int it = 0; it < 4; it++) {
        project3d(&f, p);
        float k = 1;
        for (int i = 0; i < FH_ARROW_VERTS; i++) {
            float dx = p->xy[i][0] - CAM_CX, dy = p->xy[i][1] - CAM_CY - f.bob_px;
            if (dx < 0 && p->xy[i][0] < lim[0]) k = fminf(k, (CAM_CX - lim[0]) / -dx);
            if (dx > 0 && p->xy[i][0] > lim[2]) k = fminf(k, (lim[2] - CAM_CX) / dx);
            if (dy < 0 && p->xy[i][1] < lim[1]) k = fminf(k, (CAM_CY + f.bob_px - lim[1]) / -dy);
            if (dy > 0 && p->xy[i][1] > lim[3]) k = fminf(k, (lim[3] - CAM_CY - f.bob_px) / dy);
        }
        if (k >= 0.999f) return;
        f.size *= k * 0.99f;
    }
    project3d(&f, p);
}

static float rel_az(const fh_arrow_in *in) {
    float R[3][3], h[3];
    quat_rot(in->q_head, R);
    rot_t(R, in->u, h);
    return atan2f(h[1], h[0]);
}

static void project_flat(const fh_arrow_in *in, float xy[NV][2]) {
    float psi = rel_az(in), cs = cosf(psi), sn = sinf(psi), s = FLAT_PX * in->size / 1.3f;
    for (int i = 0; i < NV; i++) {
        float px = OUTLINE[i][1] * s, py = -OUTLINE[i][0] * s;
        xy[i][0] = CAM_CX + px * cs - py * sn;
        xy[i][1] = CAM_CY + in->bob_px + px * sn + py * cs;
    }
}

int fh_arrow_project(const fh_arrow_in *in, float xy[FH_ARROW_VERTS][2]) {
    if (in->style == FH_ARROW_FLAT_RING) {
        float f[NV][2];
        project_flat(in, f);
        for (int k = 0; k < FH_ARROW_VERTS; k++) { xy[k][0] = f[k % NV][0]; xy[k][1] = f[k % NV][1]; }
        return 1;
    }
    proj p;
    project_fit(in, &p);
    memcpy(xy, p.xy, sizeof p.xy);
    return p.nvis;
}

void fh_arrow_palette(int col, float out[2][3]) {
    if (col < 0 || col > FH_COL_GREY) col = FH_COL_CYAN;
    memcpy(out, PALETTE[col], sizeof PALETTE[col]);
}

void fh_arrow_sway(const float u[3], float sigma_deg, double t_s, float out[3]) {
    float az = atan2f(u[1], u[0]), h = sqrtf(u[0] * u[0] + u[1] * u[1]);
    float sw = FH_ARROW_SWAY ? clampf(sigma_deg, 0, 60) * (float)sin(2 * M_PI * 0.5 * t_s) : 0;
    az += sw * (float)(M_PI / 180);
    out[0] = h * cosf(az);
    out[1] = h * sinf(az);
    out[2] = u[2];
}

static void build_luts(void) {
    if (halo_lut[0]) return;
    for (int i = 0; i < (int)sizeof halo_lut; i++) {
        float f = clampf(1 - sqrtf((float)i / D2_STEP) / FH_ARROW_HALO_PX, 0, 1);
        halo_lut[i] = (uint8_t)(HALO_PEAK * f * sqrtf(f) * 255 + 0.5f);
    }
    for (int i = 0; i < (int)sizeof rim_lut; i++) {
        float d = sqrtf((float)i / D2_STEP);
        float v = fmaxf(clampf(2.1f - d, 0, 1), fmaxf(0.34f * clampf(3.75f - d, 0, 1), 0.16f * clampf(6 - d, 0, 1)));
        rim_lut[i] = (uint8_t)(v * 255 + 0.5f);
    }
}

void fh_arrow_init(fh_arrow *a) {
    memset(a, 0, sizeof *a);
    for (int l = 0; l < 3; l++)
        for (int y = 0; y < FH_ARROW_BOX_H; y++) { a->ext[l][y][0] = INT16_MAX; a->ext[l][y][1] = INT16_MIN; }
    for (int y = 0; y < FH_ARROW_BOX_H / 2 + 2; y++) { a->ext2[y][0] = INT16_MAX; a->ext2[y][1] = INT16_MIN; }
    build_luts();
}

/* ---- layers ------------------------------------------------------------- */

typedef struct { int x0, y0, x1, y1; } reg;          /* screen pixels, end exclusive */

#define LW FH_ARROW_BOX_W
#define LIX(x, y) (((y) - FH_ARROW_BOX_Y) * LW + ((x) - FH_ARROW_BOX_X))

typedef int16_t ext_t[2];
static inline void ext_add(ext_t *ex, int y, int x0, int x1) {
    if (x0 >= x1) return;
    int16_t *e = ex[y - FH_ARROW_BOX_Y];
    if (x0 < e[0]) e[0] = (int16_t)x0;
    if (x1 > e[1]) e[1] = (int16_t)x1;
}

static void fill_tri(uint8_t *L, ext_t *ex, reg g, const float *a, const float *b, const float *c, uint8_t id) {
    float area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
    if (fabsf(area) < 1e-6f) return;
    if (area < 0) { const float *s = b; b = c; c = s; }
    int x0 = (int)floorf(fminf(a[0], fminf(b[0], c[0]))), x1 = (int)ceilf(fmaxf(a[0], fmaxf(b[0], c[0])));
    int y0 = (int)floorf(fminf(a[1], fminf(b[1], c[1]))), y1 = (int)ceilf(fmaxf(a[1], fmaxf(b[1], c[1])));
    if (x0 < g.x0) x0 = g.x0;
    if (y0 < g.y0) y0 = g.y0;
    if (x1 > g.x1) x1 = g.x1;
    if (y1 > g.y1) y1 = g.y1;
    const float *v[3] = { a, b, c };
    for (int y = y0; y < y1; y++) {
        float py = y + 0.5f;
#define IN(x_) ((b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * ((x_) + 0.5f - a[0]) >= 0 && \
                (c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * ((x_) + 0.5f - b[0]) >= 0 && \
                (a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * ((x_) + 0.5f - c[0]) >= 0)
        /* each edge bounds the row from one side; the bounds are widened by a pixel and the ends settled with the
         * exact test, so the span is the pixels the test accepts */
        int lo = x0, hi = x1;
        for (int i = 0; i < 3; i++) {
            const float *p = v[i], *q = v[(i + 1) % 3];
            const float A = -(q[1] - p[1]), B = (q[0] - p[0]) * (py - p[1]);
            if (A == 0) { if (B < 0) lo = hi; continue; }
            const float xb = p[0] - B / A - 0.5f;
            if (!(xb > -1e6f && xb < 1e6f)) continue;
            if (A > 0) { const int k = (int)floorf(xb) - 1; if (k > lo) lo = k; }
            else { const int k = (int)ceilf(xb) + 2; if (k < hi) hi = k; }
        }
        while (lo < hi && !IN(lo)) lo++;
        while (hi > lo && !IN(hi - 1)) hi--;
#undef IN
        if (lo < hi) { memset(L + LIX(lo, y), id, (size_t)(hi - lo)); ext_add(ex, y, lo, hi); }
    }
}

enum { ST_LINE, ST_HALO, ST_RIM };

/* Max-combines the coverage of a segment into a layer; with face != NULL only where no face nearer than maxid covers
 * the pixel (the prototype's per-face erase of the rim). Each row is done in two passes: the distances (they vectorise),
 * then the coverage. */
static void stroke(uint8_t *L, ext_t *exr, reg g, const float *p0, const float *p1, int mode, float w, float alpha, int dash,
                   const uint8_t *face, int maxid) {
    float ext = mode == ST_HALO ? FH_ARROW_HALO_PX + 1 : mode == ST_RIM ? RIM_EXT : w / 2 + 1;
    int x0 = (int)floorf(fminf(p0[0], p1[0]) - ext), x1 = (int)ceilf(fmaxf(p0[0], p1[0]) + ext);
    int y0 = (int)floorf(fminf(p0[1], p1[1]) - ext), y1 = (int)ceilf(fmaxf(p0[1], p1[1]) + ext);
    if (x0 < g.x0) x0 = g.x0;
    if (y0 < g.y0) y0 = g.y0;
    if (x1 > g.x1) x1 = g.x1;
    if (y1 > g.y1) y1 = g.y1;
    float dx = p1[0] - p0[0], dy = p1[1] - p0[1], ll = dx * dx + dy * dy, len = sqrtf(ll);
    const uint8_t *lut = mode == ST_HALO ? halo_lut : rim_lut;
    const int n = mode == ST_HALO ? (int)sizeof halo_lut : (int)sizeof rim_lut;
    const float inv_ll = ll > 0 ? 1 / ll : 0, nf = (float)n, hw = w / 2 + 0.5f;
    const int a256 = (int)(alpha * 256 + 0.5f);
    float d2r[LW];
    int16_t vr[LW];
    for (int y = y0; y < y1; y++) {
        float py = y + 0.5f - p0[1];
        int xa = x0, xb = x1;
        if (fabsf(dy) > 1e-3f) {
            float m = (py * dx) / dy, e = fabsf(ext * len / dy);
            int lo = (int)floorf(p0[0] + m - e), hi = (int)ceilf(p0[0] + m + e) + 1;
            if (lo > xa) xa = lo;
            if (hi < xb) xb = hi;
        }
        const int cnt = xb - xa;
        if (cnt <= 0) continue;
        ext_add(exr, y, xa, xb);
        const float pyd = py * dy, fx0 = xa + 0.5f - p0[0];
        uint8_t *row = L + LIX(xa, y);
        const uint8_t *frow = face ? face + LIX(xa, y) : NULL;
        if (mode != ST_LINE) {
            for (int k = 0; k < cnt; k++) {
                const float px = fx0 + k, t = (px * dx + pyd) * inv_ll;
                const float s = t < 0 ? 0 : t > 1 ? 1 : t;
                const float ex = px - s * dx, ey = py - s * dy, q = (ex * ex + ey * ey) * D2_STEP;
                vr[k] = (int16_t)(q < nf ? (int)q : n);
            }
            for (int k = 0; k < cnt; k++) {
                const int i = vr[k];
                if (i >= n || (frow && frow[k] > maxid)) continue;
                const int b = (lut[i] * a256 + 128) >> 8;
                if (b > row[k]) row[k] = (uint8_t)(b > 255 ? 255 : b);
            }
            continue;
        }
        if (dash) {
            for (int k = 0; k < cnt; k++) {
                if (frow && frow[k] > maxid) continue;
                float px = fx0 + k;
                float s = clampf((px * dx + pyd) * inv_ll, 0, 1);
                float ex = px - s * dx, ey = py - s * dy, v = clampf(hw - sqrtf(ex * ex + ey * ey), 0, 1);
                if (v > 0) {
                    float ph = fmodf(s * len, DASH_PERIOD);
                    v *= clampf(fminf(ph + 0.5f, DASH_ON + 0.5f - ph), 0, 1);
                }
                const int b = (int)(v * alpha * 255 + 0.5f);
                if (b > row[k]) row[k] = (uint8_t)(b > 255 ? 255 : b);
            }
            continue;
        }
        for (int k = 0; k < cnt; k++) {
            const float px = fx0 + k, t = (px * dx + pyd) * inv_ll;
            const float s = t < 0 ? 0 : t > 1 ? 1 : t;
            const float ex = px - s * dx, ey = py - s * dy;
            float v = hw - sqrtf(ex * ex + ey * ey);
            v = v < 0 ? 0 : v > 1 ? 1 : v;
            d2r[k] = v * alpha * 255 + 0.5f;
        }
        for (int k = 0; k < cnt; k++) {
            if (frow && frow[k] > maxid) continue;
            const int b = (int)d2r[k];
            if (b > row[k]) row[k] = (uint8_t)(b > 255 ? 255 : b);
        }
    }
}

/* The solid arrow's rim edge: the rim's coverage table and its 1.3 px white core line from one distance per pixel,
 * where no nearer face covers the pixel (stroke's ST_RIM and ST_LINE at alpha 0.95, together). */
static void rim_core(fh_arrow *a, reg g, const float *p0, const float *p1, int maxid) {
    const float ext = RIM_EXT, hw = 1.3f / 2 + 0.5f;
    int x0 = (int)floorf(fminf(p0[0], p1[0]) - ext), x1 = (int)ceilf(fmaxf(p0[0], p1[0]) + ext);
    int y0 = (int)floorf(fminf(p0[1], p1[1]) - ext), y1 = (int)ceilf(fmaxf(p0[1], p1[1]) + ext);
    if (x0 < g.x0) x0 = g.x0;
    if (y0 < g.y0) y0 = g.y0;
    if (x1 > g.x1) x1 = g.x1;
    if (y1 > g.y1) y1 = g.y1;
    const float dx = p1[0] - p0[0], dy = p1[1] - p0[1], ll = dx * dx + dy * dy, len = sqrtf(ll);
    const float inv_ll = ll > 0 ? 1 / ll : 0, nf = (float)sizeof rim_lut, hw2 = hw * hw;
    float d2r[LW];
    for (int y = y0; y < y1; y++) {
        const float py = y + 0.5f - p0[1];
        int xa = x0, xb = x1;
        if (fabsf(dy) > 1e-3f) {
            const float m = (py * dx) / dy, e = fabsf(ext * len / dy);
            const int lo = (int)floorf(p0[0] + m - e), hi = (int)ceilf(p0[0] + m + e) + 1;
            if (lo > xa) xa = lo;
            if (hi < xb) xb = hi;
        }
        const int cnt = xb - xa;
        if (cnt <= 0) continue;
        ext_add(a->ext[1], y, xa, xb);
        ext_add(a->ext[2], y, xa, xb);
        const float pyd = py * dy, fx0 = xa + 0.5f - p0[0];
        for (int k = 0; k < cnt; k++) {
            const float px = fx0 + k, t = (px * dx + pyd) * inv_ll;
            const float s = t < 0 ? 0 : t > 1 ? 1 : t;
            const float ex = px - s * dx, ey = py - s * dy;
            d2r[k] = ex * ex + ey * ey;
        }
        uint8_t *rim = a->rim + LIX(xa, y), *core = a->core + LIX(xa, y);
        const uint8_t *frow = a->face + LIX(xa, y);
        for (int k = 0; k < cnt; k++) {
            if (frow[k] > maxid) continue;
            const float d2 = d2r[k], q = d2 * D2_STEP;
            if (q >= nf) continue;
            const int b = rim_lut[(int)q];
            if (b > rim[k]) rim[k] = (uint8_t)b;
            if (d2 < hw2) {
                float v = hw - sqrtf(d2);
                v = v < 0 ? 0 : v > 1 ? 1 : v;
                const int c = (int)(v * 0.95f * 255 + 0.5f);
                if (c > core[k]) core[k] = (uint8_t)c;
            }
        }
    }
}

/* ---- the halo at half resolution: a soft glow, sampled at the centre of each 2 x 2 block and upsampled bilinearly
 * (four times fewer distance evaluations than per pixel) ---- */
#define HW2 (FH_ARROW_BOX_W / 2 + 2)
#define H2IX(X, Y) (((Y) + 1) * HW2 + (X) + 1)

static void halo_half(fh_arrow *a, reg g, const float *p0, const float *p1, float alpha) {
    const float ext = FH_ARROW_HALO_PX + 1;
    const int gx0 = (g.x0 - FH_ARROW_BOX_X) >> 1, gx1 = (g.x1 - FH_ARROW_BOX_X + 1) >> 1;
    const int gy0 = (g.y0 - FH_ARROW_BOX_Y) >> 1, gy1 = (g.y1 - FH_ARROW_BOX_Y + 1) >> 1;
    int Y0 = (int)floorf((fminf(p0[1], p1[1]) - ext - FH_ARROW_BOX_Y - 1) / 2), Y1 = (int)ceilf((fmaxf(p0[1], p1[1]) + ext - FH_ARROW_BOX_Y - 1) / 2) + 1;
    int X0 = (int)floorf((fminf(p0[0], p1[0]) - ext - FH_ARROW_BOX_X - 1) / 2), X1 = (int)ceilf((fmaxf(p0[0], p1[0]) + ext - FH_ARROW_BOX_X - 1) / 2) + 1;
    if (Y0 < gy0) Y0 = gy0;
    if (Y1 > gy1) Y1 = gy1;
    if (X0 < gx0) X0 = gx0;
    if (X1 > gx1) X1 = gx1;
    const float dx = p1[0] - p0[0], dy = p1[1] - p0[1], ll = dx * dx + dy * dy, len = sqrtf(ll);
    const float inv_ll = ll > 0 ? 1 / ll : 0, nf = (float)sizeof halo_lut;
    const int n = (int)sizeof halo_lut, a256 = (int)(alpha * 256 + 0.5f);
    int16_t vr[HW2];
    for (int Y = Y0; Y < Y1; Y++) {
        const float py = FH_ARROW_BOX_Y + 2 * Y + 1.0f - p0[1];
        int xa = X0, xb = X1;
        if (fabsf(dy) > 1e-3f) {
            const float m = (py * dx) / dy, e = fabsf(ext * len / dy);
            const int lo = (int)floorf((p0[0] + m - e - FH_ARROW_BOX_X - 1) / 2), hi = (int)ceilf((p0[0] + m + e - FH_ARROW_BOX_X - 1) / 2) + 1;
            if (lo > xa) xa = lo;
            if (hi < xb) xb = hi;
        }
        const int cnt = xb - xa;
        if (cnt <= 0) continue;
        int16_t *e = a->ext2[Y + 1];
        if (xa < e[0]) e[0] = (int16_t)xa;
        if (xb > e[1]) e[1] = (int16_t)xb;
        const float pyd = py * dy, fx0 = FH_ARROW_BOX_X + 2 * xa + 1.0f - p0[0];
        for (int k = 0; k < cnt; k++) {
            const float px = fx0 + 2 * k, t = (px * dx + pyd) * inv_ll;
            const float s = t < 0 ? 0 : t > 1 ? 1 : t;
            const float ex = px - s * dx, ey = py - s * dy, q = (ex * ex + ey * ey) * D2_STEP;
            vr[k] = (int16_t)(q < nf ? (int)q : n);
        }
        uint8_t *row = a->halo2 + H2IX(xa, Y);
        for (int k = 0; k < cnt; k++) {
            if (vr[k] >= n) continue;
            const int b = (halo_lut[vr[k]] * a256 + 128) >> 8;
            if (b > row[k]) row[k] = (uint8_t)(b > 255 ? 255 : b);
        }
    }
}

/* One row of the halo at full resolution, into out[x - FH_ARROW_BOX_X + 2] for x in [*x0, *x1) (clipped to g); 0 when the
 * row has none.
 * Each pixel mixes its four nearest samples 9:3:3:1, the vertical mix first. */
static int halo_row(const fh_arrow *a, reg g, int y, uint8_t *out, int *x0, int *x1) {
    const int yr = y - FH_ARROW_BOX_Y, Y = yr >> 1, Yn = yr & 1 ? Y + 1 : Y - 1;
    const int16_t *ea = a->ext2[Y + 1], *eb = a->ext2[Yn + 1];
    const int lo = ea[0] < eb[0] ? ea[0] : eb[0], hi = ea[1] > eb[1] ? ea[1] : eb[1];
    if (lo >= hi) return 0;
    int xa = FH_ARROW_BOX_X + 2 * lo - 1, xb = FH_ARROW_BOX_X + 2 * hi + 1;
    if (xa < g.x0) xa = g.x0;
    if (xb > g.x1) xb = g.x1;
    if (xa >= xb) return 0;
    const int Xa = ((xa - FH_ARROW_BOX_X) >> 1) - 1, Xb = ((xb - 1 - FH_ARROW_BOX_X) >> 1) + 2;
    const uint8_t *A = a->halo2 + H2IX(0, Y), *B = a->halo2 + H2IX(0, Yn);
    uint16_t v[HW2 + 2];
    uint16_t *vv = v + 1;
    for (int X = Xa; X < Xb; X++) vv[X] = (uint16_t)(3 * A[X] + B[X]);
    for (int X = Xa + 1; X < Xb - 1; X++) {
        out[2 * X + 2] = (uint8_t)((3 * vv[X] + vv[X - 1] + 8) >> 4);
        out[2 * X + 3] = (uint8_t)((3 * vv[X] + vv[X + 1] + 8) >> 4);
    }
    *x0 = xa;
    *x1 = xb;
    return 1;
}

/* Every layer is zero outside the columns its rows say were written; only those are cleared. */
static void clear_layers(fh_arrow *a) {
    for (int y = 0; y < FH_ARROW_BOX_H / 2 + 2; y++) {
        int16_t *e = a->ext2[y];
        if (e[0] < e[1]) memset(a->halo2 + y * HW2 + e[0] + 1, 0, (size_t)(e[1] - e[0]));
        e[0] = INT16_MAX; e[1] = INT16_MIN;
    }
    uint8_t *L[3] = { a->face, a->rim, a->core };
    for (int l = 0; l < 3; l++)
        for (int y = 0; y < FH_ARROW_BOX_H; y++) {
            int16_t *e = a->ext[l][y];
            if (e[0] < e[1]) memset(L[l] + y * LW + (e[0] - FH_ARROW_BOX_X), 0, (size_t)(e[1] - e[0]));
            e[0] = INT16_MAX; e[1] = INT16_MIN;
        }
}

static uint32_t argb(float a, float r, float g, float b) {
    int A = (int)(clampf(a, 0, 1) * 255 + 0.5f), R = (int)clampf(r, 0, 255), G = (int)clampf(g, 0, 255),
        B = (int)clampf(b, 0, 255);
    return (uint32_t)A << 24 | (uint32_t)R << 16 | (uint32_t)G << 8 | (uint32_t)B;
}
static uint32_t rgb_of(const float c[3]) { return argb(0, c[0], c[1], c[2]) & 0xffffffu; }

enum { L_FACE, L_RIM, L_CORE };

/* a layer's written columns of one row onto the canvas */
static void blend_layer(fh_canvas *c, const fh_arrow *a, const uint8_t *L, int l, reg g, int y, uint32_t rgb, int al) {
    const int16_t *e = a->ext[l][y - FH_ARROW_BOX_Y];
    const int x0 = e[0] > g.x0 ? e[0] : g.x0, x1 = e[1] < g.x1 ? e[1] : g.x1;
    if (al > 0 && x0 < x1) fh_blend_row_a8(c->px + fh_cv_at(c, x0, y), L + LIX(x0, y), x1 - x0, rgb, al);
}

static void drawn(fh_arrow *a, fh_canvas *c, reg g) {
    fh_cv_mark(c, g.x0, g.y0, g.x1 - g.x0, g.y1 - g.y0);
    tg_ui_box *d = &a->drawn;
    if (d->w <= 0) { *d = (tg_ui_box){ (int16_t)g.x0, (int16_t)g.y0, (int16_t)(g.x1 - g.x0), (int16_t)(g.y1 - g.y0) }; return; }
    const int x0 = d->x < g.x0 ? d->x : g.x0, y0 = d->y < g.y0 ? d->y : g.y0;
    const int x1 = d->x + d->w > g.x1 ? d->x + d->w : g.x1, y1 = d->y + d->h > g.y1 ? d->y + d->h : g.y1;
    *d = (tg_ui_box){ (int16_t)x0, (int16_t)y0, (int16_t)(x1 - x0), (int16_t)(y1 - y0) };
}

static void row_tiles(fh_arrow *a, int y, int x0, int x1) {
    if (x1 > x0) fh_dirty_add(&a->tiles, x0, y, x1 - x0, 1);
}

static int alpha8(float a) { return (int)(clampf(a, 0, 1) * 255 + 0.5f); }

static int region(const fh_canvas *c, float (*xy)[2], int n, float pad, reg *g) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; i++) {
        x0 = fminf(x0, xy[i][0]); x1 = fmaxf(x1, xy[i][0]);
        y0 = fminf(y0, xy[i][1]); y1 = fmaxf(y1, xy[i][1]);
    }
    g->x0 = (int)floorf(x0 - pad); g->y0 = (int)floorf(y0 - pad);
    g->x1 = (int)ceilf(x1 + pad); g->y1 = (int)ceilf(y1 + pad);
    int bx0 = FH_ARROW_BOX_X, by0 = FH_ARROW_BOX_Y, bx1 = bx0 + FH_ARROW_BOX_W, by1 = by0 + FH_ARROW_BOX_H;
    if (bx0 < c->cx0) bx0 = c->cx0;
    if (by0 < c->cy0) by0 = c->cy0;
    if (bx1 > c->cx1) bx1 = c->cx1;
    if (by1 > c->cy1) by1 = c->cy1;
    if (g->x0 < bx0) g->x0 = bx0;
    if (g->y0 < by0) g->y0 = by0;
    if (g->x1 > bx1) g->x1 = bx1;
    if (g->y1 > by1) g->y1 = by1;
    return g->x1 > g->x0 && g->y1 > g->y0;
}

static void draw_flat(fh_arrow *a, fh_canvas *c, const fh_arrow_in *in) {
    float xy[NV][2];
    reg g;
    project_flat(in, xy);
    if (!region(c, xy, NV, 8, &g)) return;
    clear_layers(a);
    int filled = in->conf >= LOW_CONF;
    if (filled) {
        for (int t = 0; t < 5; t++) fill_tri(a->face, a->ext[L_FACE], g, xy[CAP_TRIS[t][0]], xy[CAP_TRIS[t][1]], xy[CAP_TRIS[t][2]], 1);
        float al = in->fade * 0.55f * (0.4f + 0.5f * in->conf / 100);
        uint32_t col = argb(al, in->colour[0][0], in->colour[0][1], in->colour[0][2]);
        for (int y = g.y0; y < g.y1; y++) {
            const int16_t *e = a->ext[L_FACE][y - FH_ARROW_BOX_Y];
            for (int x = e[0]; x < e[1]; x++)
                if (a->face[LIX(x, y)]) fh_blend_px_in(c, x, y, col);
        }
    }
    for (int i = 0; i < NV; i++) {
        const float *p0 = xy[i], *p1 = xy[(i + 1) % NV];
        if (filled) stroke(a->rim, a->ext[L_RIM], g, p0, p1, ST_LINE, 11, 0.14f, 0, NULL, 0);
        stroke(a->rim, a->ext[L_RIM], g, p0, p1, ST_LINE, 3, 1, !filled, NULL, 0);
    }
    for (int y = g.y0; y < g.y1; y++) {
        blend_layer(c, a, a->rim, L_RIM, g, y, rgb_of(in->colour[1]), alpha8(in->fade));
        const int16_t *r = a->ext[L_RIM][y - FH_ARROW_BOX_Y], *f = a->ext[L_FACE][y - FH_ARROW_BOX_Y];
        row_tiles(a, y, f[0] < r[0] ? f[0] : r[0], f[1] > r[1] ? f[1] : r[1]);
    }
    drawn(a, c, g);
}

void fh_arrow_draw(fh_arrow *a, fh_canvas *c, const fh_arrow_in *in) {
    if (in->fade <= 0.004f) return;
    build_luts();
    if (in->style == FH_ARROW_FLAT_RING) { draw_flat(a, c, in); return; }
    proj p;
    project_fit(in, &p);
    if (!p.nvis) return;
    float vis[FH_ARROW_VERTS][2];
    int nv = 0, used[FH_ARROW_VERTS] = { 0 };
    for (int o = 0; o < p.nvis; o++) {
        int v[NV], m = face_verts(p.order[o], v);
        for (int i = 0; i < m; i++)
            if (!used[v[i]]) { used[v[i]] = 1; vis[nv][0] = p.xy[v[i]][0]; vis[nv][1] = p.xy[v[i]][1]; nv++; }
    }
    int solid = in->style == FH_ARROW_SOLID;
    reg g;
    if (!region(c, vis, nv, solid && in->halo && FH_ARROW_HALO_PX > 0 ? FH_ARROW_HALO_PX + 2 : 4, &g)) return;
    clear_layers(a);
    float by0 = 1e9f, by1 = -1e9f;
    for (int i = 0; i < nv; i++) { by0 = fminf(by0, vis[i][1]); by1 = fmaxf(by1, vis[i][1]); }

    for (int o = 0; o < p.nvis; o++) {
        int k = p.order[o];
        if (k < 2) {
            for (int t = 0; t < 5; t++)
                fill_tri(a->face, a->ext[L_FACE], g, p.xy[CAP_TRIS[t][0] + k * NV], p.xy[CAP_TRIS[t][1] + k * NV],
                         p.xy[CAP_TRIS[t][2] + k * NV], (uint8_t)(o + 1));
        } else {
            int v[NV];
            face_verts(k, v);
            fill_tri(a->face, a->ext[L_FACE], g, p.xy[v[0]], p.xy[v[1]], p.xy[v[2]], (uint8_t)(o + 1));
            fill_tri(a->face, a->ext[L_FACE], g, p.xy[v[0]], p.xy[v[2]], p.xy[v[3]], (uint8_t)(o + 1));
        }
    }

    const int halo = solid && in->halo && FH_ARROW_HALO_PX > 0;
    if (halo) {
        /* silhouette edges: one adjacent face front facing, the other not */
        float hk = in->halo > 1 ? 2.f : 1.f;
        for (int i = 0; i < NV; i++) {
            int side = 2 + i, prev = 2 + (i + NV - 1) % NV, j = (i + 1) % NV;
            if (p.front[0] != p.front[side]) halo_half(a, g, p.xy[i], p.xy[j], hk);
            if (p.front[1] != p.front[side]) halo_half(a, g, p.xy[i + NV], p.xy[j + NV], hk);
            if (p.front[prev] != p.front[side]) halo_half(a, g, p.xy[i], p.xy[i + NV], hk);
        }
    }

    for (int o = 0; o < p.nvis; o++) {
        int v[NV], m = face_verts(p.order[o], v);
        for (int e = 0; e < m; e++) {
            const float *p0 = p.xy[v[e]], *p1 = p.xy[v[(e + 1) % m]];
            if (solid) {
                if (FH_ARROW_RIM_PASSES > 1) rim_core(a, g, p0, p1, o + 1);
                else stroke(a->rim, a->ext[L_RIM], g, p0, p1, ST_RIM, 3.2f, 1, 0, a->face, o + 1);
            } else {
                stroke(a->rim, a->ext[L_RIM], g, p0, p1, ST_LINE, 3.5f, 0.95f, in->style == FH_ARROW_DASHED, a->face, o + 1);
            }
        }
    }
    if (!solid) {
        for (int y = g.y0; y < g.y1; y++) {
            blend_layer(c, a, a->rim, L_RIM, g, y, rgb_of(in->colour[1]), alpha8(in->fade));
            const int16_t *r = a->ext[L_RIM][y - FH_ARROW_BOX_Y];
            row_tiles(a, y, r[0], r[1]);
        }
        drawn(a, c, g);
        return;
    }

    /* halo, body, rim and its white core in one pass, blended per pixel in that order */
    uint32_t cols[8][16];
    memset(cols, 0, sizeof cols);
    float al = in->fade * (0.4f + 0.5f * clampf(in->conf, 0, 100) / 100);
    for (int o = 0; o < p.nvis; o++)
        for (int s = 0; s < 8; s++) {
            float k = p.shade[p.order[o]] * (1.2f - 0.4f * (s + 0.5f) / 8);
            cols[s][o + 1] = argb(al, in->colour[0][0] * k, in->colour[0][1] * k, in->colour[0][2] * k);
        }
    float rc[3], ra = 0.55f + 0.45f * clampf(in->conf, 0, 100) / 100;
    for (int i = 0; i < 3; i++) rc[i] = in->colour[1][i] + (255 - in->colour[1][i]) * 0.25f;
    const int ha = halo ? alpha8(in->fade) : 0, rka = alpha8(in->fade * ra);
    const uint32_t hc = rgb_of(in->colour[1]), rcc = rgb_of(rc);
    float span = by1 - by0 > 1 ? by1 - by0 : 1;
    uint8_t hrow[LW + 4];
    for (int y = g.y0; y < g.y1; y++) {
        int hx0, hx1, lo = INT32_MAX, hi = INT32_MIN;
        if (ha > 0 && halo_row(a, g, y, hrow, &hx0, &hx1)) {
            fh_blend_row_a8(c->px + fh_cv_at(c, hx0, y), hrow + (hx0 - FH_ARROW_BOX_X + 2), hx1 - hx0, hc, ha);
            lo = hx0; hi = hx1;
        }
        const int s = (int)clampf((y + 0.5f - by0) / span * 8, 0, 7);
        const int16_t *e = a->ext[L_FACE][y - FH_ARROW_BOX_Y];
        const uint8_t *F = a->face + LIX(0, y);
        if (e[0] < e[1]) {
            fh_blend_row_ids(c->px + fh_cv_at(c, e[0], y), F + e[0], e[1] - e[0], cols[s]);
            if (e[0] < lo) lo = e[0];
            if (e[1] > hi) hi = e[1];
        }
        blend_layer(c, a, a->rim, L_RIM, g, y, rcc, rka);
        blend_layer(c, a, a->core, L_CORE, g, y, 0xffffffu, rka);
        for (int l = L_RIM; l <= L_CORE; l++) {
            const int16_t *r = a->ext[l][y - FH_ARROW_BOX_Y];
            if (r[0] < r[1]) {
                if (r[0] < lo) lo = r[0];
                if (r[1] > hi) hi = r[1];
            }
        }
        row_tiles(a, y, lo, hi);
    }
    drawn(a, c, g);
}
