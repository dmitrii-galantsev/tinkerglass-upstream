// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_map.h"
#include <math.h>
#include <string.h>

#define DEG ((float)(M_PI / 180))
#define HEAT_LMIN 0.47712125f                       /* log10(3): the heat cells span 3 m to 3 km */
#define HEAT_SPAN 3.0f
#define RING_SPAN_DB 14.0f
#define HARMONIC_MIN 12
#define HALF (FH_MAP_BOX / 2)

static const float RAMP[5][4] = {
    { 0.0f, 5, 10, 44 }, { 0.25f, 10, 58, 176 }, { 0.5f, 22, 224, 255 }, { 0.78f, 255, 225, 72 }, { 1.0f, 255, 255, 255 },
};
static float ramp_lut[256][3];

static float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }
static float wrap360(float a) {
    if (a >= 360) a -= 360;
    if (a < 0) a += 360;
    return a >= 0 && a < 360 ? a : (a = fmodf(a, 360)) < 0 ? a + 360 : a;
}
static float wrap180(float a) { return wrap360(a + 180) - 180; }

static uint32_t argb(float a, float r, float g, float b) {
    int A = (int)(clampf(a, 0, 1) * 255 + 0.5f);
    return (uint32_t)A << 24 | (uint32_t)clampf(r, 0, 255) << 16 | (uint32_t)clampf(g, 0, 255) << 8 |
           (uint32_t)clampf(b, 0, 255);
}

static void build_ramp(void) {
    for (int i = 0; i < 256; i++) {
        float v = i / 255.f;
        int s = 1;
        while (s < 4 && v > RAMP[s][0]) s++;
        float t = (v - RAMP[s - 1][0]) / (RAMP[s][0] - RAMP[s - 1][0]);
        for (int c = 0; c < 3; c++) ramp_lut[i][c] = RAMP[s - 1][c + 1] + (RAMP[s][c + 1] - RAMP[s - 1][c + 1]) * t;
    }
}

static float radius_of(float d, float k) {
    float t = clampf(log10f(d / 3) / 3, 0, 1);
    return k * (20 + 106 * t);
}

typedef struct { float r, g, b, a; } pm;              /* premultiplied */

static void over(pm *p, float r, float g, float b, float a) {
    if (a <= 0) return;
    p->r = r * a + p->r * (1 - a);
    p->g = g * a + p->g * (1 - a);
    p->b = b * a + p->b * (1 - a);
    p->a = a + p->a * (1 - a);
}

/* over(p, rgb, a) as p * m + c, after p * m0 + c0 */
static void aff_over(float *m0, float c0[4], float r, float g, float b, float a) {
    if (a <= 0) return;
    const float k = 1 - a;
    c0[0] = r * a + c0[0] * k; c0[1] = g * a + c0[1] * k; c0[2] = b * a + c0[2] * k; c0[3] = a + c0[3] * k;
    *m0 *= k;
}

static void build_rt(fh_map *m) {
    const float k = m->k, R = 140 * k, Rd = R - 10 * k;
    const float rings[3] = { radius_of(10, k), radius_of(100, k), radius_of(1000, k) };
    for (int i = 0; i < FH_MAP_RMAX; i++) {
        fh_map_r *e = &m->rt[i];
        memset(e, 0, sizeof *e);
        const float r = i / 64.f;
        e->r = r;
        e->m1 = e->m2 = 1;
        if (r <= Rd) {
            e->zone = 0;
            const float da = r > Rd - 1.5f * k ? 0.31f : 0.62f;
            e->base[0] = 7 * da; e->base[1] = 13 * da; e->base[2] = 24 * da; e->base[3] = da;
            const float sv = (r / k - 20) / 106, jf = sv * FH_MAP_CELLS - 0.5f;
            if (sv >= 0 && sv <= 1 && jf > -1 && jf < FH_MAP_CELLS) {
                e->heat_ok = 1;
                e->j0 = (int16_t)floorf(jf);
                e->fj = jf - e->j0;
            }
            if (r < Rd - 1)
                for (int n = 0; n < 3; n++) {
                    const float w = n == 1 ? 2 : 1.5f, cov = clampf(w / 2 + 0.5f - fabsf(r - rings[n]), 0, 1);
                    if (cov > 0) aff_over(&e->m1, e->c1, 170, 225, 255, cov * (n == 1 ? 0.34f : 0.2f));
                }
        } else e->zone = r > Rd + 2 * k ? 2 : 1;
        if (r > R - 0.5f) e->m2 = clampf(R + 0.5f - r, 0, 1);
        const float cr = clampf(1 - fabsf(r - R), 0, 1) * 0.55f, cd = clampf(1 - fabsf(r - Rd), 0, 1) * 0.25f;
        if (cr > 0) aff_over(&e->m2, e->c2, 150, 215, 255, cr);
        if (cd > 0) aff_over(&e->m2, e->c2, 150, 215, 255, cd);
    }
}

