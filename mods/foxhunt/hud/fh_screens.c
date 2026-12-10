// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_screens.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEG ((float)(M_PI / 180))
#define GAP_DEG 1.1f
#define RATE_MAX 90.0f
#define RATE_WARN 60.0f                 /* the engine drops looks taken faster than this */
#define BAND_EL 12.0f

static const int BANDS[3][2] = { { 70, 140 }, { 140, 250 }, { 250, 320 } };
static const int QUICK_BAND[2] = { 150, 310 };
static const float CAL_LO[3] = { 30, 80, 190 }, CAL_HI[3] = { 40, 215, 255 }, CAL_FULL[3] = { 150, 245, 255 };
static const float ANT_AZ[4] = { -45, 45, 135, -135 };
static const float ANT_COL[4][3] = { { 255, 95, 210 }, { 214, 255, 74 }, { 47, 230, 200 }, { 143, 125, 255 } };
static const float CYAN[3] = { 52, 229, 255 }, GREEN[3] = { 53, 255, 147 }, AMBER[3] = { 255, 163, 26 },
                   DIM[3] = { 127, 155, 176 }, TEXT[3] = { 232, 246, 255 }, RED[3] = { 255, 64, 86 };

static float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }
static float wrap180(float a) { a = fmodf(a + 180, 360); return (a < 0 ? a + 360 : a) - 180; }
static int iround(float x) { return (int)lroundf(x); }

const char *fh_state_word(const fh_hud_in *in) {
    if (in->src_state == FH_SRC_ST_NOFILE) return "No radio log";
    if (in->src_state == FH_SRC_ST_DENIED) return "Radio log not readable";
    if (in->src_state == FH_SRC_ST_NOCHAN) return "No channel";
    if (in->src_state == FH_SRC_ST_LATE) return "Radio log late";
    if (in->src_state == FH_SRC_ST_FULL) return "Radio log full";
    if (in->src_state == FH_SRC_ST_STOPPED) return "Radio log stopped";
    static const char *const w[FH_ST_COUNT] = { "Searching", "Turn", "Fix", "Behind", "Near", "Lost", "No calibration",
                                                "Stale", "Pick", "Learning antennas" };
    return in->state < FH_ST_COUNT ? w[in->state] : "Searching";
}

static uint32_t argb(float a, const float c[3]) {
    int A = (int)(clampf(a, 0, 1) * 255 + 0.5f);
    return (uint32_t)A << 24 | (uint32_t)clampf(c[0], 0, 255) << 16 | (uint32_t)clampf(c[1], 0, 255) << 8 |
           (uint32_t)clampf(c[2], 0, 255);
}

float fh_cal_el_to_r(float el) {
    if (el >= BAND_EL) return BANDS[0][0] + (90 - fminf(el, 90)) / (90 - BAND_EL) * (BANDS[0][1] - BANDS[0][0]);
    if (el >= -BAND_EL) return BANDS[1][0] + (BAND_EL - el) / (2 * BAND_EL) * (BANDS[1][1] - BANDS[1][0]);
    return BANDS[2][0] + (-BAND_EL - fmaxf(el, -90)) / (90 - BAND_EL) * (BANDS[2][1] - BANDS[2][0]);
}

const char *fh_src_fix(const fh_hud_in *in) {
    return in->src_state == FH_SRC_ST_FULL ? "Restart goggles" : in->src_state == FH_SRC_ST_STOPPED ? "Open Fox Hunt again" : NULL;
}

const char *fh_cal_grade_word(int grade) {
    static const char *const w[] = { "Failed", "Rough", "Usable", "Good" };
    return grade >= FH_CAL_ROUGH && grade <= FH_CAL_GOOD ? w[grade] : w[0];
}

const char *fh_cal_hint_text(int hint) {
    static const char *const w[] = { "", "No radio levels", "Turn the drone on", "Too far: go closer", "Too fast: slow down",
                                     "Keep your head level", "Too close: step back", "Too steep: step back" };
    return hint >= 0 && hint <= FH_CAL_HINT_STEEP ? w[hint] : "";
}

const char *fh_cal_why_word(int why) {
    static const char *const w[] = { "Not saved", "No radio", "No signal", "Too far", "Too fast", "Turn more", "Wrong way", "Too close",
                                     "Unsteady" };
    return why >= 0 && why <= FH_CAL_WHY_UNSTEADY ? w[why] : w[0];
}

const char *fh_cal_why_fix(int why) {
    static const char *const w[] = { "Try again", "Leave Fox Hunt and open it again", "Turn the drone on", "Go closer", "Turn slower",
                                     "Go all the way round",
                                     "Face the drone before OK", "Step back to 5 m or more", "Stand in one spot, turn slower" };
    return why >= 0 && why <= FH_CAL_WHY_UNSTEADY ? w[why] : w[0];
}

