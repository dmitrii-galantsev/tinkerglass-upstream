// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_screens.h"
#include <math.h>
#include <stdio.h>

#define DEG ((float)(M_PI / 180))
#define GAP_DEG 1.1f
#define RATE_MAX 90.0f
#define RATE_WARN 45.0f

static const int BANDS[3][2] = { { 70, 140 }, { 140, 250 }, { 250, 320 } };
static const float CAL_COL[5][3] = { { 0, 0, 0 }, { 30, 80, 190 }, { 35, 135, 255 }, { 40, 215, 255 }, { 150, 245, 255 } };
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
    if (el >= 15) return BANDS[0][0] + (90 - fminf(el, 90)) / 75 * (BANDS[0][1] - BANDS[0][0]);
    if (el >= -15) return BANDS[1][0] + (15 - el) / 30 * (BANDS[1][1] - BANDS[1][0]);
    return BANDS[2][0] + (-15 - fmaxf(el, -90)) / 75 * (BANDS[2][1] - BANDS[2][0]);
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

static void ring(fh_canvas *c, const fh_hud_in *in) {
    static const float LINE_DONE[3] = { 220, 255, 255 }, LINE[3] = { 110, 160, 200 };
    float ea[FH_CAL_SECTORS][2], eb[FH_CAL_SECTORS][2];
    float fill[3][FH_CAL_SECTORS][4];
    int full[3][FH_CAL_SECTORS];
    for (int s = 0; s < FH_CAL_SECTORS; s++) {
        float a = (s * 15 - 7.5f + GAP_DEG) * DEG, b = (s * 15 + 7.5f - GAP_DEG) * DEG;
        ea[s][0] = sinf(a); ea[s][1] = -cosf(a);
        eb[s][0] = sinf(b); eb[s][1] = -cosf(b);
        for (int band = 0; band < 3; band++) {
            float l = clampf(in->cal.looks[band * FH_CAL_SECTORS + s], 0, 4);
            int step = (int)floorf(l);
            float frac = l - step, *f = fill[band][s];
            full[band][s] = step >= 4;
            if (step >= 4) { f[0] = CAL_COL[4][0]; f[1] = CAL_COL[4][1]; f[2] = CAL_COL[4][2]; f[3] = 0.95f; continue; }
            const float *lo = CAL_COL[step > 1 ? step : 1], *hi = CAL_COL[step + 1 < 4 ? step + 1 : 4];
            float t = step == 0 ? 0 : frac;
            for (int i = 0; i < 3; i++) f[i] = lo[i] + (hi[i] - lo[i]) * t;
            f[3] = step == 0 ? (frac > 0 ? 0.15f + 0.35f * frac : 0) : 0.4f + 0.1f * step;
        }
    }
    const int R = BANDS[2][1] + 1;
    int x0 = FH_CAL_CX - R, x1 = FH_CAL_CX + R, y0 = FH_CAL_CY - R, y1 = FH_CAL_CY + R;
    if (x0 < c->cx0) x0 = c->cx0;
    if (y0 < c->cy0) y0 = c->cy0;
    if (x1 > c->cx1) x1 = c->cx1;
    if (y1 > c->cy1) y1 = c->cy1;
    for (int y = y0; y < y1; y++) {
        float dy = y + 0.5f - FH_CAL_CY;
        for (int x = x0; x < x1; x++) {
            float dx = x + 0.5f - FH_CAL_CX, r2 = dx * dx + dy * dy;
            if (r2 < (BANDS[0][0] - 1) * (BANDS[0][0] - 1) || r2 > R * R) continue;
            float r = sqrtf(r2);
            int band = r < BANDS[0][1] ? 0 : r < BANDS[1][1] ? 1 : 2;
            int s = (int)(fh_atan2_ang(iround(dx * 16), iround(dy * 16)) * (360.f / FH_ANG_TURN) + 7.5f) / 15 %
                    FH_CAL_SECTORS;
            float da = ea[s][0] * dy - ea[s][1] * dx, db = dx * eb[s][1] - dy * eb[s][0];
            float dr = fminf(r - (BANDS[band][0] + 2), (BANDS[band][1] - 2) - r);
            float d = fminf(fminf(da, db), dr);
            if (d < -1.5f) continue;
            const float *f = fill[band][s];
            pm p = { 0, 0, 0, 0 };
            if (f[3] > 0) over(&p, f, f[3] * clampf(d + 0.5f, 0, 1));
            float cs = clampf(1.5f - fabsf(d), 0, 1);
            if (cs > 0) over(&p, full[band][s] ? LINE_DONE : LINE, (full[band][s] ? 0.8f : 0.38f) * cs);
            if (p.a > 0.002f) {
                float col[3] = { p.r / p.a, p.g / p.a, p.b / p.a };
                fh_blend_px_in(c, x, y, argb(p.a, col));
            }
        }
    }
    fh_cv_mark(c, FH_CAL_CX - R, FH_CAL_CY - R, 2 * R, 2 * R);
}

