/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef BADGE_H
#define BADGE_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tg_status.h"
#include "../../lib/ui/icons.h"

typedef enum { BADGE_SHOW_ALL = 0, BADGE_SHOW_ACTIVE, BADGE_SHOW_OFF } badge_show;

typedef struct {
    int glyph, tone, count, level;     /* count -1: none; level: the signal glyph's bars */
    int slot;                          /* 0: a pill; from 1: a reading, in the look of DJI's readouts */
    char reading[8];
} badge_pill;

#define BADGE_SLOTS (TG_STATUS_BADGE_MAX + TG_STATUS_BADGE_READINGS)

typedef struct {
    badge_pill p[BADGE_SLOTS];
    int n, pills, slots;               /* of the n; reading slots declared so far, shown or not */
} badge_state;

typedef struct {
    const char *id, *file;
    char glyph[TG_HOME_PILLS][16];
    int order, n;
} badge_decl;

/* Mods whose pills the badge reads, lowest Home order first. More than the badge's four pills:
 * show active drops idle ones, so a later mod's coloured pill must still be read. */
#define BADGE_SOURCES_MAX 32

static inline int badge_declarations(char *text, badge_decl out[BADGE_SOURCES_MAX]) {
    badge_decl home = {0};
    int n = 0;
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *cols[5];
        int k = 0;
        do cols[k++] = strsep(&line, "\t"); while (line && k < 5);
        if (!strcmp(cols[0], "mod")) home.id = NULL;
        if (!strcmp(cols[0], "home") && k == 5)
            home = (badge_decl){ .id = cols[1], .order = atoi(cols[2]), .file = cols[4] };
        if (k != 3 || strcmp(cols[0], "pills") || !home.id || strcmp(cols[1], home.id)) continue;
        char *glyph = cols[2];
        while (glyph && home.n < TG_HOME_PILLS)
            snprintf(home.glyph[home.n++], sizeof home.glyph[0], "%s", strsep(&glyph, "|"));
        int at = n;
        while (at && out[at - 1].order > home.order) at--;
        if (at == BADGE_SOURCES_MAX) continue;
        if (n < BADGE_SOURCES_MAX) n++;
        for (int i = n - 1; i > at; i--) out[i] = out[i - 1];
        out[at] = home;
    }
    return n;
}

/* A grey reading is an old one, still worth seeing; a grey pill is off. */
static inline int badge_slot_on(badge_show show, const badge_pill *p) {
    if (p->slot) return show != BADGE_SHOW_OFF;
    return show == BADGE_SHOW_ALL || (show == BADGE_SHOW_ACTIVE && p->tone != TG_TONE_GREY);
}

/* one mod's pills, in Home order: what its live status writes, else its declared glyphs in grey.
 * st is NULL while the mod writes no live status. Pills that show leaves out take no slot, so
 * idle mods cannot crowd out a coloured pill; neither does one the mod writes as `pill=- ...`.
 * A pill declared "-" is a reading. It has a slot of its own, empty while the mod has nothing to say. */
static inline void badge_add(badge_state *s, const char decl[][16], int ndecl, const tg_status *st, badge_show show) {
    for (int i = 0; i < ndecl; i++) {
        const tg_status_pill *live = st && i < st->npill ? &st->pill[i] : NULL;
        int slot = strcmp(decl[i], "-") ? 0 : ++s->slots;
        const char *glyph = live && *live->glyph ? live->glyph : decl[i];
        if (!strcmp(glyph, "-")) continue;
        badge_pill p = { .glyph = tg_ui_icon_named(glyph),
                         .tone = live ? live->tone : TG_TONE_GREY, .count = live ? live->count : -1, .slot = slot };
        p.level = live && p.glyph == TG_ICON_SIGNAL ? live->level : 0;
        if (live) memcpy(p.reading, live->reading, sizeof p.reading);
        if (!badge_slot_on(show, &p)) continue;
        if (slot ? slot > TG_STATUS_BADGE_READINGS : s->pills == TG_STATUS_BADGE_MAX) continue;
        s->pills += !slot;
        s->p[s->n++] = p;
    }
}

static inline int badge_same(const badge_state *a, const badge_state *b) {
    return a->n == b->n && !memcmp(a->p, b->p, sizeof a->p[0] * (size_t)a->n);
}

static inline badge_show badge_show_of(const char *v) {
    return !v ? BADGE_SHOW_ALL : !strcmp(v, "off") ? BADGE_SHOW_OFF : !strcmp(v, "active") ? BADGE_SHOW_ACTIVE : BADGE_SHOW_ALL;
}