/* The step in hand: 0 the drone, 1 face it and OK, 2.. the turns (Full: level, looking down, looking up). */
int fh_cal_step(const fh_hud_in *in) {
    if (in->cal.phase == FH_CAL_READY) return in->cal.hint == FH_CAL_HINT_SIGNAL || in->cal.hint == FH_CAL_HINT_RADIO ? 0 : 1;
    if (in->cal.phase == FH_CAL_TURN) return 2 + (in->cal.mode == FH_CAL_FULL ? in->cal.want : 0);
    return in->cal.verdict > 0 ? 9 : -1;
}

const char *fh_cal_now_text(const fh_hud_in *in) {
    static const char *const turn[] = { "Turn slowly, head level", "Look down a little, keep turning", "Look up a little, keep turning" };
    if (in->cal.phase != FH_CAL_DONE && in->cal.hint == FH_CAL_HINT_RADIO && fh_src_fix(in)) return fh_state_word(in);
    if (in->cal.phase == FH_CAL_READY)
        return in->cal.hint == FH_CAL_HINT_SIGNAL || in->cal.hint == FH_CAL_HINT_RADIO ? fh_cal_hint_text(in->cal.hint) : "Face the drone, press OK";
    if (in->cal.phase == FH_CAL_TURN) {
        if (in->cal.hint != FH_CAL_HINT_NONE && in->cal.hint != FH_CAL_HINT_CLOSE) return fh_cal_hint_text(in->cal.hint);
        return in->cal.mode == FH_CAL_FULL ? turn[in->cal.want <= FH_CAL_WANT_UP ? in->cal.want : 0] : "Turn slowly in place";
    }
    return in->cal.verdict > 0 ? "Done" : fh_cal_why_word(in->cal.why);
}

/* The line under it: what comes next, or why the count stands still (a look is not taken without a signal, in a
 * fast turn, or in a Quick with the head tilted). */
void fh_cal_next_text(const fh_hud_in *in, char *next, int n) {
    const int ph = in->cal.phase, hint = in->cal.hint, pct = iround(in->cal.progress * 100);
    if (ph == FH_CAL_READY) {
        if (hint == FH_CAL_HINT_RADIO) snprintf(next, (size_t)n, "%s. Back leaves", fh_src_fix(in) ? fh_src_fix(in) : fh_cal_why_fix(FH_CAL_WHY_RADIO));
        else if (hint == FH_CAL_HINT_FAR || hint == FH_CAL_HINT_STEEP) snprintf(next, (size_t)n, "%s. Back leaves", fh_cal_hint_text(hint));
        else snprintf(next, (size_t)n, "Then turn slowly on the spot. Back leaves");
    } else if (ph == FH_CAL_TURN) {
        if (hint == FH_CAL_HINT_RADIO && fh_src_fix(in)) snprintf(next, (size_t)n, "%s. Back leaves", fh_src_fix(in));
        else if (hint == FH_CAL_HINT_CLOSE) snprintf(next, (size_t)n, "%s. Keep turning: %d%%", fh_cal_hint_text(hint), pct);
        else if (hint == FH_CAL_HINT_RADIO || hint == FH_CAL_HINT_SIGNAL || hint == FH_CAL_HINT_FAST || hint == FH_CAL_HINT_LEVEL)
            snprintf(next, (size_t)n, "Paused at %d%%", pct);
        else snprintf(next, (size_t)n, "Keep turning: %d%%. It ends by itself", pct);
    } else if (in->cal.verdict > 0) {
        if (in->cal.kept) snprintf(next, (size_t)n, "The saved Full is better and stays. OK hunts");
        else snprintf(next, (size_t)n, in->cal.mode == FH_CAL_FULL ? "Full, saved. OK hunts" : "Quick, saved. OK hunts. Full gives a better arrow");
    } else {
        const char *fix = in->cal.why == FH_CAL_WHY_RADIO && fh_src_fix(in) ? fh_src_fix(in) : fh_cal_why_fix(in->cal.why);
        snprintf(next, (size_t)n, "Not saved. %s. OK tries again, Back leaves", fix);
    }
}

/* an icon of hud/proto icons.js: segments in its 24 x 24 box */
static void icon_segs(fh_canvas *c, const float (*s)[4], int n, float x, float y, float size, float lw, uint32_t col) {
    float k = size / 24;
    for (int i = 0; i < n; i++)
        fh_line_aa(c, iround((x + s[i][0] * k) * FH_Q4), iround((y + s[i][1] * k) * FH_Q4),
                   iround((x + s[i][2] * k) * FH_Q4), iround((y + s[i][3] * k) * FH_Q4), iround(lw * k * FH_Q4), col);
}