static void clear_holds(fh_map *m) {
    memset(m->heat_hold, 0, sizeof m->heat_hold);
    for (int b = 0; b < FH_MAP_BINS; b++) m->ring_hold[b] = -1;
    m->peak_cell = -1;
    m->peak_level = -1e9f;
}

void fh_map_init(fh_map *m, float k) {
    memset(m, 0, sizeof *m);
    build_ramp();
    if (!(k > 0.5f)) k = 0.5f;
    if (k > 1) k = 1;
    m->k = k;
    m->cx = (int)lroundf(1740 - 140 * k);
    m->cy = (int)lroundf(970 - 140 * k);
    float R = 140 * k;
    for (int py = 0; py < FH_MAP_BOX; py++)
        for (int px = 0; px < FH_MAP_BOX; px++) {
            float dx = px + 0.5f - HALF, dy = py + 0.5f - HALF, r = sqrtf(dx * dx + dy * dy);
            int i = py * FH_MAP_BOX + px;
            float th = atan2f(dx, -dy) / (2 * (float)M_PI);
            if (th < 0) th += 1;
            m->ang[i] = (uint16_t)((int)(th * 65536) & 0xffff);
            m->cell[i] = r > R + 0.5f ? 0xffff : (uint16_t)(r * 64);
        }
    build_rt(m);
    clear_holds(m);
    m->zero_last = NAN;
    m->last_state = -1;
}

void fh_map_box(const fh_map *m, int *x, int *y, int *w, int *h) {
    *x = m->cx - HALF; *y = m->cy - HALF; *w = FH_MAP_BOX; *h = FH_MAP_BOX;
}

static int shows_heat(int st) {
    return st == FH_ST_FIX || st == FH_ST_BEHIND || st == FH_ST_NEAR || st == FH_ST_STALE || st == FH_ST_LOST;
}