static void head_icon(fh_canvas *c, const fh_hud_in *in, float k) {
    static const float DISC[3] = { 8, 16, 28 }, EDGE[3] = { 200, 230, 250 }, TICK[3] = { 235, 248, 255 };
    for (int i = 0; i < 4; i++) {
        float v = clampf((in->ant_db[i] + 95) / 65, 0, 1);
        int lit = i == in->best;
        arc_deg(c, FH_CAL_CX, FH_CAL_CY, iround(26 * k), iround((34 + 12 * v) * k), ANT_AZ[i] - 25, ANT_AZ[i] + 25,
                argb(lit ? 1 : 0.4f, ANT_COL[i]));
    }
    int r = iround(19 * k);
    fh_fill_disc(c, FH_CAL_CX, FH_CAL_CY, r, argb(0.95f, DISC));
    fh_ring(c, FH_CAL_CX, FH_CAL_CY, r - 1, r + 2, argb(0.9f, EDGE));
    fh_line_aa(c, FH_CAL_CX * FH_Q4, (FH_CAL_CY - r) * FH_Q4, FH_CAL_CX * FH_Q4, iround((FH_CAL_CY - 25 * k) * FH_Q4),
               4 * FH_Q4, argb(0.95f, TICK));
}

static void chip(fh_canvas *c, tg_ui *ui, const fh_hud_in *in, float total, int done) {
    static const float PIP_OFF[3] = { 127, 155, 176 };
    static const float LEARN[2][4] = { { 15.5f, 1.5f, 15.5f, 5.2f }, { 15.5f, 5.2f, 19.2f, 5.2f } };
    plate(c, ui, 1344, 106, 400, 56, 14);
    const float *ic = done ? GREEN : CYAN;
    float k = 40.f / 24;
    int ix = 1358, iy = 114;
    /* the learn icon: an arc of radius 8 around (12, 12) from 0 to 296 degrees on screen, its head, a dot */
    arc_deg(c, iround(ix + 12 * k), iround(iy + 12 * k), iround(8 * k - 1.8f), iround(8 * k + 1.8f), 90, 90 + 296,
            argb(1, ic));
    icon_segs(c, LEARN, 2, ix, iy, 40, 2.2f, argb(1, ic));
    fh_fill_disc(c, iround(ix + 12 * k), iround(iy + 12 * k), iround(2 * k), argb(1, ic));
    for (int i = 0; i < 4; i++)
        fh_fill_disc(c, 1432 + i * 30, 134, 8, i < (in->cal.turn ? in->cal.turn : 1) ? argb(0.95f, CYAN) : argb(0.25f, PIP_OFF));
    char b[16];
    snprintf(b, sizeof b, "%d%%", iround(total * 100));
    text(c, ui, TG_FONT_STRONG, 1726, 134, 1, b, argb(1, done ? GREEN : TEXT));
}