static int ang(float deg) {
    float a = fmodf(deg, 360);
    if (a < 0) a += 360;
    return iround(a / 360 * FH_ANG_TURN);
}

static void arc_deg(fh_canvas *c, int cx, int cy, int r0, int r1, float a0, float a1, uint32_t col) {
    int b0 = ang(a0), b1 = ang(a1);
    if (b1 >= b0) fh_arc(c, cx, cy, r0, r1, b0, b1, col);
    else { fh_arc(c, cx, cy, r0, r1, b0, FH_ANG_TURN, col); fh_arc(c, cx, cy, r0, r1, 0, b1, col); }
}

static void text(fh_canvas *c, tg_ui *ui, int font, int x, int ymid, int align, const char *s, uint32_t col) {
    int w = tg_ui_text_width(ui, font, s), h = tg_ui_line_height(ui, font);
    if (align > 0) x -= w;
    else if (align == 0) x -= w / 2;
    int y = ymid - h / 2;
    if (x < c->cx0 || y < c->cy0 || x + w > c->cx1 || y + h > c->cy1) return;
    tg_ui_text(ui, font, x, y, s, col);
    fh_cv_mark(c, x, y, w, h);
}

static void plate(fh_canvas *c, tg_ui *ui, int x, int y, int w, int h, int r) {
    static const float P[3] = { 6, 14, 26 }, E[3] = { 80, 215, 255 };
    fh_fill_rrect(c, x, y, w, h, r, argb(0.74f, P));
    tg_ui_outline(ui, x, y, w, h, r, 2, argb(0.30f, E));
    fh_cv_mark(c, x, y, w, h);
}

typedef struct { float r, g, b, a; } pm;
static void over(pm *p, const float c[3], float a) {
    if (a <= 0) return;
    p->r = c[0] * a + p->r * (1 - a); p->g = c[1] * a + p->g * (1 - a); p->b = c[2] * a + p->b * (1 - a);
    p->a = a + p->a * (1 - a);
}

typedef struct { int16_t x, y; uint8_t cell; float d; } ring_edge;
typedef struct { int16_t y, x0, x1; uint8_t cell; } ring_span;
#define RING_CELLS (3 * FH_CAL_SECTORS)
typedef struct {
    ring_edge *edge;
    ring_span *span;
    uint32_t *col;                          /* each edge pixel as last drawn */
    int nedge, nspan, e0[RING_CELLS + 1], s0[RING_CELLS + 1];   /* both sorted by cell: a cell's range */
    float lvl[RING_CELLS];                  /* the fill each cell's edge pixels were drawn for; < 0: none */
    int R, rx0[2 * 330], rx1[2 * 330];      /* the ring's box and the columns the cells touch in each row of it */
    uint32_t *img, ibg;                     /* the cells drawn over ibg, in the box: what the canvas gets while they do not change */
    int iok;
    float ilvl[RING_CELLS];
} ring_geo;

static void geo_pixel(const int (*bands)[2], int nb, float dx, float dy, float r, int *cell, float *d) {
    int band = 0;
    while (band < nb - 1 && r >= bands[band][1]) band++;
    int s = (int)(360.f - fh_atan2_ang(iround(dx * 16), iround(dy * 16)) * (360.f / FH_ANG_TURN) + 7.5f) / 15 % FH_CAL_SECTORS;
    const float a = (-s * 15 - 7.5f + GAP_DEG) * DEG, b = (-s * 15 + 7.5f - GAP_DEG) * DEG;
    const float ex = sinf(a), ey = -cosf(a), fx = sinf(b), fy = -cosf(b);
    float da = ex * dy - ey * dx, db = dx * fy - dy * fx;
    float dr = fminf(r - (bands[band][0] + 2), (bands[band][1] - 2) - r);
    *d = fminf(fminf(da, db), dr);
    *cell = band * FH_CAL_SECTORS + s;
}

/* what the cells' geometry alone decides, found once per mode: the pixels near an edge (their coverage depends on the
 * distance d) and, per row, the runs of whole-cell interior that only take the cell's colour */