static void update(fh_map *m, const fh_hud_in *in, float zero_deg, int peak_hold_s, double t_s) {
    float dt = m->t_last > 0 ? clampf((float)(t_s - m->t_last), 0, 1) : 0;
    m->t_last = t_s;
    if (zero_deg != m->zero_last) { clear_holds(m); m->zero_last = zero_deg; }
    if (in->state == FH_ST_LOST) {
        if (m->last_state != FH_ST_LOST) m->t_lost = t_s;
        m->last_state = FH_ST_LOST;
        return;
    }
    m->last_state = in->state;
    m->lost_conf = in->conf;
    float decay = peak_hold_s > 0 ? expf(-dt / peak_hold_s) : 0;

    float mx = -1e9f;
    for (int b = 0; b < FH_MAP_BINS; b++) if (in->ring_seen[b] && in->ring_db[b] > mx) mx = in->ring_db[b];
    for (int b = 0; b < FH_MAP_BINS; b++) {
        float *h = &m->ring_hold[b];
        if (!in->ring_seen[b]) { if (*h >= 0) *h *= decay; continue; }
        float v = clampf(1 - (mx - in->ring_db[b]) / RING_SPAN_DB, 0, 1);
        *h = *h >= 0 && *h * decay > v ? *h * decay : v;
    }

    if (!shows_heat(in->state) || !in->has_cal) return;
    float pdf[FH_MAP_CELLS], x0, sx;
    if (in->dist_m > 0 && in->dist_f > 0 && in->dist_f <= 3) {
        x0 = log10f(in->dist_m);
        sx = fmaxf(log10f(in->dist_f), 0.06f);
    } else {
        x0 = HEAT_LMIN + HEAT_SPAN / 2;
        sx = 0.7f;
    }
    for (int j = 0; j < FH_MAP_CELLS; j++) {
        float x = HEAT_LMIN + (j + 0.5f) / FH_MAP_CELLS * HEAT_SPAN, z = (x - x0) / sx;
        pdf[j] = expf(-0.5f * z * z);
    }
    float now[FH_MAP_BINS * FH_MAP_CELLS], top = 0;
    for (int b = 0; b < FH_MAP_BINS; b++)
        for (int j = 0; j < FH_MAP_CELLS; j++) {
            float v = clampf(in->heat_az[b], 0, 1) * pdf[j];
            now[b * FH_MAP_CELLS + j] = v;
            if (v > top) top = v;
        }
    int best = -1;
    float bv = 0;
    for (int i = 0; i < FH_MAP_BINS * FH_MAP_CELLS; i++) {
        float v = top > 0 ? now[i] / top : 0, h = m->heat_hold[i] * decay;
        m->heat_hold[i] = h > v ? h : v;
        if (v > bv) { bv = v; best = i; }
    }
    if (in->level_db > m->peak_level - 0.5f && bv > 0.5f) {
        m->peak_cell = best;
        if (in->level_db > m->peak_level) m->peak_level = in->level_db;
    }
}

static int harmonic(const fh_map *m, float *az) {
    float c = 0, s = 0;
    int n = 0;
    for (int b = 0; b < FH_MAP_BINS; b++) {
        float v = m->ring_hold[b];
        if (v < 0) continue;
        c += v * cosf(b * 5 * DEG);
        s += v * sinf(b * 5 * DEG);
        n++;
    }
    if (n < HARMONIC_MIN || (c == 0 && s == 0)) return 0;
    *az = atan2f(s, c) / DEG;
    return 1;
}

static void desat(float *r, float *g, float *b, float k) {
    float l = 0.3f * *r + 0.59f * *g + 0.11f * *b;
    *r += (l * 0.8f - *r) * k; *g += (l * 0.85f - *g) * k; *b += (l * 0.9f - *b) * k;
}

static void tri(fh_canvas *c, float cx, float cy, float psi_deg, const float (*p)[2], uint32_t col) {
    float cs = cosf(psi_deg * DEG), sn = sinf(psi_deg * DEG);
    int q[6];
    for (int i = 0; i < 3; i++) {
        q[2 * i] = (int)lroundf((cx + p[i][0] * cs - p[i][1] * sn) * FH_Q4);
        q[2 * i + 1] = (int)lroundf((cy + p[i][0] * sn + p[i][1] * cs) * FH_Q4);
    }
    fh_fill_tri(c, q[0], q[1], q[2], q[3], q[4], q[5], col);
}

static void seg(fh_canvas *c, float cx, float cy, float psi_deg, const float *a, const float *b, float w, uint32_t col) {
    float cs = cosf(psi_deg * DEG), sn = sinf(psi_deg * DEG);
    fh_line_aa(c, (int)lroundf((cx + a[0] * cs - a[1] * sn) * FH_Q4), (int)lroundf((cy + a[0] * sn + a[1] * cs) * FH_Q4),
               (int)lroundf((cx + b[0] * cs - b[1] * sn) * FH_Q4), (int)lroundf((cy + b[0] * sn + b[1] * cs) * FH_Q4),
               (int)lroundf(w * FH_Q4), col);
}

static void rim_tick(fh_canvas *c, float cx, float cy, float r, float psi, int solid, uint32_t col, float k) {
    const float p[3][2] = { { 0, -r - 5 * k }, { 7 * k, -r + 7 * k }, { -7 * k, -r + 7 * k } };
    if (solid) {
        tri(c, cx, cy, psi, p, col);
        for (int i = 0; i < 3; i++) seg(c, cx, cy, psi, p[i], p[(i + 1) % 3], 1.2f * k, 0xe6030810u);
    } else {
        for (int i = 0; i < 3; i++) seg(c, cx, cy, psi, p[i], p[(i + 1) % 3], 2 * k, col);
    }
}