static const uint32_t badge_fill[] = { 0xa0161c1eu, 0xff3ec46du, 0xffffb020u, 0xffe5484du, 0xff3b8cf6u };
#define BADGE_INK 0xff0a1012u
#define BADGE_MUTED 0xff8a979au
#define BADGE_EDGE 0xff4c585bu

#define BADGE_GAP 8
#define BADGE_PAD 10
#define BADGE_GLYPH 36
#define BADGE_DIGIT 14

static inline void badge_put(uint32_t *o, int w, int h, int x, int y, uint32_t argb, unsigned cov) {
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    unsigned a = ((argb >> 24) * cov + 127) / 255;
    if (!a) return;
    uint32_t d = o[(size_t)y * w + x];
    unsigned ia = 255 - a, out = a + ((d >> 24) * ia + 127) / 255;
    unsigned r = (((argb >> 16) & 255) * a + ((d >> 16) & 255) * ia + 127) / 255;
    unsigned g = (((argb >> 8) & 255) * a + ((d >> 8) & 255) * ia + 127) / 255;
    unsigned b = ((argb & 255) * a + (d & 255) * ia + 127) / 255;
    o[(size_t)y * w + x] = out << 24 | r << 16 | g << 8 | b;
}

static inline void badge_rect(uint32_t *o, int w, int h, int x0, int y0, int x1, int y1, uint32_t c) {
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) badge_put(o, w, h, x, y, c, 255);
}

static inline unsigned badge_round_cov(int px, int py, int x0, int y0, int x1, int y1, int r) {
    int in = 0;
    for (int sy = 0; sy < 4; sy++)
        for (int sx = 0; sx < 4; sx++) {
            int X = px * 8 + sx * 2 + 1, Y = py * 8 + sy * 2 + 1;
            int cx = X < (x0 + r) * 8 ? (x0 + r) * 8 : X > (x1 - r) * 8 ? (x1 - r) * 8 : X;
            int cy = Y < (y0 + r) * 8 ? (y0 + r) * 8 : Y > (y1 - r) * 8 ? (y1 - r) * 8 : Y;
            in += (X - cx) * (X - cx) + (Y - cy) * (Y - cy) <= r * r * 64;
        }
    return (unsigned)in * 255 / 16;
}

static inline void badge_pill_fill(uint32_t *o, int w, int h, int x0, int y0, int x1, int y1, int r, uint32_t c) {
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            int corner = (x < x0 + r || x >= x1 - r) && (y < y0 + r || y >= y1 - r);
            unsigned cov = corner ? badge_round_cov(x, y, x0, y0, x1, y1, r) : 255;
            if (cov) badge_put(o, w, h, x, y, c, cov);
        }
}

static inline void badge_pill_edge(uint32_t *o, int w, int h, int x0, int y0, int x1, int y1, int r, int t, uint32_t c) {
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            unsigned outer = badge_round_cov(x, y, x0, y0, x1, y1, r);
            unsigned inner = x >= x0 + t && x < x1 - t && y >= y0 + t && y < y1 - t
                           ? badge_round_cov(x, y, x0 + t, y0 + t, x1 - t, y1 - t, r - t) : 0;
            if (outer > inner) badge_put(o, w, h, x, y, c, outer - inner);
        }
}

static const uint8_t badge_digits[10][5] = {
    { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 7, 1, 7 }, { 5, 5, 7, 1, 1 },
    { 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 }, { 7, 1, 2, 2, 2 }, { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 },
};

static inline void badge_digit(uint32_t *o, int w, int h, int x0, int y0, int d, int scale, uint32_t c) {
    for (int r = 0; r < 5; r++)
        for (int b = 0; b < 3; b++)
            if (badge_digits[d][r] & (4 >> b))
                badge_rect(o, w, h, x0 + b * scale, y0 + r * scale, x0 + (b + 1) * scale, y0 + (r + 1) * scale, c);
}

static inline int badge_ndigits(int v) {
    return v >= 100 ? 3 : v >= 10 ? 2 : 1;
}

/* ---- readings: an icon and a value in the look of DJI's battery readouts, without a pill ---- */