static const ring_geo *ring_geometry(int full_mode) {
    static ring_geo geo[2];
    ring_geo *g = &geo[full_mode];
    if (g->edge) return g;
    const int nb = full_mode ? 3 : 1;
    const int (*bands)[2] = full_mode ? BANDS : &QUICK_BAND;
    const int R = bands[nb - 1][1] + 1, R0 = bands[0][0] - 1;
    int ecap = 1 << 15, scap = 1 << 12;
    g->edge = malloc((size_t)ecap * sizeof *g->edge);
    g->span = malloc((size_t)scap * sizeof *g->span);
    for (int y = FH_CAL_CY - R; y < FH_CAL_CY + R; y++) {
        const float dy = y + 0.5f - FH_CAL_CY;
        int run_x0 = 0, run_cell = -1;
        for (int x = FH_CAL_CX - R; x <= FH_CAL_CX + R; x++) {
            int cell = -1;
            if (x < FH_CAL_CX + R) {
                const float dx = x + 0.5f - FH_CAL_CX, r2 = dx * dx + dy * dy;
                if (!(r2 < R0 * R0 || r2 > R * R)) {
                    float d;
                    int c;
                    geo_pixel(bands, nb, dx, dy, sqrtf(r2), &c, &d);
                    if (d >= 1.5f) cell = c;
                    else if (d >= -1.5f) {
                        if (g->nedge == ecap) g->edge = realloc(g->edge, (size_t)(ecap *= 2) * sizeof *g->edge);
                        g->edge[g->nedge++] = (ring_edge){ (int16_t)x, (int16_t)y, (uint8_t)c, d };
                    }
                }
            }
            if (cell != run_cell) {
                if (run_cell >= 0) {
                    if (g->nspan == scap) g->span = realloc(g->span, (size_t)(scap *= 2) * sizeof *g->span);
                    g->span[g->nspan++] = (ring_span){ (int16_t)y, (int16_t)run_x0, (int16_t)x, (uint8_t)run_cell };
                }
                run_x0 = x;
                run_cell = cell;
            }
        }
    }
    ring_edge *e2 = malloc((size_t)(g->nedge + 1) * sizeof *e2);
    ring_span *s2 = malloc((size_t)(g->nspan + 1) * sizeof *s2);
    for (int i = 0; i < g->nedge; i++) g->e0[g->edge[i].cell + 1]++;
    for (int i = 0; i < g->nspan; i++) g->s0[g->span[i].cell + 1]++;
    for (int k = 0; k < RING_CELLS; k++) { g->e0[k + 1] += g->e0[k]; g->s0[k + 1] += g->s0[k]; g->lvl[k] = -1; }
    int en[RING_CELLS] = { 0 }, sn[RING_CELLS] = { 0 };
    for (int i = 0; i < g->nedge; i++) { const int k = g->edge[i].cell; e2[g->e0[k] + en[k]++] = g->edge[i]; }
    for (int i = 0; i < g->nspan; i++) { const int k = g->span[i].cell; s2[g->s0[k] + sn[k]++] = g->span[i]; }
    free(g->edge); free(g->span);
    g->edge = e2; g->span = s2;
    g->col = malloc((size_t)(g->nedge + 1) * sizeof *g->col);
    g->R = R;
    for (int i = 0; i < 2 * R; i++) { g->rx0[i] = 1 << 30; g->rx1[i] = 0; }
    for (int i = 0; i < g->nedge; i++) {
        const int j = g->edge[i].y - (FH_CAL_CY - R), x = g->edge[i].x;
        if (x < g->rx0[j]) g->rx0[j] = x;
        if (x + 1 > g->rx1[j]) g->rx1[j] = x + 1;
    }
    for (int i = 0; i < g->nspan; i++) {
        const int j = g->span[i].y - (FH_CAL_CY - R);
        if (g->span[i].x0 < g->rx0[j]) g->rx0[j] = g->span[i].x0;
        if (g->span[i].x1 > g->rx1[j]) g->rx1[j] = g->span[i].x1;
    }
    return g;
}

static void fill_run(uint32_t *p, int n, uint32_t argb) {
    static uint8_t solid[656];
    if (!solid[0]) memset(solid, 255, sizeof solid);
    fh_blend_row_a8(p, solid, n, argb, (int)(argb >> 24));
}

static void paint_cell(const ring_geo *g, fh_canvas *t, int k, uint32_t inner, uint32_t bg, int reset) {
    for (int i = g->s0[k]; i < g->s0[k + 1]; i++) {
        const ring_span *sp = &g->span[i];
        if (sp->y < t->cy0 || sp->y >= t->cy1) continue;
        const int x0 = sp->x0 < t->cx0 ? t->cx0 : sp->x0, x1 = sp->x1 > t->cx1 ? t->cx1 : sp->x1;
        if (x1 <= x0) continue;
        uint32_t *p = &t->px[fh_cv_at(t, x0, sp->y)];
        if (reset) for (int j = 0; j < x1 - x0; j++) p[j] = bg;
        if (inner) fill_run(p, x1 - x0, inner);
    }
    for (int i = g->e0[k]; i < g->e0[k + 1]; i++) {
        const ring_edge *e = &g->edge[i];
        if (e->x < t->cx0 || e->x >= t->cx1 || e->y < t->cy0 || e->y >= t->cy1) continue;
        if (reset) t->px[fh_cv_at(t, e->x, e->y)] = bg;
        if (g->col[i]) fh_cv_put(t, e->x, e->y, g->col[i], 255);
    }
}