void fh_map_draw(fh_map *m, fh_canvas *c, const fh_hud_in *in, float yaw_deg, float zero_deg, int north_up,
                 int peak_hold_s, double t_s) {
    update(m, in, zero_deg, peak_hold_s, t_s);
    const int sx0 = c->cx0, sy0 = c->cy0, sx1 = c->cx1, sy1 = c->cy1;
    {
        int x0 = m->cx - HALF, y0 = m->cy - HALF, x1 = x0 + FH_MAP_BOX, y1 = y0 + FH_MAP_BOX;
        c->cx0 = x0 > sx0 ? x0 : sx0; c->cy0 = y0 > sy0 ? y0 : sy0;
        c->cx1 = x1 < sx1 ? x1 : sx1; c->cy1 = y1 < sy1 ? y1 : sy1;
        if (c->cx1 <= c->cx0 || c->cy1 <= c->cy0) { c->cx0 = sx0; c->cy0 = sy0; c->cx1 = sx1; c->cy1 = sy1; return; }
    }
    const float k = m->k, R = 140 * k, Rd = R - 10 * k;
    const int st = in->state, lost = st == FH_ST_LOST, search = st == FH_ST_SEARCH;
    const int heat = shows_heat(st) && in->has_cal;
    const float rot = north_up == FH_MAP_NORTH_UP ? zero_deg : yaw_deg, head_psi = yaw_deg - rot;
    const float tau = peak_hold_s > 0 ? (float)peak_hold_s : 30;
    const float g = lost ? clampf((float)(t_s - m->t_lost) / tau, 0, 1) : 0;
    const float conf = lost ? m->lost_conf : in->conf, a_conf = 0.3f + 0.65f * clampf(conf, 0, 100) / 100;
    const float ring_alpha = search ? 0.2f : 0.95f;
    const float rings[3] = { radius_of(10, k), radius_of(100, k), radius_of(1000, k) };
    (void)R;
    const float sweep = search ? wrap360((float)fmod(t_s * 1.6, 2 * M_PI) / DEG + 90) : 0;

    int bx = m->cx - HALF, by = m->cy - HALF;
    int x0 = bx > c->cx0 ? bx : c->cx0, y0 = by > c->cy0 ? by : c->cy0;
    int x1 = bx + FH_MAP_BOX < c->cx1 ? bx + FH_MAP_BOX : c->cx1, y1 = by + FH_MAP_BOX < c->cy1 ? by + FH_MAP_BOX : c->cy1;
    const float *H = m->heat_hold;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const int i = (y - by) * FH_MAP_BOX + (x - bx);
            if (m->cell[i] == 0xffff) continue;
            const fh_map_r *e = &m->rt[m->cell[i]];
            const float r = e->r, th = m->ang[i] * (360.f / 65536);
            pm p = { 0, 0, 0, 0 };
            if (e->zone == 0) {
                p.r = e->base[0]; p.g = e->base[1]; p.b = e->base[2]; p.a = e->base[3];
                if (heat && e->heat_ok) {
                    const float bf = wrap360(th + rot) / 5;
                    const int b0 = (int)bf % FH_MAP_BINS, b1 = (b0 + 1) % FH_MAP_BINS;
                    const float fb = bf - floorf(bf), fj = e->fj;
                    const int j0 = e->j0, ja = j0 < 0 ? 0 : j0, jb = j0 + 1 > FH_MAP_CELLS - 1 ? FH_MAP_CELLS - 1 : j0 + 1;
                    const float hv = (H[b0 * FH_MAP_CELLS + ja] * (1 - fj) + H[b0 * FH_MAP_CELLS + jb] * fj) * (1 - fb) +
                                     (H[b1 * FH_MAP_CELLS + ja] * (1 - fj) + H[b1 * FH_MAP_CELLS + jb] * fj) * fb;
                    if (hv > 0.02f) {
                        const float *rc = ramp_lut[(int)(clampf(hv, 0, 1) * 255)];
                        float tr = rc[0], tg = rc[1], tb = rc[2], a = fminf(1, hv * 1.5f) * a_conf;
                        if (g > 0) { desat(&tr, &tg, &tb, g); a *= 1 - 0.55f * g; }
                        over(&p, tr, tg, tb, a);
                    }
                }
                if (r < Rd - 1) {
                    p.r = p.r * e->m1 + e->c1[0]; p.g = p.g * e->m1 + e->c1[1];
                    p.b = p.b * e->m1 + e->c1[2]; p.a = p.a * e->m1 + e->c1[3];
                    const float ad = fabsf(wrap180(th - head_psi));
                    if (ad < 22) over(&p, 150, 235, 255, 0.30f - 0.24f * r / Rd);
                    float cov = clampf(1.25f - r * fabsf(ad - 22) * DEG, 0, 1);
                    if (cov > 0) over(&p, 190, 245, 255, 0.45f * cov);
                    if (search) {
                        float behind = wrap360(sweep - th);
                        if (behind < 81) over(&p, 80, 210, 255, 0.2f * (1 - floorf(behind / 4.5f) / 18));
                        cov = clampf(1.5f - r * fminf(behind, 360 - behind) * DEG, 0, 1);
                        if (cov > 0) over(&p, 140, 235, 255, 0.75f * cov);
                    }
                }
            } else if (e->zone == 2) {
                const float bf = wrap360(th + rot) / 5;
                const int b0 = (int)bf % FH_MAP_BINS, b1 = (b0 + 1) % FH_MAP_BINS;
                const float fb = bf - floorf(bf);
                float v0 = m->ring_hold[b0], v1 = m->ring_hold[b1], v = -1;
                if (v0 >= 0 && v1 >= 0) v = v0 * (1 - fb) + v1 * fb;
                else if (v0 >= 0 && fb < 0.5f) v = v0;
                else if (v1 >= 0 && fb >= 0.5f) v = v1;
                if (v >= 0) {
                    const float *rc = ramp_lut[(int)(clampf(0.08f + 0.92f * v, 0, 1) * 255)];
                    float tr = rc[0], tg = rc[1], tb = rc[2], a = ring_alpha;
                    if (g > 0) { desat(&tr, &tg, &tb, g); a *= 1 - 0.5f * g; }
                    over(&p, tr, tg, tb, a);
                } else {
                    over(&p, 70, 84, 102, 0.28f);
                }
            }
            p.r = p.r * e->m2 + e->c2[0]; p.g = p.g * e->m2 + e->c2[1];
            p.b = p.b * e->m2 + e->c2[2]; p.a = p.a * e->m2 + e->c2[3];
            if (p.a > 0.002f) fh_blend_px_in(c, x, y, argb(p.a, p.r / p.a, p.g / p.a, p.b / p.a));
        }
    fh_cv_mark(c, bx, by, FH_MAP_BOX, FH_MAP_BOX);

    const float cx = (float)m->cx, cy = (float)m->cy;
    if (m->ui) {
        static const char *lab[3] = { "10", "100", "1k" };
        int lh = tg_ui_line_height(m->ui, TG_FONT_SMALL);
        for (int n = 0; n < 3; n++) {
            float a = 160 * DEG;
            int w = tg_ui_text_width(m->ui, TG_FONT_SMALL, lab[n]);
            int tx = (int)lroundf(cx + sinf(a) * rings[n]) - w / 2, ty = (int)lroundf(cy - cosf(a) * rings[n]) - lh / 2;
            if (tx < c->cx0 || ty < c->cy0 || tx + w > c->cx1 || ty + lh > c->cy1) continue;
            tg_ui_text(m->ui, TG_FONT_SMALL, tx, ty, lab[n], argb(0.72f, 205, 235, 255));
            fh_cv_mark(c, tx, ty, w, lh);
        }
    }

    {
        const float a[3][2] = { { 0, -11 * k }, { 8 * k, 8 * k }, { 0, 4 * k } };
        const float b[3][2] = { { 0, -11 * k }, { 0, 4 * k }, { -8 * k, 8 * k } };
        uint32_t col = argb(0.95f, 53, 255, 147);
        tri(c, cx, cy, head_psi, a, col);
        tri(c, cx, cy, head_psi, b, col);
    }
    if (north_up != FH_MAP_NORTH_UP) rim_tick(c, cx, cy, Rd + 5 * k, -rot, 0, argb(0.95f, 235, 245, 255), k);
    float hz;
    if (!search && harmonic(m, &hz)) rim_tick(c, cx, cy, Rd + 5 * k, hz - rot, 1, argb(1, 255, 163, 26), k);

    if (heat && m->peak_cell >= 0) {
        int b = m->peak_cell / FH_MAP_CELLS, j = m->peak_cell % FH_MAP_CELLS;
        float x = (j + 0.5f) / FH_MAP_CELLS * HEAT_SPAN + HEAT_LMIN, r = radius_of(powf(10, x), k);
        float a = (b * 5 - rot) * DEG;
        if (r < Rd) fh_fill_disc(c, (int)lroundf(cx + sinf(a) * r), (int)lroundf(cy - cosf(a) * r), (int)lroundf(4.5f * k),
                                 argb(0.95f, 255, 255, 255));
    }

    if (heat) {
        float az = atan2f(in->fix_u[1], in->fix_u[0]) / DEG, rel = wrap180(az - yaw_deg);
        int honest = in->dist_m > 0 && in->dist_f > 0 && in->dist_f <= 3;
        float r = honest ? fminf(Rd - 12 * k, radius_of(in->dist_m, k)) : Rd - 3 * k;
        float a = (az - rot) * DEG, px = cx + sinf(a) * r, py = cy - cosf(a) * r;
        float col[3] = { 52, 229, 255 }, al = 1;
        if (lost) { col[0] = 140; col[1] = 152; col[2] = 168; al = 0.5f; }
        else if (st == FH_ST_BEHIND) { col[0] = 255; col[1] = 163; col[2] = 26; }
        else if (fabsf(rel) < 5 && in->conf > 50) { col[0] = 53; col[1] = 255; col[2] = 147; }
        float pulse = 0.5f + 0.5f * sinf((float)t_s * 4);
        int ix = (int)lroundf(px), iy = (int)lroundf(py), ro = (int)lroundf((13 + 3 * pulse) * k);
        fh_ring(c, ix, iy, ro - (int)lroundf(1.5f * k), ro + (int)lroundf(1.5f * k),
                argb(al * (0.5f + 0.5f * pulse), col[0], col[1], col[2]));
        fh_fill_disc(c, ix, iy, (int)lroundf(9 * k), argb(al * 0.9f, 255, 255, 255));
        fh_fill_disc(c, ix, iy, (int)lroundf(7 * k), argb(al, col[0] + (20 - col[0]) * 0.35f,
                                                         col[1] + (70 - col[1]) * 0.35f, col[2] + (220 - col[2]) * 0.35f));
    }

    if (search) {
        int s = (int)lroundf(40 * k);
        fh_fill_disc(c, (int)cx, (int)cy, s, argb(0.7f, 5, 12, 22));
        uint32_t ic = argb(0.95f, 150, 215, 240);
        int rr = (int)lroundf(12 * k);
        fh_ring(c, (int)cx - (int)(4 * k), (int)cy - (int)(4 * k), rr - 2, rr + 1, ic);
        fh_line_aa(c, (int)lroundf((cx + 5 * k) * FH_Q4), (int)lroundf((cy + 5 * k) * FH_Q4),
                   (int)lroundf((cx + 16 * k) * FH_Q4), (int)lroundf((cy + 16 * k) * FH_Q4), (int)lroundf(4 * k * FH_Q4), ic);
    }
    c->cx0 = sx0; c->cy0 = sy0; c->cx1 = sx1; c->cy1 = sy1;
}