#define BADGE_READ_ICON 34
#define BADGE_READ_SPACE 8              /* from the icon to the value */
#define BADGE_READ_GAP 10               /* right of a slot */
#define BADGE_READ_VALUE 78             /* "100%", the widest: every slot has this room, so that no icon moves */
#define BADGE_READ_TOP 9                /* DJI's digits: y 983 to 1005 */
#define BADGE_READ_PEN 2.6f
#define BADGE_READ_PAD 3                /* round everything, for the outline */
#define BADGE_READ_W (2 * BADGE_READ_PAD + BADGE_READ_ICON + BADGE_READ_SPACE + BADGE_READ_VALUE)

/* Pen strokes on a grid 4 wide and 6 high, two digits a point, a space lifts the pen. */
typedef struct { char ch; int w; const char *path; } badge_char;    /* w: pixels between the outer strokes' middles */
static inline const badge_char *badge_char_of(char ch) {
    static const badge_char chars[] = {
        { '0', 10, "103041453616050110" }, { '1', 10, "012026 0646" }, { '2', 10, "01103041420646" },
        { '3', 10, "01103041423313 334445361605" }, { '4', 10, "36300444" }, { '5', 10, "400003334445361605" },
        { '6', 10, "4130100105163645443303" }, { '7', 10, "004016" },
        { '8', 10, "13020110304142331304051636454433" }, { '9', 10, "0516364541301001021343" },
        { '.', 0, "0606" }, { '%', 13, "0101 4006 4545" }, { 'V', 11, "002640" },
    };
    for (size_t i = 0; i < sizeof chars / sizeof *chars; i++)
        if (chars[i].ch == ch) return &chars[i];
    return NULL;
}

/* A letter behind a digit is a unit: DJI sets it off. */
static inline int badge_char_gap(char before, char ch) {
    if (!before) return 0;
    return before >= '0' && before <= '9' && (ch == 'V' || ch == '%') ? 7 : 4;
}

static inline int badge_pen(float x, float y, const char *path, float sx) {
    const float sy = (22 - 2 * BADGE_READ_PEN) / 6;
    for (const char *a = path; a[0] && a[1] && a[2]; a += a[2] == ' ' ? 3 : 2) {
        if (a[2] == ' ') continue;
        float x0 = (a[0] - '0') * sx, y0 = (a[1] - '0') * sy, dx = (a[2] - '0') * sx - x0, dy = (a[3] - '0') * sy - y0;
        float len = dx * dx + dy * dy, t = len > 0 ? ((x - x0) * dx + (y - y0) * dy) / len : 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        if (icon_d2(x - x0 - t * dx, y - y0 - t * dy) <= BADGE_READ_PEN * BADGE_READ_PEN) return 1;
    }
    return 0;
}

static inline unsigned badge_pen_cov(int px, int py, const badge_char *g) {
    int in = 0;
    for (int s = 0; s < 16; s++)
        in += badge_pen(px + (s % 4 + 0.5f) / 4 - BADGE_READ_PEN, py + (s / 4 + 0.5f) / 4 - BADGE_READ_PEN, g->path, g->w / 4.0f);
    return (unsigned)in * 255 / 16;
}

static inline void badge_read_draw(uint32_t *out, int w, int h, int x0, const badge_pill *p) {
    static const uint32_t inks[] = { 0x8cffffffu, 0xffffffffu, 0xffffb020u, 0xffff5a52u, 0xffffffffu };
    static uint8_t cov[TG_STATUS_BADGE_H][BADGE_READ_W];    /* the worker's alone */
    const uint32_t ink = inks[p->tone];
    const int top = (h - BADGE_READ_ICON) / 2;
    memset(cov, 0, sizeof cov);
    for (int y = 0; y < BADGE_READ_ICON; y++)
        for (int x = 0; x < BADGE_READ_ICON; x++)
            cov[top + y][BADGE_READ_PAD + x] = (uint8_t)icon_coverage(p->glyph, p->level, x, y, BADGE_READ_ICON);
    int at = BADGE_READ_PAD + BADGE_READ_ICON + BADGE_READ_SPACE;
    char before = 0;
    for (const char *c = p->reading; *c; c++) {
        const badge_char *g = badge_char_of(*c);
        if (!g) continue;
        at += badge_char_gap(before, *c);
        if (at + g->w + 5 > BADGE_READ_W) break;
        for (int y = 0; y < 22; y++)
            for (int x = 0; x < g->w + 5; x++) cov[BADGE_READ_TOP + y][at + x] = (uint8_t)badge_pen_cov(x, y, g);
        at += g->w + 5;
        before = *c;
    }
    /* a dark outline: white has to hold over a bright picture */
    for (int y = 0; y < h; y++)
        for (int x = 0; x < BADGE_READ_W; x++) {
            unsigned near = 0;
            for (int dy = -2; dy <= 2; dy++)
                for (int dx = -2; dx <= 2; dx++) {
                    int sx = x + dx, sy = y + dy;
                    if (dx * dx + dy * dy > 5 || sx < 0 || sy < 0 || sx >= BADGE_READ_W || sy >= h) continue;
                    if (cov[sy][sx] > near) near = cov[sy][sx];
                }
            badge_put(out, w, h, x0 + x, y, 0xff000000u, near * (ink >> 24) / 255 * 6 / 10);
            badge_put(out, w, h, x0 + x, y, ink, cov[y][x]);
        }
}