static void ring(fh_canvas *c, const fh_hud_in *in) {
    static const float LINE_DONE[3] = { 220, 255, 255 }, LINE[3] = { 110, 160, 200 };
    const int full_mode = in->cal.mode == FH_CAL_FULL, nb = full_mode ? 3 : 1, ncell = nb * FH_CAL_SECTORS;
    ring_geo *g = (ring_geo *)ring_geometry(full_mode);
    uint32_t inner[RING_CELLS];
    float lvl[RING_CELLS];
    for (int k = 0; k < ncell; k++) {
        const float l = clampf(in->cal.fill[(full_mode ? k / FH_CAL_SECTORS : 1) * FH_CAL_SECTORS + k % FH_CAL_SECTORS], 0, 1);
        float f[4];
        const int full = l >= 1;
        if (full) { f[0] = CAL_FULL[0]; f[1] = CAL_FULL[1]; f[2] = CAL_FULL[2]; f[3] = 0.95f; }
        else {
            for (int i = 0; i < 3; i++) f[i] = CAL_LO[i] + (CAL_HI[i] - CAL_LO[i]) * l;
            f[3] = l > 0 ? 0.25f + 0.45f * l : 0;
        }
        lvl[k] = l;
        inner[k] = 0;
        if (f[3] > 0) {
            pm p = { 0, 0, 0, 0 };
            over(&p, f, f[3]);
            float col[3] = { p.r / p.a, p.g / p.a, p.b / p.a };
            inner[k] = argb(p.a, col);
        }
        if (l == g->lvl[k]) continue;
        g->lvl[k] = l;
        for (int i = g->e0[k]; i < g->e0[k + 1]; i++) {
            const float d = g->edge[i].d;
            pm p = { 0, 0, 0, 0 };
            if (f[3] > 0) over(&p, f, f[3] * clampf(d + 0.5f, 0, 1));
            float cs = clampf(1.5f - fabsf(d), 0, 1);
            if (cs > 0) over(&p, full ? LINE_DONE : LINE, (full ? 0.8f : 0.38f) * cs);
            if (p.a > 0.002f) {
                float col[3] = { p.r / p.a, p.g / p.a, p.b / p.a };
                g->col[i] = argb(p.a, col);
            } else g->col[i] = 0;
        }
    }
    const int R = g->R, bx = FH_CAL_CX - R, by = FH_CAL_CY - R;
    const int inside = c->cx0 <= bx && c->cy0 <= by && c->cx1 >= bx + 2 * R && c->cy1 >= by + 2 * R && c->a8 == NULL;
    const uint32_t bg = inside ? c->px[fh_cv_at(c, FH_CAL_CX, FH_CAL_CY)] : 0;
    const int plain = inside && c->px[fh_cv_at(c, FH_CAL_CX + 30, FH_CAL_CY)] == bg && c->px[fh_cv_at(c, FH_CAL_CX - 30, FH_CAL_CY + 30)] == bg &&
                      c->px[fh_cv_at(c, FH_CAL_CX, FH_CAL_CY - 40)] == bg && c->px[fh_cv_at(c, FH_CAL_CX, FH_CAL_CY + 50)] == bg;
    if (!plain) {
        for (int k = 0; k < ncell; k++) paint_cell(g, c, k, inner[k], 0, 0);
    } else {
        fh_canvas t;
        if (!g->img) g->img = malloc((size_t)4 * R * R * 4 * sizeof *g->img);
        fh_cv_init(&t, g->img, 2 * R, 2 * R, NULL);
        t.ox = bx; t.oy = by; t.cx0 = bx; t.cy0 = by; t.cx1 = bx + 2 * R; t.cy1 = by + 2 * R;
        if (!g->iok || g->ibg != bg) {
            for (int i = 0; i < 4 * R * R; i++) g->img[i] = bg;
            g->ibg = bg;
            for (int k = 0; k < RING_CELLS; k++) g->ilvl[k] = -1;
            g->iok = 1;
        }
        for (int k = 0; k < ncell; k++) {
            if (lvl[k] == g->ilvl[k]) continue;
            paint_cell(g, &t, k, inner[k], bg, 1);
            g->ilvl[k] = lvl[k];
        }
        for (int j = 0; j < 2 * R; j++) {
            if (g->rx1[j] <= g->rx0[j]) continue;
            memcpy(&c->px[fh_cv_at(c, g->rx0[j], by + j)], &g->img[(size_t)j * 2 * R + (g->rx0[j] - bx)],
                   (size_t)(g->rx1[j] - g->rx0[j]) * sizeof *c->px);
        }
    }
    fh_cv_mark(c, bx, by, 2 * R, 2 * R);
}