static void band_rows(fh_canvas *c, tg_ui *ui, const float band[3]) {
    static const float UP[2][4] = { { 12, 21, 12, 7 }, { 5, 13, 12, 6 } }, UP2[1][4] = { { 12, 6, 19, 13 } };
    static const float LEVEL[3][4] = { { 3, 12, 21, 12 }, { 3, 8, 3, 16 }, { 21, 8, 21, 16 } };
    static const float DOWN[3][4] = { { 12, 3, 12, 17 }, { 5, 11, 12, 18 }, { 12, 18, 19, 11 } };
    uint32_t dim = argb(1, DIM);
    for (int i = 0; i < 3; i++) {
        int y = 400 + i * 80;
        if (i == 0) { icon_segs(c, UP, 2, 1500, y - 20, 40, 2.2f, dim); icon_segs(c, UP2, 1, 1500, y - 20, 40, 2.2f, dim); }
        if (i == 1) icon_segs(c, LEVEL, 3, 1500, y - 20, 40, 2.2f, dim);
        if (i == 2) icon_segs(c, DOWN, 3, 1500, y - 20, 40, 2.2f, dim);
        char b[8];
        snprintf(b, sizeof b, "%d", iround(band[i] * 100));
        text(c, ui, TG_FONT_STRONG, 1560, y, -1, b, argb(1, band[i] >= 1 ? GREEN : TEXT));
    }
}

/* design 3.1, step 5: pass and usable thresholds; lower is better for the first two */
static void scores(fh_canvas *c, tg_ui *ui, const fh_hud_in *in) {
    struct { const char *label, *fmt; float v, pass, usable; int lower; } row[5] = {
        { "Fit", "%.1f dB", in->cal.resid, 2.5f, 4, 1 },
        { "Split", "%.1f dB", in->cal.split, 2, 3, 1 },
        { "Spread", "%.1f dB", in->cal.discr, 3, 1.5f, 0 },
        { "Front/back", "%.0f dB", in->cal.fb, 8, 5, 0 },
        { "Cover", "%.0f%%", in->cal.cover, 85, 60, 0 },
    };
    for (int i = 0; i < 5; i++) {
        int y = 660 + i * 40;
        float v = row[i].v;
        int ok = row[i].lower ? v <= row[i].pass : v >= row[i].pass;
        int usable = row[i].lower ? v <= row[i].usable : v >= row[i].usable;
        char b[24];
        snprintf(b, sizeof b, row[i].fmt, v);
        text(c, ui, TG_FONT_SMALL, 1500, y, -1, row[i].label, argb(1, DIM));
        text(c, ui, TG_FONT_SMALL, 1740, y, 1, b, argb(1, ok ? GREEN : usable ? TEXT : AMBER));
    }
    const char *w = in->cal.verdict == FH_CAL_PASS ? "Pass" : in->cal.verdict == FH_CAL_USABLE ? "Usable" : "Failed";
    const float *col = in->cal.verdict == FH_CAL_PASS ? GREEN : in->cal.verdict == FH_CAL_USABLE ? TEXT : RED;
    text(c, ui, TG_FONT_STRONG, 1500, 870, -1, w, argb(1, col));
}

static void rate_bar(fh_canvas *c, tg_ui *ui, float rate) {
    static const float WHITE[3] = { 255, 255, 255 };
    const int x = 660, y = 900, w = 600, h = 24;
    plate(c, ui, x, y, w, h, 12);
    int fw = iround(clampf(rate / RATE_MAX, 0, 1) * (w - 8));
    const float *col = rate > RATE_WARN ? AMBER : CYAN;
    if (fw > 0) fh_fill_rrect(c, x + 4, y + 4, fw, h - 8, fw < 16 ? fw / 2 : 8, argb(1, col));
    fh_fill_rect(c, x + 4 + (w - 8) / 2 - 2, y + 1, 4, h - 2, argb(0.9f, WHITE));
    char b[8];
    snprintf(b, sizeof b, "%d", iround(rate));
    text(c, ui, TG_FONT_STRONG, x + w + 22, y + h / 2, -1, b, argb(1, rate > RATE_WARN ? AMBER : DIM));
}

