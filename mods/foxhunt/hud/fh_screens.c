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
    const float edge = FH_CAL_BAND_EL;
    if (el >= edge) return BANDS[0][0] + (90 - fminf(el, 90)) / (90 - edge) * (BANDS[0][1] - BANDS[0][0]);
    if (el >= -edge) return BANDS[1][0] + (edge - el) / (2 * edge) * (BANDS[1][1] - BANDS[1][0]);
    return BANDS[2][0] + (-edge - fmaxf(el, -90)) / (90 - edge) * (BANDS[2][1] - BANDS[2][0]);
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
                                     "Keep your head level", "Strong signal", "Too steep: step back" };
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

static int aim_blocked(int hint) {
    return hint == FH_CAL_HINT_SIGNAL || hint == FH_CAL_HINT_RADIO || hint == FH_CAL_HINT_STEEP;
}

const char *fh_cal_now_text(const fh_hud_in *in) {
    static const char *const turn[] = { "Turn at the starting tilt", "Look down a little, keep turning", "Look up a little, keep turning" };
    if (in->cal.phase != FH_CAL_DONE && in->cal.hint == FH_CAL_HINT_RADIO && fh_src_fix(in)) return fh_state_word(in);
    if (in->cal.phase == FH_CAL_READY)
        return aim_blocked(in->cal.hint) ? fh_cal_hint_text(in->cal.hint) : "Face the drone, press OK";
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
        else if (hint == FH_CAL_HINT_STEEP) snprintf(next, (size_t)n, "Keep your head level. Back leaves");
        else if (hint == FH_CAL_HINT_FAR) snprintf(next, (size_t)n, "%s. Back leaves", fh_cal_hint_text(hint));
        else snprintf(next, (size_t)n, "Then turn slowly on the spot. Back leaves");
    } else if (ph == FH_CAL_TURN) {
        if (hint == FH_CAL_HINT_RADIO && fh_src_fix(in)) snprintf(next, (size_t)n, "%s. Back leaves", fh_src_fix(in));
        else if (hint == FH_CAL_HINT_RADIO || hint == FH_CAL_HINT_SIGNAL || hint == FH_CAL_HINT_FAST || hint == FH_CAL_HINT_LEVEL)
            snprintf(next, (size_t)n, "Paused at %d%%", pct);
        else if (in->cal.mode == FH_CAL_FULL) snprintf(next, (size_t)n, "%d%%. Rings show tilt, not signal strength", pct);
        else snprintf(next, (size_t)n, "Keep turning: %d%%. It ends by itself", pct);
    } else if (in->cal.verdict > 0) {
        if (in->cal.kept == FH_CAL_WRITE_FAILED) snprintf(next, (size_t)n, "Could not save. Check storage");
        else if (in->cal.kept) snprintf(next, (size_t)n, "Kept saved pattern. Try another profile");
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

static struct { fh_screens_text *out; int max, *n; } g_log;

void fh_screens_text_log(fh_screens_text *out, int max, int *n) { g_log.out = out; g_log.max = max; g_log.n = n; if (n) *n = 0; }

static void text(fh_canvas *c, tg_ui *ui, int font, int x, int ymid, int align, const char *s, uint32_t col) {
    int w = tg_ui_text_width(ui, font, s), h = tg_ui_line_height(ui, font);
    if (align > 0) x -= w;
    else if (align == 0) x -= w / 2;
    int y = ymid - h / 2;
    if (g_log.out && *g_log.n < g_log.max) {
        fh_screens_text *t = &g_log.out[(*g_log.n)++];
        t->box = (tg_ui_box){ (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h };
        t->font = font;
        snprintf(t->s, sizeof t->s, "%s", s);
    }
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
                    if (full_mode && fh_cal_target(c / FH_CAL_SECTORS, c % FH_CAL_SECTORS) < 0) d = -2;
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
    static const char *const FULL[] = { "Antenna up, 10 m or more", "Face it, press OK", "Two turns at start tilt", "Turn once, looking down",
                                        "Turn once, looking up" };
    const int full = in->cal.mode == FH_CAL_FULL, n = full ? 5 : 3, now = fh_cal_step(in);
    const char *const *line = full ? FULL : QUICK;
    text(c, ui, TG_FONT_STRONG, 170, 128, -1, "Learn antennas", argb(1, CYAN));
    const char *sub = full ? "Full: four turns, 2 min, better" : "Quick: one turn, 30 s, rough";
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
        const char *label = cur && i == 1 && in->cal.hint == FH_CAL_HINT_STEEP ? "Level your head" : line[i];
        text(c, ui, cur ? TG_FONT_STRONG : TG_FONT_BODY, 220, y, -1, label, argb(1, cur ? TEXT : DIM));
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
        if (aim_blocked(in->cal.hint)) col = AMBER;
    } else if (ph == FH_CAL_TURN) {
        if (in->cal.hint != FH_CAL_HINT_NONE && in->cal.hint != FH_CAL_HINT_CLOSE) col = AMBER;
    } else if (ok) {
        col = GREEN;
        snprintf(now, sizeof now, "Done: %s", fh_cal_grade_word(in->cal.verdict));
    } else col = RED;
    const int warn = (ph == FH_CAL_DONE && !ok) || (ph == FH_CAL_READY && in->cal.hint == FH_CAL_HINT_FAR);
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
        int bx = iround(FH_CAL_CX + sinf(psi * DEG) * br), by = iround(FH_CAL_CY - cosf(psi * DEG) * br);
        float pulse = 0.5f + 0.5f * sinf((float)t_s * 5);
        int pr = iround(20 + 5 * pulse);
        fh_fill_disc(c, bx, by, pr + 4, 0xb004070cu);
        fh_ring(c, bx, by, pr - 2, pr + 2, argb(0.5f + 0.4f * pulse, AMBER));
        fh_fill_disc(c, bx, by, 10, argb(1, AMBER));
        fh_fill_disc(c, bx, by, 8, argb(1, WHITE));
    }

    float best = 1e9f;
    for (int s = 0; turning && s < FH_CAL_SECTORS; s++) {
        int missing = 0;
        for (int band = 0; band < 3; band++)
            if (fh_cal_target(band, s) == in->cal.want && in->cal.fill[band * FH_CAL_SECTORS + s] < 1) missing = 1;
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

/* ---- Phase log (app/fh_plog.h): facts, the antenna map, the pair dials, the head views, the chip and the keys ---- */

#define PL_MAP_CX 960
#define PL_MAP_CY 412
#define PL_MAP_PX_CM 24.0f
#define PL_ROW_Y 578

static const tg_ui_box PL_BOX[FH_PL_PARTS] = {
    [FH_PL_TITLE] = { 160, 100, 420, 60 },
    [FH_PL_CHIP] = { 1340, 100, 410, 68 },
    [FH_PL_FACTS] = { 160, 226, 430, 552 },
    [FH_PL_MAP] = { 610, 206, 700, 326 },
    [FH_PL_ROW] = { 610, 532, 700, 142 },
    [FH_PL_DIALS] = { 610, 680, 700, 98 },
    [FH_PL_YAW] = { 1376, 206, 384, 194 },
    [FH_PL_PITCH] = { 1376, 400, 384, 176 },
    [FH_PL_ROLL] = { 1376, 576, 384, 164 },
    [FH_PL_KEYS] = { 200, 790, 1520, 200 },
};

void fh_screens_plog_box(int part, tg_ui_box *b) { *b = PL_BOX[part >= 0 && part < FH_PL_PARTS ? part : 0]; }

static uint32_t pl_h(uint32_t k, int v) { return (k ^ (uint32_t)v) * 16777619u; }

static float pl_top(const fh_plog_view *v, int *best) {
    float top = -200;
    *best = -1;
    for (int k = 0; k < 4; k++) if (v->ant_db[k] > top) { top = v->ant_db[k]; *best = k; }
    return top;
}

static uint32_t pl_hs(uint32_t k, const char *s) { for (; *s; s++) k = pl_h(k, *s); return k; }

static uint32_t pl_map_key(const fh_amap_view *m, int part, uint32_t k) {
    k = pl_h(k, m->on);
    if (!m->on) return k;
    switch (part) {
    case FH_PL_CHIP: return pl_h(pl_h(pl_h(k, m->cur), m->nsteps), m->summary);
    case FH_PL_FACTS:
        k = pl_h(pl_h(k, m->cur), m->nsteps);
        for (int i = 0; i < m->nsteps; i++) k = pl_hs(pl_h(k, m->st[i]), m->res[i]);
        return k;
    case FH_PL_ROW:
        k = pl_h(pl_h(k, m->hit), m->summary);
        for (int i = 0; i < 4; i++) k = pl_h(k, iround(m->delta[i]));
        return k;
    case FH_PL_DIALS: return pl_h(pl_h(pl_h(k, m->summary), m->phase), iround(m->bar * 20));
    case FH_PL_KEYS:
        k = pl_h(pl_h(pl_h(pl_h(k, m->sel), m->nbtn), m->summary), m->placed);
        for (int i = 0; i < m->nbtn; i++) k = pl_hs(k, m->btn[i]);
        return pl_hs(pl_hs(k, m->now), m->hint);
    default: return k;
    }
}

static uint32_t pl_axes_key(const fh_plog_view *v, int part, uint32_t k) {
    const fh_axes_view *x = &v->axes;
    k = pl_h(k, x->on);
    if (!x->on) return k;
    switch (part) {
    case FH_PL_CHIP: return pl_h(pl_h(k, x->cur), x->summary * 4 + x->passed);
    case FH_PL_FACTS:
        k = pl_h(k, x->cur);
        for (int i = 0; i < FH_AX_COUNT; i++) k = pl_hs(pl_h(k, x->st[i]), x->res[i]);
        return k;
    case FH_PL_MAP: return pl_h(pl_h(pl_h(k, x->mark), iround(v->mark_az)), iround(v->mark_el));
    case FH_PL_ROW: for (int i = 0; i < 3; i++) k = pl_h(k, iround(x->d[i])); return k;
    case FH_PL_DIALS: return pl_h(pl_h(pl_h(k, x->summary), x->phase), iround(x->bar * 20));
    case FH_PL_KEYS:
        k = pl_h(pl_h(pl_h(pl_h(k, x->sel), x->nbtn), x->summary), x->passed);
        for (int i = 0; i < x->nbtn; i++) k = pl_hs(k, x->btn[i]);
        return pl_hs(pl_hs(k, x->now), x->hint);
    case FH_PL_TITLE: return k;
    default: return k;
    }
}

static int pl_uncertain(const fh_phase_arrow *a) {
    return a->spread_high || (a->ready && (a->r - a->next_r < .2f || a->agreement < 0));
}

uint32_t fh_screens_plog_key(const fh_plog_view *v, int part, double t_s) {
    uint32_t k = pl_map_key(&v->map, part, pl_h(2166136261u, part));
    int best;
    const float top = pl_top(v, &best);
    if (v->axes.on) {
        k = pl_axes_key(v, part, k);
        if (part == FH_PL_YAW || part == FH_PL_PITCH || part == FH_PL_ROLL)
            k = pl_h(pl_h(k, iround(part == FH_PL_YAW ? v->yaw : part == FH_PL_PITCH ? v->pitch : v->roll)), v->imu_hz > 0);
        return k;
    }
    if (v->map.on && part != FH_PL_MAP && part != FH_PL_YAW && part != FH_PL_PITCH && part != FH_PL_ROLL) {
        if (part == FH_PL_ROW) { k = pl_h(pl_h(k, v->no_levels), best); for (int i = 0; i < 4; i++) k = pl_h(k, iround(v->ant_db[i])); }
        return k;
    }
    switch (part) {
    case FH_PL_CHIP:
        k = pl_h(pl_h(pl_h(pl_h(k, v->state), v->step), v->t_s), v->find != 0);
        if (v->state == FH_PLOG_REC) k = pl_h(k, sinf((float)t_s * 4) > 0);
        if (v->state == FH_PLOG_STARTING || v->state == FH_PLOG_STOPPING) k = pl_h(k, iround((float)fmod(t_s * 200, 360) / 10));
        break;
    case FH_PL_FACTS:
        k = pl_h(pl_h(pl_h(pl_h(k, v->state), v->t_s), v->max_s), v->seg);
        k = pl_h(pl_h(pl_h(pl_h(k, v->restarts), v->pauses), v->flips), iround(v->lost / 15360.0f));
        k = pl_h(pl_h(pl_h(pl_h(k, iround(v->card_mbs * 100)), iround(v->size_mb * 10)), v->gain), v->marks);
        k = pl_h(pl_h(pl_h(k, iround(v->free_gb * 10)), v->imu_hz), iround(top));
        k = pl_h(pl_h(pl_h(k, v->no_levels), v->src_dbm), v->no_signal);
        for (const char *c = v->last; *c; c++) k = pl_h(k, *c);
        break;
    case FH_PL_ROW:
        k = pl_h(pl_h(pl_h(pl_h(k, v->no_levels), best), v->find), v->find_chain);
        for (int i = 0; i < 4; i++) k = pl_h(pl_h(k, iround(v->ant_db[i])), v->find == FH_FIND_WATCH ? iround(v->drop[i]) : 0);
        break;
    case FH_PL_MAP: {
        k = pl_h(k, v->state == FH_PLOG_REC && !v->map.on);
        if (v->state == FH_PLOG_REC && !v->map.on) {
            const fh_phase_arrow *a = &v->arrow;
            k = pl_h(pl_h(pl_h(k, a->ready), v->imu_stale), iround(a->sweep));
            k = pl_h(pl_h(k, a->spread_high), a->agreement);
            if (!a->ready) { k = pl_h(k, (int)a->sweep); break; }
            k = pl_h(pl_h(k, iround(a->best)), iround(a->next));
            k = pl_h(pl_h(k, iround(a->r * 100)), iround(a->next_r * 100));
            k = pl_h(k, a->r - a->next_r < .2f);
            break;
        }
        int mapped = 0;
        k = pl_h(pl_h(k, v->no_levels), v->src_dbm);
        for (int i = 0; i < v->nspots; i++) mapped |= v->spot[i].chain >= 0;
        if (mapped) {
            k = pl_h(k, best);
            for (int i = 0; i < 4; i++) k = pl_h(k, iround(v->ant_db[i]));
        }
        for (int i = 0; i < v->nspots; i++) {
            k = pl_h(pl_h(pl_h(pl_h(k, iround(v->spot[i].x_cm * 10)), iround(v->spot[i].y_cm * 10)), v->spot[i].chain), v->spot[i].known);
            for (const char *c = v->spot[i].label; *c; c++) k = pl_h(k, *c);
        }
        break;
    }
    case FH_PL_DIALS:
        k = pl_h(k, v->ref);
        k = pl_h(pl_h(k, v->state == FH_PLOG_REC && !v->no_levels), v->no_signal);
        for (int i = 0; i < 3; i++) k = pl_h(pl_h(k, iround(v->ph[i] * 10)), iround(v->co[i] * 36));
        break;
    case FH_PL_YAW: case FH_PL_PITCH: case FH_PL_ROLL:
        k = pl_h(pl_h(k, iround(part == FH_PL_YAW ? v->yaw : part == FH_PL_PITCH ? v->pitch : v->roll)), v->imu_hz > 0);
        break;
    case FH_PL_KEYS:
        k = pl_h(pl_h(k, v->mark_kind), pl_uncertain(&v->arrow));
        k = pl_h(pl_h(k, v->imu_stale), v->imu_hz > 0);
        k = pl_h(pl_h(pl_h(pl_h(k, v->editing), v->option), v->save_error), v->autorun);
        k = pl_h(pl_h(pl_h(pl_h(pl_h(pl_h(k, v->state), v->sel), v->step), v->why), v->find), v->find_chain);
        if (v->find_chain >= 0) k = pl_h(k, iround(v->drop[v->find_chain]));
        if (v->state == FH_PLOG_SAVED) {
            k = pl_h(pl_h(pl_h(pl_h(k, v->t_s), iround(v->size_mb * 10)), v->seg), v->flips);
            k = pl_h(k, iround(v->lost / 15360.0f));
        }
        k = pl_h(k, v->no_signal);
        break;
    default: break;
    }
    return k;
}

static void pl_rot(float deg, float x, float y, float *ox, float *oy) {
    const float s = sinf(deg * DEG), co = cosf(deg * DEG);
    *ox = x * co - y * s;
    *oy = x * s + y * co;
}

static void pl_quad(fh_canvas *c, float cx, float cy, float x0, float y0, float x1, float y1, float deg, uint32_t fill, uint32_t edge) {
    const float p[4][2] = { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 } };
    int32_t q[8];
    for (int i = 0; i < 4; i++) {
        float rx, ry;
        pl_rot(deg, p[i][0], p[i][1], &rx, &ry);
        q[2 * i] = iround((cx + rx) * FH_Q4);
        q[2 * i + 1] = iround((cy + ry) * FH_Q4);
    }
    if (fill) fh_fill_poly(c, q, 4, fill);
    if (edge) for (int i = 0; i < 4; i++) fh_line_aa(c, q[2 * i], q[2 * i + 1], q[2 * ((i + 1) % 4)], q[2 * ((i + 1) % 4) + 1], 3 * FH_Q4, edge);
}

static void pl_seg(fh_canvas *c, float cx, float cy, float x0, float y0, float x1, float y1, float deg, float w, uint32_t col) {
    float ax, ay, bx, by;
    pl_rot(deg, x0, y0, &ax, &ay);
    pl_rot(deg, x1, y1, &bx, &by);
    fh_line_aa(c, iround((cx + ax) * FH_Q4), iround((cy + ay) * FH_Q4), iround((cx + bx) * FH_Q4), iround((cy + by) * FH_Q4), iround(w * FH_Q4), col);
}

static void pl_row(fh_canvas *c, tg_ui *ui, int i, const char *label, const char *val, const float *col) {
    const int y = 252 + i * 42;
    text(c, ui, TG_FONT_SMALL, 170, y, -1, label, argb(1, DIM));
    text(c, ui, TG_FONT_SMALL, 560, y, 1, val, argb(1, col));
}

/* A guided run's steps (Map antennas, Axes check): a number, or the verdict's mark, and the result */
enum { SK_PEND, SK_NOW, SK_GOOD, SK_SOFT, SK_WARN, SK_BAD, SK_NONE };
static void pl_step_list(fh_canvas *c, tg_ui *ui, int n, const char *const *label, const int *kind, char (*res)[16]) {
    static const float CROSS[2][4] = { { 6, 6, 18, 18 }, { 18, 6, 6, 18 } };
    for (int i = 0; i < n; i++) {
        const int y = 250 + i * 46, cx = 186, k = kind[i];
        char b[4];
        snprintf(b, sizeof b, "%d", i + 1);
        if (k == SK_NOW) { fh_fill_disc(c, cx, y, 16, argb(1, CYAN)); text(c, ui, TG_FONT_SMALL, cx, y, 0, b, 0xff04101cu); }
        else if (k == SK_PEND) { fh_ring(c, cx, y, 14, 16, argb(0.5f, DIM)); text(c, ui, TG_FONT_SMALL, cx, y, 0, b, argb(1, DIM)); }
        else if (k == SK_GOOD || k == SK_SOFT) { fh_fill_disc(c, cx, y, 16, argb(k == SK_SOFT ? 0.6f : 0.9f, GREEN)); check(c, cx, y, 1.0f, 0xff04101cu); }
        else if (k == SK_WARN) { fh_fill_disc(c, cx, y, 16, argb(0.9f, AMBER)); text(c, ui, TG_FONT_SMALL, cx, y, 0, "?", 0xff04101cu); }
        else if (k == SK_BAD) { fh_fill_disc(c, cx, y, 16, argb(0.9f, RED)); icon_segs(c, CROSS, 2, cx - 12, y - 12, 24, 2.4f, 0xff04101cu); }
        else { fh_ring(c, cx, y, 14, 16, argb(0.8f, DIM)); fh_fill_rect(c, cx - 7, y - 1, 14, 3, argb(1, DIM)); }
        text(c, ui, TG_FONT_SMALL, 216, y, -1, label[i], argb(1, k == SK_PEND ? DIM : TEXT));
        if (res[i][0])
            text(c, ui, TG_FONT_SMALL, 584, y, 1, res[i],
                 argb(1, k == SK_GOOD ? GREEN : k == SK_WARN ? AMBER : k == SK_BAD ? RED : k == SK_NONE ? DIM : TEXT));
    }
}

static void pl_map_steps(fh_canvas *c, tg_ui *ui, const fh_amap_view *m) {
    int kind[FH_MS_COUNT];
    char res[FH_MS_COUNT][16];
    for (int i = 0; i < m->nsteps; i++) {
        const int st = m->st[i];
        kind[i] = st == FH_MV_NOW ? SK_NOW : st == FH_MV_PENDING ? SK_PEND : st == FH_MV_SURE || st == FH_MV_OK ? SK_GOOD
                : st == FH_MV_LIKELY ? SK_SOFT : st == FH_MV_UNCLEAR ? SK_WARN : SK_NONE;
        if (!strcmp(m->res[i], "moved")) kind[i] = SK_WARN;
        if (kind[i] == SK_SOFT && st == FH_MV_LIKELY) kind[i] = SK_SOFT;
        memcpy(res[i], m->res[i], sizeof res[i]);
    }
    pl_step_list(c, ui, m->nsteps, FH_AMAP_STEP_LABEL, kind, res);
}

static void pl_axes_steps(fh_canvas *c, tg_ui *ui, const fh_axes_view *x) {
    int kind[FH_AX_COUNT];
    char res[FH_AX_COUNT][16];
    for (int i = 0; i < FH_AX_COUNT; i++) {
        const int st = x->st[i];
        kind[i] = st == FH_AV_NOW ? SK_NOW : st == FH_AV_PENDING ? SK_PEND : st == FH_AV_OK ? SK_GOOD
                : st == FH_AV_REVERSED || st == FH_AV_DRIFT || st == FH_AV_NOTRACK ? SK_BAD : st == FH_AV_SKIP ? SK_NONE : SK_WARN;
        if (st == FH_AV_NOW && x->res[i][0]) kind[i] = SK_NOW;
        memcpy(res[i], x->res[i], sizeof res[i]);
        if (st == FH_AV_REVERSED) snprintf(res[i], sizeof res[i], "reversed");
        else if (st == FH_AV_MORE) snprintf(res[i], sizeof res[i], "more");
    }
    pl_step_list(c, ui, FH_AX_COUNT, FH_AXES_STEP_LABEL, kind, res);
}

static void pl_facts(fh_canvas *c, tg_ui *ui, const fh_plog_view *v) {
    if (v->axes.on) { pl_axes_steps(c, ui, &v->axes); return; }
    if (v->map.on) { pl_map_steps(c, ui, &v->map); return; }
    char b[40];
    int i = 0, best;
    const float top = pl_top(v, &best);
    const int run = v->state == FH_PLOG_REC || v->state == FH_PLOG_STOPPING || v->state == FH_PLOG_SAVED || v->state == FH_PLOG_FAILED;
    if (run) {
        snprintf(b, sizeof b, "%02d:%02d / %02d:%02d", v->t_s / 60, v->t_s % 60, v->max_s / 60, v->max_s % 60);
        pl_row(c, ui, i++, "Time", b, TEXT);
        snprintf(b, sizeof b, "%d", v->seg);
        pl_row(c, ui, i++, "Segment", b, v->seg > 1 ? AMBER : TEXT);
        snprintf(b, sizeof b, "%d", v->restarts);
        pl_row(c, ui, i++, "Restarts", b, v->restarts ? AMBER : TEXT);
        snprintf(b, sizeof b, "%d", v->pauses);
        pl_row(c, ui, i++, "Pauses", b, v->pauses ? AMBER : TEXT);
        snprintf(b, sizeof b, "%d", v->flips);
        pl_row(c, ui, i++, "Flips", b, v->flips ? AMBER : TEXT);
        snprintf(b, sizeof b, "%.0f ms", v->lost / 15360.0);
        pl_row(c, ui, i++, "Lost", b, v->lost ? AMBER : TEXT);
        if (v->state == FH_PLOG_REC) {
            snprintf(b, sizeof b, "%.2f MB/s", (double)v->card_mbs);
            pl_row(c, ui, i++, "Card", b, TEXT);
        }
        snprintf(b, sizeof b, "%.1f MB", (double)v->size_mb);
        pl_row(c, ui, i++, "Size", b, TEXT);
        snprintf(b, sizeof b, "%d dB", v->gain);
        pl_row(c, ui, i++, "Gain", b, v->gain >= 30 ? AMBER : TEXT);
        snprintf(b, sizeof b, "%d", v->marks);
        pl_row(c, ui, i++, "Marks", b, TEXT);
    } else {
        snprintf(b, sizeof b, "%.1f GB", (double)v->free_gb);
        pl_row(c, ui, i++, "Free", b, v->free_gb < 0.3f ? RED : TEXT);
        if (v->last[0]) pl_row(c, ui, i++, "Last", v->last, TEXT);
    }
    if (v->imu_hz > 0) snprintf(b, sizeof b, "%d Hz", v->imu_hz); else snprintf(b, sizeof b, "None");
    pl_row(c, ui, i++, "Attitude", b, v->imu_hz >= 80 ? TEXT : v->imu_hz > 0 ? AMBER : RED);
    if (v->no_levels || top <= -127) snprintf(b, sizeof b, "--");
    else snprintf(b, sizeof b, v->src_dbm ? "%d dBm" : "%d dB", iround(top));
    pl_row(c, ui, i++, "Drone", b, v->no_levels ? DIM : v->no_signal ? RED : GREEN);
}

static void pl_dashes(fh_canvas *c, int cx, int cy, int r, uint32_t col) {
    for (int k = 0; k < 8; k++) arc_deg(c, cx, cy, r, r + 3, k * 45.f, k * 45.f + 24, col);
}

/* A chain's disc: size and brightness by its level against the strongest (24 dB), its level inside */
static void pl_disc(fh_canvas *c, tg_ui *ui, const fh_plog_view *v, int k, int x, int y, float top) {
    const float lv = v->no_levels ? 0 : clampf((v->ant_db[k] - (top - 24)) / 24, 0, 1);
    const int r = iround(16 + 14 * lv);
    char b[16];
    if (v->no_levels) fh_ring(c, x, y, r - 3, r, argb(0.5f, ANT_COL[k]));
    else {
        fh_fill_disc(c, x, y, r, argb(0.30f + 0.70f * lv, ANT_COL[k]));
        snprintf(b, sizeof b, "%d", iround(v->ant_db[k]));
        text(c, ui, TG_FONT_SMALL, x, y, 0, b, lv > 0.45f ? 0xff04101cu : argb(1, TEXT));
    }
}

/* The goggles from the front with the places an antenna may be (antennas.txt): an empty dashed place with "?" until
 * Find has put a chain there; under it the four chains in a row, each with its level, none placed by guess */
/* Axes check: the head from above with the mark's direction as the hunt's arrow takes it (fh_hud_rel), and its
 * elevation; before the mark, an empty dashed ring */
static void pl_axes_mark(fh_canvas *c, tg_ui *ui, const fh_plog_view *v) {
    static const float BODY[3] = { 12, 26, 44 };
    const int cx = PL_MAP_CX, cy = 392, r = 104;
    char b[24];
    text(c, ui, TG_FONT_STRONG, cx, 232, 0, "Mark", argb(1, TEXT));
    if (!v->axes.mark) {
        pl_dashes(c, cx, cy, r, argb(0.7f, DIM));
        text(c, ui, TG_FONT_SMALL, cx, 266, 0, "No mark", argb(1, DIM));
        return;
    }
    fh_fill_disc(c, cx, cy, r, argb(1, BODY));
    fh_ring(c, cx, cy, r - 3, r, argb(0.6f, DIM));
    fh_line_aa(c, cx * FH_Q4, (cy - r + 6) * FH_Q4, cx * FH_Q4, (cy - r + 22) * FH_Q4, 4 * FH_Q4, argb(0.8f, DIM));
    const float a = (float)iround(v->mark_az) * DEG, len = (r - 16) * clampf(cosf((float)iround(v->mark_el) * DEG), 0.3f, 1);
    const float dx = sinf(a), dy = -cosf(a), px = -dy, py = dx;
    const float tx = cx + dx * len, ty = cy + dy * len, bx = cx + dx * (len - 34), by = cy + dy * (len - 34);
    fh_line_aa(c, iround(cx * FH_Q4), iround(cy * FH_Q4), iround(bx * FH_Q4), iround(by * FH_Q4), 8 * FH_Q4, argb(1, CYAN));
    fh_fill_tri(c, iround(tx * FH_Q4), iround(ty * FH_Q4), iround((bx + px * 18) * FH_Q4), iround((by + py * 18) * FH_Q4),
                iround((bx - px * 18) * FH_Q4), iround((by - py * 18) * FH_Q4), argb(1, CYAN));
    fh_fill_disc(c, cx, cy, 7, argb(1, TEXT));
    snprintf(b, sizeof b, "%+d  %+d", iround(v->mark_az), iround(v->mark_el));
    text(c, ui, TG_FONT_SMALL, cx, 266, 0, b, argb(1, DIM));
}

static void pl_bearing(fh_canvas *c, tg_ui *ui, const fh_plog_view *v) {
    const fh_phase_arrow *a = &v->arrow;
    const int cx = PL_MAP_CX, cy = 362;
    char b[48];
    snprintf(b, sizeof b, "Sweep %d", iround(a->sweep));
    text(c, ui, TG_FONT_STRONG, cx, 232, 0, b, argb(1, TEXT));
    if (a->spread_high) text(c, ui, TG_FONT_BODY, 1170, 232, 0, "Spread", argb(1, AMBER));
    fh_ring(c, cx, cy, 91, 94, argb(.6f, DIM));
    if (!a->ready) {
        const int left = TG_PHASE_SWEEP_DEG - (int)a->sweep;
        if (left > 0) snprintf(b, sizeof b, "%d deg left", left);
        else snprintf(b, sizeof b, "No fix");
        text(c, ui, TG_FONT_BODY, cx, cy, 0, b, argb(1, CYAN));
        text(c, ui, TG_FONT_BODY, cx, 494, 0, v->imu_stale ? "No tracker" : left > 0 ? "Turn level" : "Hold level", argb(1, TEXT));
        return;
    }
    const int uncertain = pl_uncertain(a), rough = uncertain && a->agreement > 0;
    const uint32_t color = argb(1, uncertain ? AMBER : CYAN);
    const float az = (float)iround(a->best);
    if (rough) {
        float ax, ay, bx, by;
        pl_rot(az - TG_PHASE_AGREEMENT_DEG, 0, -88, &ax, &ay);
        pl_rot(az + TG_PHASE_AGREEMENT_DEG, 0, -88, &bx, &by);
        fh_fill_tri(c, cx * FH_Q4, cy * FH_Q4, iround((cx + ax) * FH_Q4), iround((cy + ay) * FH_Q4),
                    iround((cx + bx) * FH_Q4), iround((cy + by) * FH_Q4), argb(.45f, AMBER));
    }
    const float next = (float)iround(a->next);
    const uint32_t faint = argb(.7f, DIM);
    pl_seg(c, cx, cy, 0, -16, 0, -80, next, 4, faint);
    pl_seg(c, cx, cy, -12, -63, 0, -80, next, 4, faint);
    pl_seg(c, cx, cy, 12, -63, 0, -80, next, 4, faint);
    pl_seg(c, cx, cy, 0, 40, 0, -70, az, 10, color);
    pl_seg(c, cx, cy, -28, -35, 0, -70, az, 10, color);
    pl_seg(c, cx, cy, 28, -35, 0, -70, az, 10, color);
    snprintf(b, sizeof b, "%+d", iround(a->best));
    text(c, ui, TG_FONT_TITLE, 750, 342, 0, b, color);
    snprintf(b, sizeof b, "R %.2f", iround(a->r * 100) * .01);
    text(c, ui, TG_FONT_BODY, 750, 392, 0, b, argb(1, TEXT));
    snprintf(b, sizeof b, "Next %+d", iround(a->next));
    text(c, ui, TG_FONT_BODY, 1170, 342, 0, b, argb(1, DIM));
    snprintf(b, sizeof b, "R %.2f", iround(a->next_r * 100) * .01);
    text(c, ui, TG_FONT_BODY, 1170, 392, 0, b, argb(1, DIM));
    if (uncertain) text(c, ui, TG_FONT_BODY, cx, 494, 0, rough ? "Rough" : "Low confidence", color);
}

static void pl_map(fh_canvas *c, tg_ui *ui, const fh_plog_view *v) {
    if (v->axes.on) { pl_axes_mark(c, ui, v); return; }
    if (v->state == FH_PLOG_REC && !v->map.on) { pl_bearing(c, ui, v); return; }
    static const float WHITE[3] = { 255, 255, 255 }, BODY[3] = { 12, 26, 44 };
    text(c, ui, TG_FONT_STRONG, PL_MAP_CX, 232, 0, "Antennas", argb(1, TEXT));
    text(c, ui, TG_FONT_SMALL, PL_MAP_CX, 266, 0, v->no_levels ? "No levels" : v->src_dbm ? "dBm" : "dB", argb(1, DIM));
    fh_line_aa(c, 748 * FH_Q4, 344 * FH_Q4, 756 * FH_Q4, 290 * FH_Q4, 10 * FH_Q4, argb(0.35f, DIM));
    fh_line_aa(c, 1172 * FH_Q4, 344 * FH_Q4, 1164 * FH_Q4, 290 * FH_Q4, 10 * FH_Q4, argb(0.35f, DIM));
    fh_fill_rrect(c, 832, 290, 256, 36, 14, argb(1, BODY));
    fh_stroke_rrect(c, 832, 290, 256, 36, 14, 2, argb(0.45f, DIM));
    fh_fill_rrect(c, 724, 332, 472, 160, 64, argb(1, BODY));
    fh_stroke_rrect(c, 724, 332, 472, 160, 64, 3, argb(0.45f, DIM));
    text(c, ui, TG_FONT_TITLE, 680, 412, 0, "L", argb(0.8f, DIM));
    text(c, ui, TG_FONT_TITLE, 1240, 412, 0, "R", argb(0.8f, DIM));
    int best;
    const float top = pl_top(v, &best);
    if (v->no_levels) best = -1;
    for (int i = 0; i < v->nspots; i++) {
        const fh_ant_spot *sp = &v->spot[i];
        int x = iround(PL_MAP_CX + sp->x_cm * PL_MAP_PX_CM), y = iround(PL_MAP_CY - sp->y_cm * PL_MAP_PX_CM), same = 0, mapped = 0;
        for (int j = 0; j < v->nspots; j++) {
            if (j == i || v->spot[j].x_cm != sp->x_cm || v->spot[j].y_cm != sp->y_cm) continue;
            if (j < i) same = 1;
            mapped += v->spot[j].chain >= 0;
        }
        const int k = sp->chain, nose = !strncmp(sp->label, "Nose", 4);
        const int fold = y < 332 && (x < 800 || x > 1120);    /* labels inside the outline: above a fold, under a brow */
        if (!same) text(c, ui, TG_FONT_SMALL, x, fold || nose ? y - 50 : y + 50, 0, sp->label, argb(1, DIM));
        if (k < 0 || k > 3) {
            if (same) continue;
            if (nose) {                     /* the crossed pair */
                fh_line_aa(c, (x - 16) * FH_Q4, (y - 16) * FH_Q4, (x + 16) * FH_Q4, (y + 16) * FH_Q4, 4 * FH_Q4, argb(0.8f, DIM));
                fh_line_aa(c, (x + 16) * FH_Q4, (y - 16) * FH_Q4, (x - 16) * FH_Q4, (y + 16) * FH_Q4, 4 * FH_Q4, argb(0.8f, DIM));
                if (!mapped) pl_dashes(c, x, y, 24, argb(0.8f, DIM));
            } else {
                pl_dashes(c, x, y, 18, argb(0.8f, DIM));
                text(c, ui, TG_FONT_SMALL, x, y, 0, "?", argb(1, DIM));
            }
            continue;
        }
        if (mapped) x += same ? 36 : -36;
        pl_disc(c, ui, v, k, x, y, top);
        if (sp->known) fh_ring(c, x, y, 32, 35, argb(1, k == best ? WHITE : DIM));
        else pl_dashes(c, x, y, 32, argb(0.9f, k == best ? WHITE : DIM));
    }
}

static void pl_axes_row(fh_canvas *c, tg_ui *ui, const fh_axes_view *x) {
    static const char *const NAME[3] = { "Yaw", "Pitch", "Roll" };
    for (int k = 0; k < 3; k++) {
        const int cx = 960 + (k - 1) * 210;
        char b[16];
        snprintf(b, sizeof b, "%+d", iround(x->d[k]));
        text(c, ui, TG_FONT_SMALL, cx, 556, 0, NAME[k], argb(1, DIM));
        text(c, ui, TG_FONT_TITLE, cx, 610, 0, b, argb(1, TEXT));
    }
}

static void pl_row_draw(fh_canvas *c, tg_ui *ui, const fh_plog_view *v) {
    if (v->axes.on) { pl_axes_row(c, ui, &v->axes); return; }
    static const float WHITE[3] = { 255, 255, 255 };
    int best;
    const float top = pl_top(v, &best);
    if (v->no_levels) best = -1;
    for (int k = 0; k < 4; k++) {
        const int x = iround(PL_MAP_CX + (k - 1.5f) * 130), y = PL_ROW_Y;
        char b[16];
        snprintf(b, sizeof b, "A%d", k);
        text(c, ui, TG_FONT_SMALL, x - 60, y, 0, b, argb(1, TEXT));
        pl_disc(c, ui, v, k, x, y, top);
        if (v->map.on) {
            const int hit = v->map.hit >> k & 1;
            if (hit) fh_ring(c, x, y, 33, 37, argb(1, WHITE));
            if (!v->map.summary) {
                snprintf(b, sizeof b, "%+d", -iround(v->map.delta[k]));
                text(c, ui, TG_FONT_SMALL, x, y + 54, 0, b, argb(1, hit ? AMBER : DIM));
            }
            continue;
        }
        if (v->find == FH_FIND_WATCH && k == v->find_chain) fh_ring(c, x, y, 33, 37, argb(1, WHITE));
        else if (v->find != FH_FIND_WATCH && k == best) fh_ring(c, x, y, 33, 36, argb(0.9f, WHITE));
        if (v->find == FH_FIND_WATCH) {
            snprintf(b, sizeof b, "%+d", -iround(v->drop[k]));
            text(c, ui, TG_FONT_SMALL, x, y + 54, 0, b, argb(1, k == v->find_chain ? AMBER : DIM));
        }
    }
}

/* Map antennas: under the tray, the bar of the step's hold, and what the step waits for */
static void pl_map_bar(fh_canvas *c, tg_ui *ui, const fh_amap_view *m) {
    static const char *const WORD[FH_MP_DONE + 1] = { "Wait", "Now", "Wait", "Hold", "Let go", "Done", "" };
    const int x = 700, y = 712, w = 520, h = 18;
    text(c, ui, TG_FONT_SMALL, x - 16, y + 9, 1, WORD[m->phase >= 0 && m->phase <= FH_MP_DONE ? m->phase : 0], argb(1, DIM));
    plate(c, ui, x, y, w, h, 10);
    const int fw = iround(clampf(iround(m->bar * 20) / 20.0f, 0, 1) * (w - 8));
    if (fw > 0) fh_fill_rrect(c, x + 4, y + 4, fw, h - 8, fw < 12 ? fw / 2 : 6, argb(1, CYAN));
}

static void pl_axes_bar(fh_canvas *c, tg_ui *ui, const fh_axes_view *x) {
    static const char *const WORD[FH_AP_DONE + 1] = { "Now", "Hold", "Again", "Done", "" };
    const int bx = 700, y = 712, w = 520, h = 18;
    text(c, ui, TG_FONT_SMALL, bx - 16, y + 9, 1, WORD[x->phase >= 0 && x->phase <= FH_AP_DONE ? x->phase : 0], argb(1, DIM));
    plate(c, ui, bx, y, w, h, 10);
    const int fw = iround(clampf(iround(x->bar * 20) / 20.0f, 0, 1) * (w - 8));
    if (fw > 0) fh_fill_rrect(c, bx + 4, y + 4, fw, h - 8, fw < 12 ? fw / 2 : 6, argb(1, CYAN));
}

static void pl_dials(fh_canvas *c, tg_ui *ui, const fh_plog_view *v) {
    if (v->axes.on) { if (!v->axes.summary) pl_axes_bar(c, ui, &v->axes); return; }
    if (v->map.on) { if (!v->map.summary) pl_map_bar(c, ui, &v->map); return; }
    const int live = v->state == FH_PLOG_REC && !v->no_levels;
    for (int k = 0; k < 3; k++) {
        const int cx = 780 + k * 180, cy = 728, r = 36;
        char b[24];
        fh_ring(c, cx, cy, r - 2, r, argb(0.45f, DIM));
        fh_line_aa(c, cx * FH_Q4, (cy - r - 8) * FH_Q4, cx * FH_Q4, (cy - r + 4) * FH_Q4, 3 * FH_Q4, argb(0.7f, DIM));
        const int ant = k + (k >= v->ref);
        if (live && v->co[k] > 0) {
            const float len = r * clampf(v->co[k], 0.15f, 1), a = v->ph[k] * DEG;
            fh_line_aa(c, cx * FH_Q4, cy * FH_Q4, iround((cx + sinf(a) * len) * FH_Q4), iround((cy - cosf(a) * len) * FH_Q4), 6 * FH_Q4,
                       argb(v->co[k] > 0.5f ? 1 : 0.45f, ANT_COL[ant]));
            fh_fill_disc(c, cx, cy, 5, argb(1, TEXT));
            snprintf(b, sizeof b, "%d %+.1f", ant, (double)v->ph[k]);
        } else snprintf(b, sizeof b, "A%d --", ant);
        text(c, ui, TG_FONT_SMALL, cx + r + 14, cy, -1, b, argb(1, live && v->co[k] > 0.5f ? TEXT : DIM));
    }
    char ref[12];
    snprintf(ref, sizeof ref, "Ref A%d", v->ref);
    text(c, ui, TG_FONT_SMALL, 700, 728, 1, ref, argb(1, DIM));
}

static void pl_head(fh_canvas *c, tg_ui *ui, const fh_plog_view *v, int only) {
    static const float FILL[3] = { 20, 44, 70 }, EDGE[3] = { 200, 230, 250 };
    const uint32_t fill = argb(1, FILL), edge = argb(0.9f, EDGE), dim = argb(0.4f, DIM), cyan = argb(1, CYAN);
    const int cx = 1462;
    const struct { const char *label; float val; int cy; } row[3] = { { "Yaw", v->yaw, 318 }, { "Pitch", v->pitch, 492 }, { "Roll", v->roll, 666 } };
    if (only == 0) text(c, ui, TG_FONT_STRONG, 1560, 232, 0, "Head", argb(1, TEXT));
    for (int i = only; i <= only; i++) {
        char b[16];
        const int cy = row[i].cy;
        text(c, ui, TG_FONT_SMALL, 1580, cy - 20, -1, row[i].label, argb(1, DIM));
        if (v->imu_hz > 0) snprintf(b, sizeof b, iround(row[i].val) ? "%+d" : "%d", iround(row[i].val));
        else snprintf(b, sizeof b, "--");
        text(c, ui, TG_FONT_TITLE, 1580, cy + 18, -1, b, argb(1, TEXT));
        if (v->imu_hz <= 0) { text(c, ui, TG_FONT_SMALL, cx, cy, 0, "None", argb(1, RED)); continue; }
        if (i == 0) {
            fh_ring(c, cx, cy, 68, 70, dim);
            fh_line_aa(c, cx * FH_Q4, (cy - 78) * FH_Q4, cx * FH_Q4, (cy - 62) * FH_Q4, 4 * FH_Q4, cyan);
            pl_seg(c, cx, cy, -40, 20, 0, 50, v->yaw, 3, dim);
            pl_seg(c, cx, cy, 40, 20, 0, 50, v->yaw, 3, dim);
            pl_quad(c, cx, cy, -44, -20, 44, 22, v->yaw, fill, edge);
            pl_quad(c, cx, cy, -30, -34, 30, -20, v->yaw, fill, edge);
            pl_seg(c, cx, cy, 0, -36, 0, -58, v->yaw, 5, cyan);
        } else if (i == 1) {
            fh_line_aa(c, (cx - 76) * FH_Q4, cy * FH_Q4, (cx + 76) * FH_Q4, cy * FH_Q4, 2 * FH_Q4, dim);
            pl_seg(c, cx, cy, -24, -8, -58, -2, -v->pitch, 3, dim);
            pl_quad(c, cx, cy, -24, -28, 22, 28, -v->pitch, fill, edge);
            pl_quad(c, cx, cy, 22, -22, 36, 22, -v->pitch, fill, edge);
            pl_seg(c, cx, cy, 38, 0, 64, 0, -v->pitch, 5, cyan);
        } else {
            fh_line_aa(c, (cx - 76) * FH_Q4, cy * FH_Q4, (cx + 76) * FH_Q4, cy * FH_Q4, 2 * FH_Q4, dim);
            pl_seg(c, cx, cy, -38, -22, -46, -50, v->roll, 5, edge);
            pl_seg(c, cx, cy, 38, -22, 46, -50, v->roll, 5, edge);
            pl_quad(c, cx, cy, -48, -22, 48, 24, v->roll, fill, edge);
            pl_seg(c, cx, cy, 0, -22, 0, -40, v->roll, 5, cyan);
        }
    }
}

static void pl_chip(fh_canvas *c, tg_ui *ui, const fh_plog_view *v, double t_s) {
    static const float CROSS[2][4] = { { 6, 6, 18, 18 }, { 18, 6, 6, 18 } };
    char b[16] = "";
    const int cx = 1378, cy = 134;
    fh_fill_rrect(c, 1344, 106, 400, 56, 14, 0xff050c16u);
    fh_stroke_rrect(c, 1344, 106, 400, 56, 14, 2, 0xff1c495cu);
    if (v->axes.on) {
        const int good = v->axes.passed == 3;
        if (v->axes.summary && good) check(c, cx, cy, 1.5f, argb(1, GREEN));
        else if (v->axes.summary) icon_segs(c, CROSS, 2, cx - 16, cy - 16, 32, 2.8f, argb(1, RED));
        else fh_ring(c, cx, cy, 9, 13, argb(1, AMBER));
        text(c, ui, TG_FONT_STRONG, 1408, 134, -1, "Axes", argb(1, v->axes.summary ? (good ? GREEN : RED) : AMBER));
        if (v->axes.summary) snprintf(b, sizeof b, "%d / 3", v->axes.passed); else snprintf(b, sizeof b, "%d / %d", v->axes.cur + 1, FH_AX_COUNT);
        text(c, ui, TG_FONT_STRONG, 1726, 134, 1, b, argb(1, TEXT));
        return;
    }
    if (v->map.on) {
        if (v->map.summary) check(c, cx, cy, 1.5f, argb(1, GREEN)); else fh_ring(c, cx, cy, 9, 13, argb(1, AMBER));
        text(c, ui, TG_FONT_STRONG, 1408, 134, -1, "Map", argb(1, v->map.summary ? GREEN : AMBER));
        if (v->map.summary) snprintf(b, sizeof b, "Done"); else snprintf(b, sizeof b, "%d / %d", v->map.cur + 1, v->map.nsteps);
        text(c, ui, TG_FONT_STRONG, 1726, 134, 1, b, argb(1, TEXT));
        return;
    }
    const float *col = v->state == FH_PLOG_REC ? RED : v->state == FH_PLOG_SAVED ? GREEN : v->state == FH_PLOG_FAILED ? RED :
                       v->state == FH_PLOG_READY ? CYAN : AMBER;
    if (v->state == FH_PLOG_REC) fh_fill_disc(c, cx, cy, 12, argb(sinf((float)t_s * 4) > 0 ? 1 : 0.55f, RED));
    else if (v->state == FH_PLOG_SAVED) check(c, cx, cy, 1.5f, argb(1, GREEN));
    else if (v->state == FH_PLOG_FAILED) icon_segs(c, CROSS, 2, cx - 16, cy - 16, 32, 2.8f, argb(1, RED));
    else if (v->state == FH_PLOG_READY || v->state == FH_PLOG_BLOCKED) fh_ring(c, cx, cy, 9, 13, argb(1, col));
    else {
        const float a = 10.0f * iround((float)fmod(t_s * 200, 360) / 10);
        arc_deg(c, cx, cy, 9, 13, a, a + 250, argb(1, AMBER));
    }
    text(c, ui, TG_FONT_STRONG, 1408, 134, -1, v->find ? "Find" : fh_plog_state_word(v->state), argb(1, v->state == FH_PLOG_REC ? TEXT : col));
    if (v->state == FH_PLOG_STARTING || v->state == FH_PLOG_STOPPING) snprintf(b, sizeof b, "%d / 3", v->step);
    else if (v->state != FH_PLOG_READY && v->state != FH_PLOG_BLOCKED) snprintf(b, sizeof b, "%02d:%02d", v->t_s / 60, v->t_s % 60);
    if (b[0]) text(c, ui, TG_FONT_STRONG, 1726, 134, 1, b, argb(1, TEXT));
}

static void pl_button(fh_canvas *c, tg_ui *ui, int x, const char *label, int icon, int sel) {
    static const float DARK[3] = { 4, 16, 28 };
    const int y = 806, w = 230, h = 56;
    if (sel) fh_fill_rrect(c, x, y, w, h, 16, argb(1, CYAN)); else plate(c, ui, x, y, w, h, 16);
    const uint32_t fg = sel ? argb(1, DARK) : argb(1, TEXT);
    const int ix = x + 38, iy = y + h / 2;
    if (icon == 0) fh_fill_disc(c, ix, iy, 11, sel ? argb(1, DARK) : argb(1, RED));
    else if (icon == 1) fh_fill_rect(c, ix - 10, iy - 10, 20, 20, fg);
    else if (icon == 4) arc_deg(c, ix, iy, 8, 12, 40, 330, fg);
    else if (icon == 7) {
        fh_line_aa(c, (ix - 12) * FH_Q4, iy * FH_Q4, (ix + 12) * FH_Q4, iy * FH_Q4, 3 * FH_Q4, fg);
        fh_line_aa(c, ix * FH_Q4, (iy - 12) * FH_Q4, ix * FH_Q4, (iy + 12) * FH_Q4, 3 * FH_Q4, fg);
        fh_ring(c, ix, iy, 5, 8, fg);
    } else if (icon == 8) {
        static const float X[2][4] = { { 6, 6, 18, 18 }, { 18, 6, 6, 18 } };
        icon_segs(c, X, 2, ix - 12, iy - 12, 24, 2.6f, fg);
    } else if (icon == 6) { pl_dashes(c, ix, iy, 9, fg); fh_fill_disc(c, ix, iy, 4, fg); }
    else if (icon == 5) { fh_ring(c, ix - 3, iy - 3, 8, 11, fg); fh_line_aa(c, (ix + 4) * FH_Q4, (iy + 4) * FH_Q4, (ix + 12) * FH_Q4, (iy + 12) * FH_Q4, 4 * FH_Q4, fg); }
    else if (icon == 2) {
        fh_line_aa(c, (ix - 8) * FH_Q4, (iy - 14) * FH_Q4, (ix - 8) * FH_Q4, (iy + 14) * FH_Q4, 3 * FH_Q4, fg);
        fh_fill_tri(c, (ix - 7) * FH_Q4, (iy - 13) * FH_Q4, (ix + 13) * FH_Q4, (iy - 6) * FH_Q4, (ix - 7) * FH_Q4, (iy + 1) * FH_Q4, fg);
    } else check(c, ix, iy, 1.2f, fg);
    text(c, ui, TG_FONT_STRONG, x + 70, iy, -1, label, fg);
}

static void pl_steps(fh_canvas *c, tg_ui *ui, const fh_plog_view *v) {
    for (int i = 1; i <= 3; i++) {
        const int cx = 960 + (i - 2) * 120, cy = 834;
        char b[4];
        if (i < 3) fh_fill_rect(c, cx + 24, cy - 1, 72, 3, argb(0.5f, DIM));
        if (i < v->step) { fh_fill_disc(c, cx, cy, 20, argb(0.9f, GREEN)); check(c, cx, cy, 1.2f, 0xff04101cu); continue; }
        snprintf(b, sizeof b, "%d", i);
        if (i == v->step) fh_fill_disc(c, cx, cy, 20, argb(1, CYAN)); else fh_ring(c, cx, cy, 18, 20, argb(0.5f, DIM));
        text(c, ui, TG_FONT_SMALL, cx, cy, 0, b, i == v->step ? 0xff04101cu : argb(1, DIM));
    }
}

void fh_screens_plog_lines(const fh_plog_view *v, char *now, int nn, char *hint, int nh) {
    static const char *const START[] = { "", "Pausing the meter", "Starting four chains", "Setting the gain: face the drone" };
    static const char *const STOP[] = { "", "Closing the file", "Saving capture", "Resuming the meter" };
    const int step = v->step < 1 ? 1 : v->step > 3 ? 3 : v->step;
    if (v->axes.on) {
        snprintf(now, (size_t)nn, "%s", v->axes.now);
        snprintf(hint, (size_t)nh, "%s", v->axes.hint);
        return;
    }
    if (v->map.on) {
        snprintf(now, (size_t)nn, "%s", v->map.now);
        snprintf(hint, (size_t)nh, "%s", v->map.hint);
        return;
    }
    if (v->find) {
        if (v->find == FH_FIND_NOLEVELS) {
            snprintf(now, (size_t)nn, "No levels");
            snprintf(hint, (size_t)nh, "Find needs the hunt's radio levels. Back ends it");
        } else if (v->find == FH_FIND_BASE) {
            snprintf(now, (size_t)nn, "Hold still");
            snprintf(hint, (size_t)nh, "Learning the levels for 2 s, nothing covered");
        } else if (v->find_chain < 0) {
            snprintf(now, (size_t)nn, "Cover one spot");
            snprintf(hint, (size_t)nh, "A hand over one spot for 5 s, or fold one antenna");
        } else {
            snprintf(now, (size_t)nn, "A%d  %+d dB", v->find_chain, -iround(v->drop[v->find_chain]));
            snprintf(hint, (size_t)nh, "Write down the spot. OK starts again");
        }
        return;
    }
    switch (v->state) {
    case FH_PLOG_READY:
        snprintf(now, (size_t)nn, "%s", v->imu_hz ? "Face it, OK" : "No tracker");
        snprintf(hint, (size_t)nh, "Uses the held channel and width. Options sets the next log");
        break;
    case FH_PLOG_BLOCKED:
        snprintf(now, (size_t)nn, "%s", fh_plog_why_word(v->why));
        snprintf(hint, (size_t)nh, "%s. Back leaves", fh_plog_why_fix(v->why));
        break;
    case FH_PLOG_STARTING:
        snprintf(now, (size_t)nn, "Starting");
        snprintf(hint, (size_t)nh, "%s", START[step]);
        break;
    case FH_PLOG_REC:
        snprintf(now, (size_t)nn, "%s", v->imu_stale ? "No tracker" : v->no_signal ? "No signal" :
                 pl_uncertain(&v->arrow) ? "Sweep 60 each side of the target" : "Recording");
        if (!v->sel) snprintf(hint, (size_t)nh, "%sOK: %s%s. Right, OK stops", v->autorun ? "Automatic log. " : "", FH_MARK[v->mark_kind],
                              v->mark_kind && !(v->mark_kind % 2) ? "" : ". Up changes mark");
        else snprintf(hint, (size_t)nh, "%s", v->sel == 1 ? "OK stops the log" : "OK maps antennas");
        break;
    case FH_PLOG_STOPPING:
        snprintf(now, (size_t)nn, "Saving");
        snprintf(hint, (size_t)nh, "%s", STOP[step]);
        break;
    case FH_PLOG_SAVED:
        snprintf(now, (size_t)nn, "Saved: %02d:%02d, %.1f MB", v->t_s / 60, v->t_s % 60, (double)v->size_mb);
        snprintf(hint, (size_t)nh, "%d segment%s, %d flips, %.0f ms lost. %s", v->seg, v->seg == 1 ? "" : "s", v->flips,
                 v->lost / 15360.0, v->sel ? "Back: the hunt" : v->imu_hz ? "Face it, OK" : "No tracker");
        break;
    default:
        snprintf(now, (size_t)nn, "%s%s", fh_plog_why_word(v->why), v->sel ? "" : v->imu_hz ? ". Face it, OK" : ". No tracker");
        snprintf(hint, (size_t)nh, "%s", fh_plog_why_fix(v->why));
        break;
    }
}

static int pl_btn_icon(const char *w) {
    return !strcmp(w, "Start") || !strcmp(w, "New log") || !strcmp(w, "Retry") ? 0 : !strcmp(w, "Stop") || !strcmp(w, "Skip") ? 1
         : !strcmp(w, "Mark") ? 2 : !strcmp(w, "Again") || !strcmp(w, "Redo") ? 4 : !strcmp(w, "Find") ? 5 : !strcmp(w, "Map") ? 6
         : !strcmp(w, "Axes") ? 7 : !strcmp(w, "Wrong") ? 8 : 3;
}

static void pl_buttons(fh_canvas *c, tg_ui *ui, const char *const *b, int n, int sel) {
    for (int i = 0; i < n; i++) pl_button(c, ui, 960 - n * 125 + 10 + i * 250, b[i], pl_btn_icon(b[i]), i == sel);
}

static void pl_map_keys(fh_canvas *c, tg_ui *ui, const fh_amap_view *m) {
    pl_buttons(c, ui, m->btn, m->nbtn, m->sel);
    const float *col = TEXT;
    if (m->summary) col = m->placed == 4 ? GREEN : AMBER;
    else if (!strcmp(m->now, "Go closer") || !strcmp(m->now, "Step back")) col = AMBER;
    text(c, ui, TG_FONT_TITLE, 960, 916, 0, m->now, argb(1, col));
    text(c, ui, TG_FONT_BODY, 960, 966, 0, m->hint, argb(1, DIM));
}

static void pl_axes_keys(fh_canvas *c, tg_ui *ui, const fh_axes_view *x) {
    pl_buttons(c, ui, x->btn, x->nbtn, x->sel);
    const float *col = TEXT, *hcol = DIM;
    if (x->summary) { col = x->passed == 3 ? GREEN : RED; if (strstr(x->hint, "Power off")) hcol = RED; }
    else if (x->phase == FH_AP_STUCK) col = AMBER;
    text(c, ui, TG_FONT_TITLE, 960, 916, 0, x->now, argb(1, col));
    text(c, ui, TG_FONT_BODY, 960, 966, 0, x->hint, argb(1, hcol));
}

static void pl_keys(fh_canvas *c, tg_ui *ui, const fh_plog_view *v) {
    static const char *const READY[5] = { "Start", "Find", "Map", "Axes", "Options" }, *const BLOCKED[3] = { "Find", "Map", "Axes" },
                             *const FIND[2] = { "Again", "Done" }, *const REC[3] = { "Mark", "Stop", "Map" };
    if (v->editing) {
        char line[96];
        snprintf(line, sizeof line, "%d / %d    %s: %d", v->sel + 1, PH_COUNT, phase_fields[v->sel].label, v->option);
        text(c, ui, TG_FONT_TITLE, 960, 852, 0, line, argb(1, CYAN));
        text(c, ui, TG_FONT_BODY, 960, 932, 0, v->save_error ? "Save failed. OK retries" : "Up/down selects. Left/right changes. OK saves. Back cancels", argb(1, TEXT));
        return;
    }
    if (v->axes.on) { pl_axes_keys(c, ui, &v->axes); return; }
    if (v->map.on) { pl_map_keys(c, ui, &v->map); return; }
    switch (v->state) {
    case FH_PLOG_READY:
        if (v->find) pl_buttons(c, ui, FIND, 2, v->sel);
        else pl_buttons(c, ui, READY, 5, v->sel);
        break;
    case FH_PLOG_BLOCKED:
        if (v->find) pl_buttons(c, ui, FIND, 2, v->sel);
        else pl_buttons(c, ui, BLOCKED, 3, v->sel);
        break;
    case FH_PLOG_REC: pl_buttons(c, ui, REC, 3, v->sel); break;
    case FH_PLOG_SAVED: pl_button(c, ui, 720, "New log", 0, v->sel == 0); pl_button(c, ui, 970, "Done", 3, v->sel == 1); break;
    case FH_PLOG_FAILED: pl_button(c, ui, 720, "Retry", 0, v->sel == 0); pl_button(c, ui, 970, "Done", 3, v->sel == 1); break;
    case FH_PLOG_STARTING: case FH_PLOG_STOPPING: pl_steps(c, ui, v); break;
    default: break;
    }
    char now[96], hint[160];
    fh_screens_plog_lines(v, now, sizeof now, hint, sizeof hint);
    const float *col = TEXT, *hcol = DIM;
    if (v->find) col = v->find_chain >= 0 ? AMBER : TEXT;
    else if (v->state == FH_PLOG_BLOCKED) col = AMBER;
    else if (v->state == FH_PLOG_REC) col = v->imu_stale || v->no_signal || pl_uncertain(&v->arrow) ? AMBER : GREEN;
    else if (v->state == FH_PLOG_SAVED) { col = GREEN; if (v->seg > 1 || v->flips || v->lost) hcol = AMBER; }
    else if (v->state == FH_PLOG_FAILED) { col = RED; hcol = AMBER; }
    text(c, ui, TG_FONT_TITLE, 960, 916, 0, now, argb(1, col));
    text(c, ui, TG_FONT_BODY, 960, 966, 0, hint, argb(1, hcol));
}

void fh_screens_plog(fh_canvas *c, tg_ui *ui, const fh_plog_view *view, int part, double t_s) {
    /* drawn from the values fh_screens_plog_key hashes, so a part redrawn later looks as it would have then */
    fh_plog_view q = *view;
    const fh_plog_view *v = &q;
    for (int i = 0; i < 4; i++) { q.ant_db[i] = (float)iround(q.ant_db[i]); q.drop[i] = (float)iround(q.drop[i]); }
    for (int i = 0; i < 3; i++) { q.ph[i] = (float)iround(q.ph[i] * 10) / 10; q.co[i] = iround(q.co[i] * 36) / 36.0f; }
    q.yaw = (float)iround(q.yaw); q.pitch = (float)iround(q.pitch); q.roll = (float)iround(q.roll);
    switch (part) {
    case FH_PL_TITLE: text(c, ui, TG_FONT_STRONG, 170, 128, -1, v->axes.on ? "Axes check" : v->map.on ? "Map antennas" : "Phase log", argb(1, CYAN)); break;
    case FH_PL_CHIP: pl_chip(c, ui, v, t_s); break;
    case FH_PL_FACTS: pl_facts(c, ui, v); break;
    case FH_PL_MAP: pl_map(c, ui, v); break;
    case FH_PL_ROW: pl_row_draw(c, ui, v); break;
    case FH_PL_DIALS: pl_dials(c, ui, v); break;
    case FH_PL_YAW: case FH_PL_PITCH: case FH_PL_ROLL: pl_head(c, ui, v, part - FH_PL_YAW); break;
    case FH_PL_KEYS: pl_keys(c, ui, v); break;
    default: break;
    }
}