static void head_icon(fh_canvas *c, const fh_hud_in *in, float k, float psi) {
    static const float DISC[3] = { 8, 16, 28 }, EDGE[3] = { 200, 230, 250 }, TICK[3] = { 235, 248, 255 };
    for (int i = 0; i < 4; i++) {
        float v = clampf((in->ant_db[i] + 95) / 65, 0, 1);
        int lit = i == in->best;
        arc_deg(c, FH_CAL_CX, FH_CAL_CY, iround(26 * k), iround((34 + 12 * v) * k), psi + ANT_AZ[i] - 25, psi + ANT_AZ[i] + 25,
                argb(lit ? 1 : 0.4f, ANT_COL[i]));
    }
    int r = iround(19 * k);
    fh_fill_disc(c, FH_CAL_CX, FH_CAL_CY, r, argb(0.95f, DISC));
    fh_ring(c, FH_CAL_CX, FH_CAL_CY, r - 1, r + 2, argb(0.9f, EDGE));
    fh_line_aa(c, iround((FH_CAL_CX + sinf(psi * DEG) * r) * FH_Q4), iround((FH_CAL_CY - cosf(psi * DEG) * r) * FH_Q4),
               iround((FH_CAL_CX + sinf(psi * DEG) * 25 * k) * FH_Q4), iround((FH_CAL_CY - cosf(psi * DEG) * 25 * k) * FH_Q4),
               4 * FH_Q4, argb(0.95f, TICK));
}

static void check(fh_canvas *c, int cx, int cy, float k, uint32_t col) {
    static const float CHECK[2][4] = { { 5, 12.5f, 10, 17.5f }, { 10, 17.5f, 19, 7 } };
    icon_segs(c, CHECK, 2, cx - 12 * k, cy - 12 * k, 24 * k, 2.8f, col);
}

/* the chip: the learn icon, the mode, the share of the cells the mode asks for */
static void chip(fh_canvas *c, tg_ui *ui, const fh_hud_in *in) {
    static const float LEARN[2][4] = { { 15.5f, 1.5f, 15.5f, 5.2f }, { 15.5f, 5.2f, 19.2f, 5.2f } };
    plate(c, ui, 1344, 106, 400, 56, 14);
    const int done = in->cal.phase == FH_CAL_DONE, ok = in->cal.verdict > 0;
    const float *ic = !done ? CYAN : ok ? GREEN : RED;
    float k = 40.f / 24;
    int ix = 1358, iy = 114;
    arc_deg(c, iround(ix + 12 * k), iround(iy + 12 * k), iround(8 * k - 1.8f), iround(8 * k + 1.8f), 90, 90 + 296,
            argb(1, ic));
    icon_segs(c, LEARN, 2, ix, iy, 40, 2.2f, argb(1, ic));
    fh_fill_disc(c, iround(ix + 12 * k), iround(iy + 12 * k), iround(2 * k), argb(1, ic));
    text(c, ui, TG_FONT_STRONG, 1416, 134, -1, in->cal.mode == FH_CAL_FULL ? "Full" : "Quick", argb(1, TEXT));
    char b[16];
    snprintf(b, sizeof b, "%d%%", iround((done ? in->cal.cover / 100 : in->cal.progress) * 100));
    text(c, ui, TG_FONT_STRONG, 1726, 134, 1, b, argb(1, done && ok ? GREEN : TEXT));
}

/* the steps down the left side: done ones ticked, the one in hand lit */
static void steps(fh_canvas *c, tg_ui *ui, const fh_hud_in *in) {
    static const char *const QUICK[] = { "Antenna up, 10 m or more", "Face it, press OK", "Turn once, slowly" };
    static const char *const FULL[] = { "Antenna up, 10 m or more", "Face it, press OK", "Turn once, head level", "Turn once, looking down",
                                        "Turn once, looking up" };
    const int full = in->cal.mode == FH_CAL_FULL, n = full ? 5 : 3, now = fh_cal_step(in);
    const char *const *line = full ? FULL : QUICK;
    text(c, ui, TG_FONT_STRONG, 170, 128, -1, "Learn antennas", argb(1, CYAN));
    const char *sub = full ? "Full: three turns, 2 min, better" : "Quick: one turn, 30 s, rough";
    text(c, ui, TG_FONT_SMALL, 170, 176, -1, sub, argb(1, TEXT));
    if (in->cal.phase == FH_CAL_READY) text(c, ui, TG_FONT_SMALL, 170, 214, -1, full ? "Left: Quick" : "Right: Full", argb(1, DIM));
    for (int i = 0; i < n; i++) {
        const int y = 300 + i * 66, cx = 190, done = now > i, cur = now == i;
        if (done) { fh_fill_disc(c, cx, y, 20, argb(0.9f, GREEN)); check(c, cx, y, 1.2f, 0xff04101cu); }
        else {
            char b[4];
            snprintf(b, sizeof b, "%d", i + 1);
            if (cur) fh_fill_disc(c, cx, y, 20, argb(1, CYAN)); else fh_ring(c, cx, y, 18, 20, argb(0.5f, DIM));
            text(c, ui, TG_FONT_SMALL, cx, y, 0, b, cur ? 0xff04101cu : argb(1, DIM));
        }
        text(c, ui, cur ? TG_FONT_STRONG : TG_FONT_BODY, 220, y, -1, line[i], argb(1, cur ? TEXT : DIM));
    }
}