static inline int badge_slot_w(const badge_pill *p) {
    return BADGE_PAD * 2 + BADGE_GLYPH + (p->count >= 0 ? 2 + badge_ndigits(p->count) * BADGE_DIGIT : 0);
}

/* Pills are right-aligned in order in their part of the card; the leftmost that no longer fit get -1. Reading slots
 * are left of that part, the first declared next to it: neither moves the other. */
static inline void badge_slots(badge_show show, const badge_state *s, int w, int x[BADGE_SLOTS]) {
    const int part = w - TG_STATUS_BADGE_PILLS_W, end = part > 0 ? part : 0;
    int at = w;
    for (int i = s->n - 1; i >= 0; i--) {
        const badge_pill *p = &s->p[i];
        x[i] = -1;
        if (!badge_slot_on(show, p)) continue;
        if (p->slot) {
            int left = part - p->slot * (BADGE_READ_W + BADGE_READ_GAP);
            if (left >= 0) x[i] = left;
            continue;
        }
        int left = at - badge_slot_w(p);
        if (left >= end) x[i] = left;
        at = left >= end ? left - BADGE_GAP : -1;
    }
}

/* The pills are part of the GUI plane: a lease that shows the GUI (alpha above 0, as analog's 255) keeps them */
static inline int badge_blocked_by(int lease, int alpha, int busy, int popup) { return (lease && !alpha) || busy || popup; }

/* Compare only pills that can reach the bitmap; hidden, clipped or non-signal levels don't dirty it. */
static inline badge_state badge_visible(const badge_state *s, badge_show show, int width, int hidden) {
    if (hidden || show == BADGE_SHOW_OFF) return (badge_state){0};
    int x[BADGE_SLOTS];
    badge_slots(show, s, width, x);
    badge_state out = {0};
    for (int i = 0; i < s->n; i++) if (x[i] >= 0) out.p[out.n++] = s->p[i];
    return out;
}

static inline void badge_draw_glyph(uint32_t *out, int w, int h, int gx, int gy, const badge_pill *p, uint32_t ink) {
    const int size = 28;
    int left = gx + (BADGE_GLYPH - size) / 2;
    if (!p->glyph) {
        badge_pill_fill(out, w, h, left + 9, gy + 9, left + 19, gy + 19, 5, ink);
        return;
    }
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++)
            badge_put(out, w, h, left + x, gy + y, ink, icon_coverage(p->glyph, p->level, x, y, size));
}

static inline void badge_render(uint32_t *out, int w, int h, badge_show show, const badge_state *s) {
    int x[BADGE_SLOTS];
    memset(out, 0, (size_t)w * (size_t)h * 4);
    badge_slots(show, s, w, x);
    for (int i = 0; i < s->n; i++) {
        if (x[i] < 0) continue;
        const badge_pill *p = &s->p[i];
        if (p->slot) {
            badge_read_draw(out, w, h, x[i], p);
            continue;
        }
        int sw = badge_slot_w(p);
        uint32_t ink = p->tone == TG_TONE_GREY ? BADGE_MUTED : BADGE_INK;
        badge_pill_fill(out, w, h, x[i], 0, x[i] + sw, h, 10, badge_fill[p->tone]);
        if (p->tone == TG_TONE_GREY) badge_pill_edge(out, w, h, x[i], 0, x[i] + sw, h, 10, 2, BADGE_EDGE);
        int gx = x[i] + BADGE_PAD, gy = (h - 28) / 2;
        badge_draw_glyph(out, w, h, gx, gy, p, ink);
        if (p->count < 0) continue;
        int nd = badge_ndigits(p->count), dx = gx + BADGE_GLYPH + 2;
        for (int k = 0, d = p->count; k < nd; k++, d /= 10)
            badge_digit(out, w, h, dx + (nd - 1 - k) * BADGE_DIGIT, (h - 20) / 2, d % 10, 4, ink);
    }
}

#endif