void fh_screens_cal(fh_canvas *c, tg_ui *ui, const fh_hud_in *in, double t_s) {
    static const float CHEV_L[2][4] = { { 15.5f, 4.5f, 8, 12 }, { 8, 12, 15.5f, 19.5f } };
    static const float CHEV_R[2][4] = { { 8.5f, 4.5f, 16, 12 }, { 16, 12, 8.5f, 19.5f } };
    static const float FIX[4][4] = { { 12, 1.5f, 12, 6 }, { 12, 18, 12, 22.5f }, { 1.5f, 12, 6, 12 }, { 18, 12, 22.5f, 12 } };
    static const float LINE[3] = { 200, 235, 255 }, WHITE[3] = { 255, 255, 255 };
    float band[3];
    for (int b = 0; b < 3; b++) {
        int n = 0;
        for (int s = 0; s < FH_CAL_SECTORS; s++) n += in->cal.looks[b * FH_CAL_SECTORS + s] >= 4;
        band[b] = n / (float)FH_CAL_SECTORS;
    }
    float total = (band[0] + band[1] + band[2]) / 3;
    int done = band[1] >= 1 && (band[0] + band[2]) / 2 >= 0.85f;

    chip(c, ui, in, total, done);
    ring(c, in);
    fh_line_aa(c, FH_CAL_CX * FH_Q4, (FH_CAL_CY - BANDS[0][0] + 10) * FH_Q4, FH_CAL_CX * FH_Q4,
               (FH_CAL_CY - BANDS[2][1] - 18) * FH_Q4, 3 * FH_Q4, argb(0.5f, LINE));
    head_icon(c, in, 1.6f);

    float br = fh_cal_el_to_r(in->cal.beacon_el), ba = in->cal.beacon_az * DEG;
    int bx = iround(FH_CAL_CX + sinf(ba) * br), by = iround(FH_CAL_CY - cosf(ba) * br);
    float pulse = 0.5f + 0.5f * sinf((float)t_s * 5);
    int pr = iround(20 + 5 * pulse);
    fh_ring(c, bx, by, pr - 2, pr + 2, argb(0.5f + 0.4f * pulse, AMBER));
    fh_fill_disc(c, bx, by, 10, argb(1, AMBER));
    fh_fill_disc(c, bx, by, 8, argb(1, WHITE));

    float best = 1e9f;
    for (int s = 0; s < FH_CAL_SECTORS; s++) {
        if (in->cal.looks[FH_CAL_SECTORS + s] >= 4) continue;
        float off = wrap180(s * 15 - in->cal.beacon_az);
        if (fabsf(off) < fabsf(best)) best = off;
    }
    if (best < 1e8f && !done) {
        int right = best < 0;
        for (int i = 0; i < 3; i++) {
            float al = 0.3f + 0.7f * fmaxf(0, sinf((float)t_s * 6 - i * 0.9f));
            float x = right ? FH_CAL_CX + 338 + i * 20 : FH_CAL_CX - 338 - i * 20;
            icon_segs(c, right ? CHEV_R : CHEV_L, 2, x - 28, FH_CAL_CY - 28, 56, 2.8f, argb(al, CYAN));
        }
    } else if (done) {
        float k = 56.f / 24, x = FH_CAL_CX + 350, y = FH_CAL_CY - 28;
        fh_ring(c, iround(x + 12 * k), iround(y + 12 * k), iround(5.5f * k - 3), iround(5.5f * k + 3), argb(1, GREEN));
        fh_fill_disc(c, iround(x + 12 * k), iround(y + 12 * k), iround(2 * k), argb(1, GREEN));
        icon_segs(c, FIX, 4, x, y, 56, 2.6f, argb(1, GREEN));
    }

    band_rows(c, ui, band);
    if (in->cal.verdict != FH_CAL_TURNING) scores(c, ui, in);
    rate_bar(c, ui, in->cal.rate_dps);
}