/* the result's numbers, or the level while the run is on */
static void numbers(fh_canvas *c, tg_ui *ui, const fh_hud_in *in) {
    char b[24];
    if (in->cal.phase != FH_CAL_DONE) {
        const int no = in->cal.hint == FH_CAL_HINT_SIGNAL || in->cal.hint == FH_CAL_HINT_RADIO, weak = in->cal.hint == FH_CAL_HINT_FAR, near = in->cal.hint == FH_CAL_HINT_CLOSE;
        text(c, ui, TG_FONT_SMALL, 1500, 400, -1, "Drone", argb(1, DIM));
        if (no || in->level_db <= -127) snprintf(b, sizeof b, "--");
        else snprintf(b, sizeof b, "%d dBm", iround(in->level_db));
        text(c, ui, TG_FONT_STRONG, 1740, 400, 1, b, argb(1, no ? RED : weak || near ? AMBER : GREEN));
        return;
    }
    if (in->cal.why == FH_CAL_WHY_RADIO || in->cal.why == FH_CAL_WHY_SIGNAL || in->cal.why == FH_CAL_WHY_FAR || in->cal.why == FH_CAL_WHY_FAST) return;
    struct { const char *label, *fmt; float v; int bad; } row[5] = {
        { "Repeat", "%.0f deg", in->cal.xerr, in->cal.xerr > 30 },
        { "Cover", "%.0f%%", in->cal.cover, in->cal.cover < (in->cal.mode == FH_CAL_FULL ? 60 : 80) },
        { "Spread", "%.1f dB", in->cal.discr, in->cal.discr < 1.5f },
        { "Front/back", "%.0f dB", in->cal.fb, in->cal.fb < 1 },
        { "Scatter", "%.1f dB", in->cal.resid, 0 },
    };
    for (int i = 0; i < 5; i++) {
        int y = 400 + i * 44;
        snprintf(b, sizeof b, row[i].fmt, row[i].v);
        text(c, ui, TG_FONT_SMALL, 1500, y, -1, row[i].label, argb(1, DIM));
        text(c, ui, TG_FONT_SMALL, 1740, y, 1, b, argb(1, row[i].bad ? AMBER : TEXT));
    }
}

static void rate_bar(fh_canvas *c, tg_ui *ui, float rate) {
    static const float WHITE[3] = { 255, 255, 255 };
    const int x = 660, y = 852, w = 600, h = 18;
    plate(c, ui, x, y, w, h, 10);
    int fw = iround(clampf(rate / RATE_MAX, 0, 1) * (w - 8));
    const float *col = rate > RATE_WARN ? AMBER : CYAN;
    if (fw > 0) fh_fill_rrect(c, x + 4, y + 4, fw, h - 8, fw < 12 ? fw / 2 : 6, argb(1, col));
    fh_fill_rect(c, x + 4 + iround((w - 8) * RATE_WARN / RATE_MAX) - 2, y + 1, 4, h - 2, argb(0.9f, WHITE));
}

/* what to do now, and under it what comes next */
static void lines(fh_canvas *c, tg_ui *ui, const fh_hud_in *in) {
    char now[96], next[128];
    const int ph = in->cal.phase, ok = in->cal.verdict > 0;
    const float *col = TEXT;
    snprintf(now, sizeof now, "%s", fh_cal_now_text(in));
    fh_cal_next_text(in, next, sizeof next);
    if (ph == FH_CAL_READY) {
        if (in->cal.hint == FH_CAL_HINT_SIGNAL || in->cal.hint == FH_CAL_HINT_RADIO) col = AMBER;
    } else if (ph == FH_CAL_TURN) {
        if (in->cal.hint != FH_CAL_HINT_NONE && in->cal.hint != FH_CAL_HINT_CLOSE) col = AMBER;
    } else if (ok) {
        col = GREEN;
        snprintf(now, sizeof now, "Done: %s", fh_cal_grade_word(in->cal.verdict));
    } else col = RED;
    const int warn = (ph == FH_CAL_DONE && !ok) || (ph == FH_CAL_READY && (in->cal.hint == FH_CAL_HINT_FAR || in->cal.hint == FH_CAL_HINT_STEEP));
    text(c, ui, TG_FONT_TITLE, FH_CAL_CX, 916, 0, now, argb(1, col));
    text(c, ui, TG_FONT_BODY, FH_CAL_CX, 966, 0, next, argb(1, warn ? AMBER : DIM));
}

void fh_screens_cal(fh_canvas *c, tg_ui *ui, const fh_hud_in *in, double t_s) {
    static const float CHEV_L[2][4] = { { 15.5f, 4.5f, 8, 12 }, { 8, 12, 15.5f, 19.5f } };
    static const float CHEV_R[2][4] = { { 8.5f, 4.5f, 16, 12 }, { 16, 12, 8.5f, 19.5f } };
    static const float LINE[3] = { 200, 235, 255 }, WHITE[3] = { 255, 255, 255 };
    const int full = in->cal.mode == FH_CAL_FULL, turning = in->cal.phase == FH_CAL_TURN;
    const int r_in = full ? BANDS[0][0] : QUICK_BAND[0], r_out = full ? BANDS[2][1] : QUICK_BAND[1];

    chip(c, ui, in);
    steps(c, ui, in);
    ring(c, in);
    fh_line_aa(c, FH_CAL_CX * FH_Q4, (FH_CAL_CY - r_in + 10) * FH_Q4, FH_CAL_CX * FH_Q4,
               (FH_CAL_CY - r_out - 18) * FH_Q4, 3 * FH_Q4, argb(0.5f, LINE));
    const float psi = turning ? -in->cal.beacon_az : 0;
    head_icon(c, in, 1.6f, psi);
    if (turning) {
        const float pr = r_out + 4, s0 = sinf(psi * DEG), c0 = cosf(psi * DEG);
        const float tip[3][2] = { { 0, -pr }, { 10, -pr - 18 }, { -10, -pr - 18 } };
        int q[6];
        for (int i = 0; i < 3; i++) {
            q[2 * i] = iround((FH_CAL_CX + tip[i][0] * c0 - tip[i][1] * s0) * FH_Q4);
            q[2 * i + 1] = iround((FH_CAL_CY + tip[i][0] * s0 + tip[i][1] * c0) * FH_Q4);
        }
        fh_fill_tri(c, q[0], q[1], q[2], q[3], q[4], q[5], argb(1, CYAN));
        fh_line_aa(c, iround((FH_CAL_CX + s0 * 40) * FH_Q4), iround((FH_CAL_CY - c0 * 40) * FH_Q4), q[0], q[1], 3 * FH_Q4, argb(0.8f, CYAN));
    }

    if (in->cal.phase != FH_CAL_DONE && in->cal.hint != FH_CAL_HINT_SIGNAL && in->cal.hint != FH_CAL_HINT_RADIO) {
        float br = full ? fh_cal_el_to_r(in->cal.beacon_el) : (QUICK_BAND[0] + QUICK_BAND[1]) / 2.f;
        int bx = FH_CAL_CX, by = iround(FH_CAL_CY - br);
        float pulse = 0.5f + 0.5f * sinf((float)t_s * 5);
        int pr = iround(20 + 5 * pulse);
        fh_fill_disc(c, bx, by, pr + 4, 0xb004070cu);
        fh_ring(c, bx, by, pr - 2, pr + 2, argb(0.5f + 0.4f * pulse, AMBER));
        fh_fill_disc(c, bx, by, 10, argb(1, AMBER));
        fh_fill_disc(c, bx, by, 8, argb(1, WHITE));
    }

    float best = 1e9f;
    for (int s = 0; turning && s < FH_CAL_SECTORS; s++) {
        int missing = in->cal.fill[FH_CAL_SECTORS + s] < 1;
        if (full && in->cal.want != FH_CAL_WANT_LEVEL) missing = in->cal.fill[s] < 1 || in->cal.fill[2 * FH_CAL_SECTORS + s] < 1;
        if (!missing) continue;
        float off = wrap180(s * 15 - in->cal.beacon_az);
        if (fabsf(off) < fabsf(best)) best = off;
    }
    if (best < 1e8f) {
        int right = best < 0;
        for (int i = 0; i < 3; i++) {
            float al = 0.3f + 0.7f * fmaxf(0, sinf((float)t_s * 6 - i * 0.9f));
            float x = right ? FH_CAL_CX + 360 + i * 20 : FH_CAL_CX - 360 - i * 20;
            icon_segs(c, right ? CHEV_R : CHEV_L, 2, x - 28, FH_CAL_CY - 28, 56, 2.8f, argb(al, CYAN));
        }
    } else if (in->cal.phase == FH_CAL_DONE && in->cal.verdict > 0) check(c, FH_CAL_CX + 366, FH_CAL_CY, 2.4f, argb(1, GREEN));

    numbers(c, ui, in);
    if (turning) rate_bar(c, ui, in->cal.rate_dps);
    lines(c, ui, in);
}
