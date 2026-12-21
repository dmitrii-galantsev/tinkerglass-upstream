/*
 * tg_ui drawing: fonts (pre-rendered .tgf atlases), anti-aliased rounded
 * rectangles, text and console panes. Pure CPU on the BGRA canvas.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_internal.h"

/* ---- palette (the app's dark theme) ------------------------------------ */
static const tg_palette ORIGINAL = { .color = {
    0xff050a0bu, 0x30ffffffu, 0xffe8f1f1u, 0xffa3b5b7u,
    0xff5fd4c4u, 0xff062320u, 0xff5ab4f0u, 0xff3a4b4eu,
    0xff0b1315u, 0xff1e3f3du, 0xff091113u, 0xff101d20u,
    0xff122226u, 0xff1a2f33u, 0xff1c2d30u, 0xff123a35u,
} };

#define COLOR(role) ((ui->palette ? ui->palette : &ORIGINAL)->color[TG_PAL_##role])
#define C_BG_TOP     (ui->palette ? C_CARD : 0xff0c1416u)
#define C_BG_BOTTOM  COLOR(BG_BOTTOM)
#define C_LINE       COLOR(LINE)
#define C_TEXT       COLOR(TEXT)
#define C_MUTED      COLOR(MUTED)
#define C_ACCENT     COLOR(ACCENT)
#define C_ACCENT_INK COLOR(ACCENT_INK)
#define C_MARK_END   COLOR(MARK_END)
#define C_OFF        COLOR(OFF)
#define C_DANGER     0xffff6b6bu
#define C_FAIL       0xffe5534bu   /* the pill of a note that reports a failure */

static uint32_t mix_rgb(uint32_t a, uint32_t b, unsigned w) {
    unsigned iw = 255 - w;
    unsigned r = (((a >> 16) & 255) * iw + ((b >> 16) & 255) * w + 127) / 255;
    unsigned g = (((a >> 8) & 255) * iw + ((b >> 8) & 255) * w + 127) / 255;
    unsigned bl = ((a & 255) * iw + (b & 255) * w + 127) / 255;
    return (a & 0xff000000u) | r << 16 | g << 8 | bl;
}

void tg_ui_set_palette(tg_ui *ui, const tg_palette *palette) {
    ui->palette = palette;
    ui->pal_loaded = 0;
    ui->pal_stamp = 0;
}

static const tg_style PLAIN;
#define STYLE(field) ((ui->style ? ui->style : &PLAIN)->field)
#define STYLED(flag) (STYLE(flags) & TG_STYLE_##flag)

void tg_ui_set_style(tg_ui *ui, const tg_style *style) {
    ui->style = style;
    ui->style_loaded = 0;
    ui->pal_stamp = 0;
}

void tg_ui_set_style_ext(tg_ui *ui, const tg_style_ext *ext) {
    ui->ext = ext;
    ui->ext_loaded = 0;
    ui->pal_stamp = 0;
    ui_font_set(ui, ext ? ext->font : 0);
}

static const tg_style_ext NOEXT;
#define EXT(field) ((ui->ext ? ui->ext : &NOEXT)->field)
#define EXTED(flag) (EXT(flags) & TG_STYLEX_##flag)

/* A size from the style, or the toolkit's own where it is 0; kept within what the layout can hold. */
static int ext_size(unsigned v, int dflt, int lo, int hi) {
    if (!v) return dflt;
    if (v < (unsigned)lo) return lo;
    if (v > (unsigned)hi) return hi;
    return (int)v;
}

uint32_t tg_ui_color(const tg_ui *ui, int role) {
    if (role < 0 || role >= TG_PAL_COUNT) return 0;
    return (ui && ui->palette ? ui->palette : &ORIGINAL)->color[role];
}

int tg_ui_corner(const tg_ui *ui, int radius) {
    unsigned sq = ui && ui->style ? ui->style->square : 0;
    return sq >= 100 ? 0 : radius * (int)(100 - sq) / 100;
}

const tg_style *tg_ui_style(const tg_ui *ui) {
    return ui ? ui->style : NULL;
}

static int corner(tg_ui *ui, int r) {
    return tg_ui_corner(ui, r);
}

/* ---- fonts ------------------------------------------------------------- */

static const char *const FONT_FILES[UI_FONT_SETS][TG_FONT_COUNT] = {
    { "body.tgf", "strong.tgf", "small.tgf", "title.tgf", "mono.tgf" },
    /* no title size, to keep within the code budget: large text is the strong face; mono stays the toolkit's */
    { "humanist-body.tgf", "humanist-strong.tgf", "humanist-small.tgf", NULL, NULL },
};

static int load_font(ui_font *f, const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    rewind(fp);
    if (n < 16 || n > (4 << 20)) { fclose(fp); return -1; }
    uint8_t *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, fp) != (size_t)n) { fclose(fp); free(b); return -1; }
    fclose(fp);
    int count = b[10] | b[11] << 8;
    if (memcmp(b, "TGF1", 4) || count > (n - 16) / 20) { free(b); return -1; }
    f->blob = b;
    f->size = (size_t)n;
    f->line_h = b[6] | b[7] << 8;
    f->count = count;
    f->table = b + 16;
    f->data = f->table + count * 20;
    f->shared = 0;
    return 0;
}

int ui_fonts_load(tg_ui *ui, const char *dir) {
    snprintf(ui->font_dir, sizeof ui->font_dir, "%s", dir);
    for (int i = 0; i < TG_FONT_COUNT; i++) {
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, FONT_FILES[0][i]);
        if (load_font(&ui->fonts[0][i], p) < 0) { ui_log(ui, 'E', "font %s missing or invalid", p); return -1; }
    }
    ui->font = ui->fonts[0];
    return 0;
}

/* The font set a style asks for: set 1 is loaded when first asked for, and where it is not installed or
 * not valid the toolkit's own set stays (nothing is logged for a set that is not there: a theme may ask
 * for one a platform does not carry). */
void ui_font_set(tg_ui *ui, unsigned set) {
    if (set == 0 || set >= UI_FONT_SETS || !ui->fonts[0][0].blob) { if (ui->fonts[0][0].blob) ui->font = ui->fonts[0]; return; }
    if (!ui->font_set_tried) {
        ui->font_set_tried = 1;
        int ok = 1;
        for (int i = 0; i < TG_FONT_COUNT && ok; i++) {
            if (!FONT_FILES[set][i]) {
                ui->fonts[set][i] = i == TG_FONT_TITLE ? ui->fonts[set][TG_FONT_STRONG] : ui->fonts[0][i];
                ui->fonts[set][i].shared = 1;
                continue;
            }
            char p[512];
            snprintf(p, sizeof p, "%s/%s", ui->font_dir, FONT_FILES[set][i]);
            ok = load_font(&ui->fonts[set][i], p) == 0;
            if (ok) ui->fonts[set][i].fallback = &ui->fonts[0][i];
        }
        if (!ok) {
            for (int i = 0; i < TG_FONT_COUNT; i++) {
                if (!ui->fonts[set][i].shared) free(ui->fonts[set][i].blob);
                ui->fonts[set][i] = (ui_font){ 0 };
            }
        }
    }
    ui->font = ui->fonts[set][0].blob ? ui->fonts[set] : ui->fonts[0];
}

void ui_fonts_free(tg_ui *ui) {
    for (int s = 0; s < UI_FONT_SETS; s++)
        for (int i = 0; i < TG_FONT_COUNT; i++) {
            if (!ui->fonts[s][i].shared) free(ui->fonts[s][i].blob);
            ui->fonts[s][i].blob = NULL;
        }
    ui->font = ui->fonts[0];
}

typedef struct { uint16_t w, h; int16_t xo, yo; uint16_t adv; uint32_t off; const uint8_t *data; } glyph_t;

/* 0: found, 1: not in this face, -1: its table points outside the file */
static int glyph_in(const ui_font *f, uint32_t cp, glyph_t *g) {
    for (int i = 0; i < f->count; i++) {
        const uint8_t *e = f->table + (size_t)i * 20;
        uint32_t c = e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24;
        if (c != cp) continue;
        g->w = (uint16_t)(e[4] | e[5] << 8);
        g->h = (uint16_t)(e[6] | e[7] << 8);
        g->xo = (int16_t)(e[8] | e[9] << 8);
        g->yo = (int16_t)(e[10] | e[11] << 8);
        g->adv = (uint16_t)(e[12] | e[13] << 8);
        g->off = e[16] | e[17] << 8 | e[18] << 16 | (uint32_t)e[19] << 24;
        g->data = f->data;
        size_t size = f->size - (size_t)(f->data - f->blob);
        if (g->off > size || (size_t)g->w * g->h > size - g->off) return -1;
        return 0;
    }
    return 1;
}

/* A face without the character asks its fallback (a font set that holds only the glyphs it draws well), then
 * draws '?'. */
static int glyph(const ui_font *f, uint32_t cp, glyph_t *g) {
    for (int pass = 0; pass < 2; pass++) {
        for (const ui_font *face = f; face; face = face->fallback) {
            int r = glyph_in(face, cp, g);
            if (r <= 0) return r;
        }
        cp = '?';
    }
    return -1;
}

/* next code point of a UTF-8 string (invalid bytes count as '?') */
static uint32_t utf8_next(const char **s) {
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t c = *p++;
    int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (c >= 0x80 && !more) { *s = (const char *)p; return '?'; }
    if (more) c &= 0x3f >> more;
    while (more--) {
        if ((*p & 0xc0) != 0x80) { *s = (const char *)p; return '?'; }
        c = c << 6 | (*p++ & 0x3f);
    }
    *s = (const char *)p;
    return c;
}

/* ---- pixels ------------------------------------------------------------ */

/* source over destination, both with straight alpha (the popup's canvas starts transparent) */
static inline void blend(uint32_t *d, uint32_t argb, unsigned cov) {
    unsigned a = ((argb >> 24) * cov + 127) / 255;
    if (!a) return;
    if (a == 255) { *d = argb | 0xff000000u; return; }   /* opaque source replaces the pixel */
    uint32_t s = *d;
    unsigned da = s >> 24;
    if (da == 255) {                       /* opaque destination: the common case */
        unsigned ia = 255 - a;
        unsigned r = (((argb >> 16) & 255) * a + ((s >> 16) & 255) * ia + 127) / 255;
        unsigned g = (((argb >> 8) & 255) * a + ((s >> 8) & 255) * ia + 127) / 255;
        unsigned b = ((argb & 255) * a + (s & 255) * ia + 127) / 255;
        *d = 0xff000000u | r << 16 | g << 8 | b;
        return;
    }
    unsigned dw = da * (255 - a) / 255;    /* what is left of the destination */
    unsigned oa = a + dw;
    unsigned r = (((argb >> 16) & 255) * a + ((s >> 16) & 255) * dw + oa / 2) / oa;
    unsigned g = (((argb >> 8) & 255) * a + ((s >> 8) & 255) * dw + oa / 2) / oa;
    unsigned b = ((argb & 255) * a + (s & 255) * dw + oa / 2) / oa;
    *d = oa << 24 | r << 16 | g << 8 | b;
}

void tg_ui_gradient(tg_ui *ui, uint32_t top, uint32_t bottom) {
    for (int y = 0; y < TG_UI_H; y++) {
        unsigned t = (unsigned)y * 255 / (TG_UI_H - 1);
        uint32_t c = 0xff000000u;
        for (int sh = 0; sh < 24; sh += 8) {
            unsigned a = (top >> sh) & 255, b = (bottom >> sh) & 255;
            c |= ((a * (255 - t) + b * t) / 255) << sh;
        }
        uint32_t *row = ui->px + (size_t)y * TG_UI_W;
        for (int x = 0; x < TG_UI_W; x++) row[x] = c;
    }
}

/* coverage of pixel (px,py) by a rounded rect, 0..255 (only called near corners) */
static unsigned corner_cov(int px, int py, int x, int y, int w, int h, int r) {
    float cx = px + 0.5f, cy = py + 0.5f, ox, oy;
    if (cx < x + r) ox = x + r - cx; else if (cx > x + w - r) ox = cx - (x + w - r); else ox = 0;
    if (cy < y + r) oy = y + r - cy; else if (cy > y + h - r) oy = cy - (y + h - r); else oy = 0;
    if (ox <= 0 || oy <= 0) return 255;
    float c = (float)r + 0.5f - sqrtf(ox * ox + oy * oy);
    return c <= 0 ? 0 : c >= 1 ? 255 : (unsigned)(c * 255);
}

/* A run of pixels with one coverage of 255: an opaque colour is stored as it is; a translucent one is blended once per
 * run of equal pixels below it, which on a panel is nearly the whole run. */
static void span(uint32_t *d, int n, uint32_t argb) {
    if (n <= 0 || !(argb >> 24)) return;
    if (argb >> 24 == 255) { for (int i = 0; i < n; i++) d[i] = argb; return; }
    uint32_t under = d[0], over = d[0];
    blend(&over, argb, 255);
    for (int i = 0; i < n; i++) {
        if (d[i] != under) { under = over = d[i]; blend(&over, argb, 255); }
        d[i] = over;
    }
}

/* tg_ui_rect without the style's rounding of corners: a pill stays a pill. */
static void rect_exact(tg_ui *ui, int x, int y, int w, int h, int r, uint32_t argb) {
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > TG_UI_W ? TG_UI_W : x + w, y1 = y + h > TG_UI_H ? TG_UI_H : y + h;
    /* the columns between the corners */
    int m0 = x + r < x0 ? x0 : x + r, m1 = x + w - r > x1 ? x1 : x + w - r;
    for (int py = y0; py < y1; py++) {
        uint32_t *row = ui->px + (size_t)py * TG_UI_W;
        if (py >= y + r && py < y + h - r) { span(row + x0, x1 - x0, argb); continue; }
        for (int px = x0; px < x1 && px < m0; px++) { unsigned cov = corner_cov(px, py, x, y, w, h, r); if (cov) blend(&row[px], argb, cov); }
        span(row + m0, m1 - m0, argb);
        for (int px = m1 > m0 ? m1 : m0; px < x1; px++) { unsigned cov = corner_cov(px, py, x, y, w, h, r); if (cov) blend(&row[px], argb, cov); }
    }
}

void tg_ui_rect(tg_ui *ui, int x, int y, int w, int h, int r, uint32_t argb) {
    rect_exact(ui, x, y, w, h, corner(ui, r), argb);
}

void tg_ui_outline(tg_ui *ui, int x, int y, int w, int h, int r, int t, uint32_t argb) {
    /* ring = outer rounded rect minus inner one, done per pixel near the edge */
    r = corner(ui, r);
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > TG_UI_W ? TG_UI_W : x + w, y1 = y + h > TG_UI_H ? TG_UI_H : y + h;
    int ir = r > t ? r - t : 0;
    for (int py = y0; py < y1; py++) {
        uint32_t *row = ui->px + (size_t)py * TG_UI_W;
        int edge_row = py < y + t + r || py >= y + h - t - r;
        for (int px = x0; px < x1; px++) {
            int inner = px >= x + t && px < x + w - t && py >= y + t && py < y + h - t;
            if (inner && !edge_row && px >= x + t + r && px < x + w - t - r) { px = x + w - t - r - 1; continue; }
            unsigned o = corner_cov(px, py, x, y, w, h, r);
            unsigned i = inner ? corner_cov(px, py, x + t, y + t, w - 2 * t, h - 2 * t, ir) : 0;
            unsigned cov = o > i ? o - i : 0;
            if (cov) blend(&row[px], argb, cov);
        }
    }
}

int tg_ui_line_height(tg_ui *ui, int font) {
    return font >= 0 && font < TG_FONT_COUNT ? ui->font[font].line_h : 0;
}

int tg_ui_text_width(tg_ui *ui, int font, const char *s) {
    if (font < 0 || font >= TG_FONT_COUNT || !s) return 0;
    int w = 0;
    glyph_t g;
    while (*s) if (glyph(&ui->font[font], utf8_next(&s), &g) == 0) w += g.adv;
    return w;
}

int tg_ui_text(tg_ui *ui, int font, int x, int y, const char *s, uint32_t argb) {
    if (font < 0 || font >= TG_FONT_COUNT || !s) return 0;
    const ui_font *f = &ui->font[font];
    int pen = x;
    glyph_t g;
    while (*s) {
        if (glyph(f, utf8_next(&s), &g) < 0) continue;
        const uint8_t *a = g.data + g.off;
        for (int gy = 0; gy < g.h; gy++) {
            int py = y + g.yo + gy;
            if (py < 0 || py >= TG_UI_H) continue;
            uint32_t *row = ui->px + (size_t)py * TG_UI_W;
            for (int gx = 0; gx < g.w; gx++) {
                int px = pen + g.xo + gx;
                if (px < 0 || px >= TG_UI_W) continue;
                unsigned cov = a[gy * g.w + gx];
                if (cov) blend(&row[px], argb, cov);
            }
        }
        pen += g.adv;
    }
    return pen - x;
}

/* text cut to max_w with "…" */
static int text_fit(tg_ui *ui, int font, int x, int y, const char *s, int max_w, uint32_t argb) {
    if (!s || !*s || max_w <= 0) return 0;
    int ellipsis = tg_ui_text_width(ui, font, "…"), w = 0;
    const char *p = s, *fit = s;
    while (*p) {
        glyph_t g;
        if (glyph(&ui->font[font], utf8_next(&p), &g) == 0) w += g.adv;
        if (w > max_w) break;
        if (w <= max_w - ellipsis) fit = p;
    }
    if (w <= max_w) return tg_ui_text(ui, font, x, y, s, argb);
    if (ellipsis > max_w) return 0;
    char buf[256];
    size_t n = (size_t)(fit - s);
    if (n > sizeof buf - sizeof "…") {
        n = sizeof buf - sizeof "…";
        while (n && ((unsigned char)s[n] & 0xc0) == 0x80) n--;
    }
    memcpy(buf, s, n);
    memcpy(buf + n, "…", sizeof "…");
    return tg_ui_text(ui, font, x, y, buf, argb);
}

/* ---- screens ----------------------------------------------------------- */

/* A panel's edge: the outline, or in a bevelled style two light sides and two dark ones (raised;
 * swapped when sunken). */
static void edge(tg_ui *ui, int x, int y, int w, int h, int r, int t, uint32_t argb, int sunken) {
    if (!STYLED(BEVEL)) { tg_ui_outline(ui, x, y, w, h, r, t, argb); return; }
    uint32_t a = sunken ? STYLE(bevel_dark) : STYLE(bevel_light);
    uint32_t b = sunken ? STYLE(bevel_light) : STYLE(bevel_dark);
    tg_ui_rect(ui, x, y, w - 2, 2, 0, a);
    tg_ui_rect(ui, x, y, 2, h - 2, 0, a);
    tg_ui_rect(ui, x, y + h - 2, w, 2, 0, b);
    tg_ui_rect(ui, x + w - 2, y, 2, h, 0, b);
}

/* The style's band behind a heading, if it has one. Returns the heading's color: the band's, else `plain`. */
static uint32_t title_band(tg_ui *ui, int x, int y, int w, int h, uint32_t plain) {
    uint32_t from = STYLE(title_from), to = STYLE(title_to);
    if (!(from >> 24) || w <= 0) return plain;
    for (int dx = 0; dx < w; dx++) {
        uint32_t c = 0;
        for (int sh = 0; sh < 32; sh += 8) {
            unsigned a = (from >> sh) & 255, b = (to >> sh) & 255;
            c |= ((a * (unsigned)(w - 1 - dx) + b * (unsigned)dx) / (unsigned)(w > 1 ? w - 1 : 1)) << sh;
        }
        tg_ui_rect(ui, x + dx, y, 1, h, 0, c);
    }
    return STYLE(title_text);
}

/* The mark of docs/images/mark.svg, its front lens `size` px wide at (x, y); the back lens lies
 * 132/248 of that to the right. The back ring is drawn last, at 45 %, so it shows over the front
 * one where they cross, as in the SVG. The rings' gradient runs corner to corner of the ring's
 * 208-unit box (the SVG's objectBoundingBox), 248 units with the stroke. */
static uint32_t mark_color(tg_ui *ui, float t) {
    uint32_t c = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        float a = (C_ACCENT >> sh) & 255, b = (C_MARK_END >> sh) & 255;
        c |= (uint32_t)(a + (b - a) * t + 0.5f) << sh;
    }
    return 0xff000000u | c;
}

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void mark_lens(tg_ui *ui, float cx, float cy, float u, int ring_only, unsigned alpha) {
    int x0 = (int)(cx - 124 * u) - 1, x1 = (int)(cx + 124 * u) + 2;
    int y0 = (int)(cy - 124 * u) - 1, y1 = (int)(cy + 124 * u) + 2;
    for (int py = y0; py < y1; py++) {
        if (py < 0 || py >= TG_UI_H) continue;
        for (int px = x0; px < x1; px++) {
            if (px < 0 || px >= TG_UI_W) continue;
            float dx = px + 0.5f - cx, dy = py + 0.5f - cy, d = sqrtf(dx * dx + dy * dy);
            float ring = clamp01(0.5f + 20 * u - fabsf(d - 104 * u));
            float t = clamp01(((dx + 104 * u) + (dy + 104 * u)) / (416 * u));
            if (ring > 0) blend(&ui->px[(size_t)py * TG_UI_W + px], (mark_color(ui, t) & 0xffffffu) | alpha << 24, (unsigned)(ring * 255));
            float dot = ring_only ? 0 : clamp01(0.5f + 38 * u - d);
            if (dot > 0) blend(&ui->px[(size_t)py * TG_UI_W + px], C_ACCENT, (unsigned)(dot * 255));
        }
    }
}

static void brand_mark(tg_ui *ui, int x, int y, int size) {
    float u = size / 248.0f, cy = y + size / 2.0f;
    mark_lens(ui, x + size / 2.0f, cy, u, 0, 255);
    mark_lens(ui, x + size / 2.0f + 132 * u, cy, u, 1, 115);
}

#define PANEL_X 400
#define PANEL_W 1120

/* popup card: opaque (only its rounded corners let the UI show); the edge is the accent
 * at 23 % over the card, mixed in advance */
#define C_CARD       COLOR(CARD)
#define C_CARD_EDGE  COLOR(CARD_EDGE)
#define C_MODAL      (STYLE(modal) >> 24 ? STYLE(modal) : C_CARD)

void tg_ui_message(tg_ui *ui, const char *title, const char *text) {
    ui_state_message(ui, title, text);
    if (ui->popup) {
        memset(ui->px, 0, (size_t)TG_UI_W * TG_UI_H * 4);
        tg_ui_rect(ui, ui->pop_x, ui->pop_y, ui->pop_w, ui->pop_h, 40, C_CARD);
        edge(ui, ui->pop_x, ui->pop_y, ui->pop_w, ui->pop_h, 40, 2, C_CARD_EDGE, 0);
    } else {
        tg_ui_gradient(ui, C_BG_TOP, C_BG_BOTTOM);
    }
    int bx = PANEL_X, by = 150;
    brand_mark(ui, bx, by + 4, 56);
    text_fit(ui, TG_FONT_TITLE, bx + 114, by - 2, title, PANEL_W - 114, C_TEXT);
    if (text) text_fit(ui, TG_FONT_BODY, PANEL_X, by + 110, text, PANEL_W, C_MUTED);
}

/* A switch with its state in words: on the goggles' small, dim picture the knob's side alone is
 * easy to misread, so "ON" (accent) or "OFF" (muted) stands left of it and the off track gets an
 * edge. Returns the width used, ending at x_end. */
#define SWITCH_W 92
#define SWITCH_H 48
#define CHECK_BOX 40
static int toggle(tg_ui *ui, int x_end, int y, int on) {
    int x = x_end - SWITCH_W;
    if (EXTED(SWITCH)) {
        /* a pill of the style's colors and a round knob, no word: the state is the track's color */
        uint32_t track = EXT(switch_off) ? EXT(switch_off) : C_OFF;
        if (on) track = EXT(switch_on) ? EXT(switch_on) : C_ACCENT;
        uint32_t knob = EXT(switch_knob) ? EXT(switch_knob) : C_TEXT;
        int w = 72, h = 40, sx = x_end - w, sy = y + (SWITCH_H - h) / 2;
        rect_exact(ui, sx, sy, w, h, h / 2, track);
        rect_exact(ui, on ? sx + w - h + 4 : sx + 4, sy + 4, h - 8, h - 8, (h - 8) / 2, knob);
        return w + 20;
    }
    if (STYLED(CHECKBOX)) {
        x = x_end - CHECK_BOX;
        int by = y + (SWITCH_H - CHECK_BOX) / 2;
        tg_ui_rect(ui, x, by, CHECK_BOX, CHECK_BOX, 6, STYLE(field));
        edge(ui, x, by, CHECK_BOX, CHECK_BOX, 6, 2, STYLE(field_edge), 1);
        /* the mark in steps: a short stroke down, a long one up */
        for (int i = 0; on && i < 9; i++) tg_ui_rect(ui, x + 8 + i, by + 17 + i, 2, 8, 0, STYLE(check));
        for (int i = 0; on && i < 15; i++) tg_ui_rect(ui, x + 17 + i, by + 25 - i, 2, 8, 0, STYLE(check));
    } else if (on) {
        tg_ui_rect(ui, x, y, SWITCH_W, SWITCH_H, SWITCH_H / 2, C_ACCENT);
        tg_ui_rect(ui, x + 48, y + 4, 40, 40, 20, C_ACCENT_INK);
    } else {
        tg_ui_rect(ui, x, y, SWITCH_W, SWITCH_H, SWITCH_H / 2, C_OFF);
        tg_ui_outline(ui, x, y, SWITCH_W, SWITCH_H, SWITCH_H / 2, 3, C_MUTED);
        tg_ui_rect(ui, x + 6, y + 6, 36, 36, 18, C_MUTED);
    }
    /* the words right-aligned on the wider one, so every row's switch and word line up */
    int ww = tg_ui_text_width(ui, TG_FONT_STRONG, "OFF");
    const char *w = on ? "ON" : "OFF";
    int lh = tg_ui_line_height(ui, TG_FONT_STRONG);
    tg_ui_text(ui, TG_FONT_STRONG, x - 20 - tg_ui_text_width(ui, TG_FONT_STRONG, w), y + (SWITCH_H - lh) / 2 + 2, w,
               on ? C_ACCENT : C_MUTED);
    return x_end - x + 20 + ww;
}

static int selectable(const tg_ui_item *it) {
    return it->kind != TG_ITEM_HEADER && it->kind != TG_ITEM_HERO && it->kind != TG_ITEM_LIVE &&
           it->kind != TG_ITEM_ROW && it->kind != TG_ITEM_NOTE;
}

/* the next selectable row in dir, wrapping around at the ends */
int tg_ui_move(const tg_ui_item *items, int n, int sel, int dir) {
    if (n <= 0) return -1;
    if (sel < 0) sel = 0;
    if (sel >= n) sel = n - 1;
    if (dir) {
        int step = dir > 0 ? 1 : -1;
        for (int k = 1; k <= n; k++) {
            int i = (sel + k * step + n) % n;
            if (selectable(&items[i])) return i;
        }
        return -1;
    }
    for (int i = sel; i < n; i++) if (selectable(&items[i])) return i;
    for (int i = sel - 1; i >= 0; i--) if (selectable(&items[i])) return i;
    return -1;
}

/* A status dot: round, also in a style that squares corners, when the style has layout and control looks of its own. */
static void dot(tg_ui *ui, int x, int y, uint32_t c) {
    if (EXT(flags)) rect_exact(ui, x, y, 20, 20, 10, c);
    else tg_ui_rect(ui, x, y, 20, 20, 10, c);
}

/* ---- the two-pane screen ----------------------------------------------- */

#define PAD 26
#define RAIL_W 300
#define PANE_GAP 24
#define PANEL_GAP 16   /* TG_STYLEX_PANELS: between the rail's panel and the page's */
#define TAB_H 100
#define TAB_GAP 10
#define P_ROW 96
#define P_ROW_GAP 10
#define P_HERO 152
#define P_HERO_GAP 12
#define P_HEAD 40
#define P_HEAD_GAP 6
#define P_LIVE 48
#define P_LIVE_GAP 6
#define P_SLIM 36
#define P_SLIM_GAP 2
#define P_ALERT 38
#define P_ALERT_GAP 3
#define P_NOTE 30
#define P_STRIP 52
#define P_STRIP_GAP 14
#define P_BAR 84

#define C_RAIL        COLOR(RAIL)
#define C_RAIL_ROW    COLOR(RAIL_ROW)
#define C_PANE_TILE   COLOR(TILE)
#define C_PANE_SEL    COLOR(SELECTION)
#define C_PANE_CHIP   COLOR(CHIP)
#define C_ACCENT_DEEP COLOR(DEEP)
#define C_SCRIM       0xc0000000u

/* Derived secondary shades (stock constants kept exact when unthemed) and protected diagnostic surfaces. */
#define C_DIM_BG          (ui->palette ? mix_rgb(C_CARD, C_ACCENT, 26) : 0xff12262au)
#define C_DIM_ACCENT      (ui->palette ? mix_rgb(C_MUTED, C_ACCENT, 140) : 0xff6fb3adu)
#define C_DIM_TEXT        (ui->palette ? mix_rgb(C_CARD, C_MUTED, 150) | 0xff000000u : 0xff657678u)   /* ink stays opaque on a translucent card */
#define C_FAINT_TEXT      (ui->palette ? mix_rgb(C_CARD, C_MUTED, 200) | 0xff000000u : 0xff819698u)
#define C_LOG_BG          (ui->palette ? mix_rgb(C_OFF, C_MUTED, 52) : 0xff4f6366u)
#define C_LOG_TEXT        (ui->palette ? mix_rgb(C_MUTED, C_TEXT, 140) : 0xffc9d4d5u)
#define C_DIRTY_TEXT      (ui->palette ? mix_rgb(C_TEXT, C_ACCENT, 128) : 0xff9fc7c2u)
#define C_DIAGNOSTIC_BG   0xff0c1416u
#define C_DIAGNOSTIC_TEXT 0xffe8f1f1u

typedef struct { int x, y, w, h; } pb;

static pb cbox(tg_ui *ui) {
    return ui->popup ? (pb){ ui->pop_x, ui->pop_y, ui->pop_w, ui->pop_h } : (pb){ 0, 0, TG_UI_W, TG_UI_H };
}

static void tg_icon(tg_ui *ui, int kind, int x, int y, int size, int level, uint32_t color) {
    for (int dy = 0; dy < size; dy++) {
        if (y + dy < 0 || y + dy >= TG_UI_H) continue;
        uint32_t *row = ui->px + (size_t)(y + dy) * TG_UI_W;
        for (int dx = 0; dx < size; dx++) {
            if (x + dx < 0 || x + dx >= TG_UI_W) continue;
            blend(&row[x + dx], color, icon_coverage(kind, level, dx, dy, size));
        }
    }
}

static int chip_width(tg_ui *ui, const char *text, int limit) {
    int w = tg_ui_text_width(ui, TG_FONT_SMALL, text) + 22;
    return w < limit ? w : limit;
}

static void chip(tg_ui *ui, int x, int y, int w, const char *text, uint32_t fg, uint32_t bg) {
    tg_ui_rect(ui, x, y, w, 34, 17, bg);
    text_fit(ui, TG_FONT_SMALL, x + 11, y + 3, text, w - 22, fg);
}

/* A ring: width px inside the box, in the accent (or the color asked), the row's own shape. */
static int ring_w(tg_ui *ui) {
    return EXTED(RING) ? ext_size(EXT(ring), 4, 1, TG_LIMIT_UI_STYLE_RING_MAX) : 0;
}

/* The rail tab of a style that stacks the icon over the label (TG_STYLEX_STACKED): the active tab is dark
 * with the accent's icon and label, the focused one has the ring too; the others are as flat as the rail.
 * The focus on the pane does not dim the active tab. */
static void draw_tab_stacked(tg_ui *ui, const tg_ui_tab *t, pb r, int active, int rail_focus) {
    int ring = ring_w(ui);
    uint32_t fg = active ? C_ACCENT : C_TEXT;
    uint32_t bg = active ? C_ACCENT_DEEP : C_RAIL_ROW;
    if (active && rail_focus) bg = C_PANE_SEL;   /* focused: the fill of a focused row */
    tg_ui_rect(ui, r.x, r.y, r.w, r.h, 20, bg);
    if (active && rail_focus) tg_ui_outline(ui, r.x, r.y, r.w, r.h, 20, ring ? ring : 4, C_ACCENT);
    int lh = tg_ui_line_height(ui, TG_FONT_SMALL), isz = 48, gap = 14;
    /* a short tab shrinks its icon so that the label stays inside it */
    if (isz + gap + lh + 4 > r.h) isz = r.h - gap - lh - 4 < 16 ? 16 : r.h - gap - lh - 4;
    int top = r.y + (r.h - (isz + gap + lh)) / 2;
    tg_icon(ui, t->icon, r.x + (r.w - isz) / 2, top, isz, 4, fg);
    int lw = tg_ui_text_width(ui, TG_FONT_SMALL, t->label);
    if (lw > r.w - 12) lw = r.w - 12;
    text_fit(ui, TG_FONT_SMALL, r.x + (r.w - lw) / 2, top + isz + gap - 2, t->label, r.w - 12, fg);
    if (t->value) {
        int vw = tg_ui_text_width(ui, TG_FONT_SMALL, t->value);
        tg_ui_text(ui, TG_FONT_SMALL, r.x + r.w - 12 - vw, r.y + 6, t->value, C_MUTED);
    } else if (t->dot) {
        dot(ui, r.x + r.w - 26, r.y + 10, t->dot);
    }
}

static void draw_tab(tg_ui *ui, const tg_ui_tab *t, pb r, int active, int rail_focus, int dim) {
    uint32_t bg, fg;
    if (EXTED(STACKED)) { draw_tab_stacked(ui, t, r, active, rail_focus && !dim); return; }
    if (dim && active) { bg = C_DIM_BG; fg = C_DIM_ACCENT; }
    else if (dim) { bg = C_RAIL_ROW; fg = C_DIM_TEXT; }
    else if (active && rail_focus) { bg = C_ACCENT; fg = C_ACCENT_INK; }
    else if (active) { bg = C_ACCENT_DEEP; fg = C_ACCENT; }
    else { bg = C_RAIL_ROW; fg = C_MUTED; }
    tg_ui_rect(ui, r.x, r.y, r.w, r.h, 20, bg);
    /* outside the tab: inside, the accent ring would vanish into the focused tab's accent fill */
    int ring = ring_w(ui);
    if (!ring) ring = 2;
    if (active && rail_focus && !dim) tg_ui_outline(ui, r.x - ring, r.y - ring, r.w + 2 * ring, r.h + 2 * ring, 20 + ring, ring, C_ACCENT);
    else if (!active) edge(ui, r.x, r.y, r.w, r.h, 20, 1, 0x14ffffff, 0);
    tg_icon(ui, t->icon, r.x + 14, r.y + (r.h - 34) / 2, 34, 4, fg);
    int vw = t->value ? tg_ui_text_width(ui, TG_FONT_SMALL, t->value) : 0;
    int max = r.w - 62 - 16 - (vw ? vw + 12 : 0) - (t->dot ? (vw ? 30 : 24) : 0);
    text_fit(ui, TG_FONT_STRONG, r.x + 62, r.y + (r.h - 48) / 2 + 2, t->label, max, fg);
    if (t->value) {
        int vy = r.y + (r.h - 37) / 2;
        const int vr = r.x + r.w - 14 - (t->dot ? 30 : 0);
        if (t->dot) dot(ui, r.x + r.w - 14 - 20, vy + 10, t->dot);
        tg_ui_text(ui, TG_FONT_SMALL, vr - vw, vy + 4, t->value, active && !dim ? fg : C_MUTED);
    } else if (t->dot) {
        dot(ui, r.x + r.w - 30, r.y + (r.h - 20) / 2, t->dot);
    }
}

/* The rail's height taken by the live block: its lines, divider and caption. */
static int live_h(const tg_ui_screen *s) {
    int n = s->nlive > 2 ? 2 : s->nlive;
    return n > 0 ? 22 + n * 42 + 26 + 60 : 0;
}

static void draw_live(tg_ui *ui, const tg_ui_screen *s, pb r) {
    int n = s->nlive > 2 ? 2 : s->nlive;
    if (n <= 0) return;
    int y = r.y + r.h - 22 - n * 42 - 26;
    tg_ui_rect(ui, r.x + 22, y - 26, r.w - 44, 1, 0, C_LINE);
    tg_ui_text(ui, TG_FONT_SMALL, r.x + 22, y - 60, "LIVE", C_ACCENT);
    for (int i = 0; i < n; i++) {
        const tg_ui_line *l = &s->live[i];
        int ly = y + i * 42;
        if (l->dot) dot(ui, r.x + 24, ly + 11, l->dot);
        int vw = tg_ui_text_width(ui, TG_FONT_SMALL, l->value);
        if (vw > r.w / 2) vw = r.w / 2;
        int rx = r.x + r.w - 20;
        text_fit(ui, TG_FONT_SMALL, r.x + 52, ly, l->label, rx - vw - 12 - (r.x + 52), C_MUTED);
        text_fit(ui, TG_FONT_SMALL, rx - vw, ly, l->value, vw, C_TEXT);
    }
}

/* The page title's rule, from the card's top: the style's header height, or the toolkit's own. */
static int head_h(tg_ui *ui) {
    return ext_size(EXT(head_h), PAD + 115, TG_LIMIT_UI_STYLE_HEAD_MIN, TG_LIMIT_UI_STYLE_HEAD_MAX);
}

static void draw_head(tg_ui *ui, const tg_ui_screen *s, pb c, int px, int pw) {
    int rule = c.y + head_h(ui), y = rule - 115, tend = px + pw;
    /* a header lower than the toolkit's centers the title in it rather than letting it rise above the card */
    int title_lh = tg_ui_line_height(ui, TG_FONT_TITLE), centered = c.y + (rule - c.y - title_lh) / 2 - 34;
    if (y < centered) y = centered;
    if (y + 34 < c.y) y = c.y - 34;
    int inset = STYLE(title_from) >> 24 ? 16 : 0;
    if (s->head.note && *s->head.note) {
        int nw = tg_ui_text_width(ui, TG_FONT_STRONG, s->head.note) + 44, nh = 60;
        int nx = tend - nw, ny = rule - 74;
        if (ny < c.y + (rule - c.y - nh) / 2) ny = c.y + (rule - c.y - nh) / 2;
        tg_ui_rect(ui, nx, ny, nw, nh, nh / 2, s->head.note_failed ? C_FAIL : C_ACCENT);
        tg_ui_text(ui, TG_FONT_STRONG, nx + 22, ny + (nh - 48) / 2 + 2, s->head.note,
                   s->head.note_failed ? ORIGINAL.color[TG_PAL_ACCENT_INK] : C_ACCENT_INK);
        tend = nx - 22;
    }
    if (s->head.status && *s->head.status) {
        /* half the width at most, or what a short title leaves free */
        int sw = tg_ui_text_width(ui, TG_FONT_SMALL, s->head.status), max = pw / 2;
        int spare = tend - px - (s->head.title ? tg_ui_text_width(ui, TG_FONT_TITLE, s->head.title) : 0) - 2 * inset - 22;
        if (spare > max) max = spare;
        if (sw > max) sw = max;
        int sy = EXTED(CENTER) ? c.y + (rule - c.y - tg_ui_line_height(ui, TG_FONT_SMALL)) / 2 : y + 54;
        text_fit(ui, TG_FONT_SMALL, tend - sw, sy, s->head.status, sw, C_MUTED);
        tend -= sw + 22;
    }
    uint32_t tc = title_band(ui, px, y + 30, tend - px, 80, C_TEXT);
    if (EXTED(CENTER) && s->head.title) {
        int tw = tg_ui_text_width(ui, TG_FONT_STRONG, s->head.title), room = tend - px - 2 * inset;
        if (tw > room) tw = room;
        text_fit(ui, TG_FONT_STRONG, px + inset + (room - tw) / 2, c.y + (rule - c.y - tg_ui_line_height(ui, TG_FONT_STRONG)) / 2,
                 s->head.title, room, tc);
    } else {
        text_fit(ui, TG_FONT_TITLE, px + inset, y + 34, s->head.title, tend - px - 2 * inset, tc);
    }
    /* two panels: the rule crosses the page's panel, as a panel's own divider */
    if (EXTED(PANELS)) tg_ui_rect(ui, px - PAD, rule, c.x + c.w - px + PAD, 1, 0, C_LINE);
    else tg_ui_rect(ui, px, rule, pw, 1, 0, C_LINE);
}

static void row_shell(tg_ui *ui, pb r, int focused, int danger) {
    tg_ui_rect(ui, r.x, r.y, r.w, r.h, 18, focused ? C_PANE_SEL : C_PANE_TILE);
    if (focused && ring_w(ui)) {
        tg_ui_outline(ui, r.x, r.y, r.w, r.h, 18, ring_w(ui), danger ? C_DANGER : C_ACCENT);
    } else if (focused) {
        uint32_t e = danger ? C_DANGER : C_ACCENT;
        tg_ui_outline(ui, r.x, r.y, r.w, r.h, 18, 2, e);
        tg_ui_rect(ui, r.x + 2, r.y + (r.h - 40) / 2, 5, 40, 3, e);
    } else if (danger) {
        tg_ui_outline(ui, r.x, r.y, r.w, r.h, 18, 1, 0x55ff6b6b);
    } else if (STYLED(BEVEL)) {
        edge(ui, r.x, r.y, r.w, r.h, 18, 1, 0, 0);
    }
}

static void draw_hero(tg_ui *ui, const tg_ui_item *it, pb r) {
    tg_ui_rect(ui, r.x, r.y, r.w, r.h, 20, C_PANE_TILE);
    edge(ui, r.x, r.y, r.w, r.h, 20, 1, 0x18ffffff, 0);
    int lx = r.x + 22, rx = r.x + r.w - 20;
    tg_icon(ui, it->icon, lx, r.y + 7, 28, it->level, it->dot);
    lx += 40;
    if (it->tag) {
        int w = chip_width(ui, it->tag, r.w / 3);
        chip(ui, rx - w, r.y + 6, w, it->tag, C_ACCENT, C_ACCENT_DEEP);
        rx -= w + 10;
    }
    text_fit(ui, TG_FONT_SMALL, lx, r.y + 3, it->label, rx - lx, C_MUTED);
    text_fit(ui, TG_FONT_TITLE, r.x + 22, r.y + 34, it->value ? it->value : "", r.w - 44, C_TEXT);
    if (it->detail) text_fit(ui, TG_FONT_SMALL, r.x + 22, r.y + r.h - 42, it->detail, r.w - 44, C_MUTED);
}

static void draw_reading(tg_ui *ui, const tg_ui_item *it, pb r) {
    int slim = it->kind == TG_ITEM_ROW, size = slim ? 24 : 30;
    if (!slim) row_shell(ui, r, 0, 0);
    int lx = r.x + 22, rx = r.x + r.w - 20;
    tg_icon(ui, it->icon, lx, r.y + (r.h - size) / 2, size, it->level, it->dot);
    lx += size + 12;
    if (it->tag) {
        int tw = chip_width(ui, it->tag, r.w / 3);
        chip(ui, rx - tw, r.y + (r.h - 34) / 2, tw, it->tag, C_ACCENT, C_ACCENT_DEEP);
        rx -= tw + 14;
    }
    int vw = tg_ui_text_width(ui, TG_FONT_SMALL, it->value);
    int max = slim ? (rx - lx) / 2 : rx - lx - 220;
    if (vw > max) vw = max;
    text_fit(ui, TG_FONT_SMALL, rx - vw, r.y + (r.h - 37) / 2 + 2, it->value, vw, C_MUTED);
    int font = slim ? TG_FONT_SMALL : TG_FONT_BODY;
    text_fit(ui, font, lx, r.y + (r.h - tg_ui_line_height(ui, font)) / 2 + 2, it->label, rx - vw - 16 - lx, C_TEXT);
}

static void draw_alert(tg_ui *ui, const tg_ui_item *it, pb r, int focused) {
    uint32_t lc = C_DANGER;
    tg_ui_rect(ui, r.x, r.y, r.w, r.h, 12, C_DIAGNOSTIC_BG);
    if (focused) {
        tg_ui_outline(ui, r.x, r.y, r.w, r.h, 12, 2, C_ACCENT);
        tg_ui_rect(ui, r.x + 2, r.y + 3, 4, r.h - 6, 2, lc);
    }
    int bw = chip_width(ui, "ERR", r.w);
    chip(ui, r.x + 12, r.y + (r.h - 34) / 2, bw, "ERR", lc, C_DIAGNOSTIC_BG);
    int cx = tg_ui_text_width(ui, TG_FONT_TITLE, "›"), tx = r.x + r.w - 12 - cx;
    tg_ui_text(ui, TG_FONT_TITLE, tx, r.y + (r.h - 74) / 2, "›", focused ? C_ACCENT : C_DIAGNOSTIC_TEXT);
    int tw = it->value ? tg_ui_text_width(ui, TG_FONT_SMALL, it->value) : 0;
    if (it->value) tg_ui_text(ui, TG_FONT_SMALL, tx - 14 - tw, r.y + (r.h - 37) / 2 + 1, it->value, C_DIAGNOSTIC_TEXT);
    int lx = r.x + 12 + bw + 12;
    text_fit(ui, TG_FONT_SMALL, lx, r.y + (r.h - 37) / 2 + 1, it->label, tx - tw - 28 - lx, 0xffffb4b4u);
}

static void draw_log(tg_ui *ui, const tg_ui_item *it, pb r, int focused) {
    int lvl = it->level;
    uint32_t lc = lvl == 2 ? C_DANGER : lvl == 1 ? TG_UI_DOT_AMBER : C_LOG_BG;
    uint32_t tc = lvl ? C_DIAGNOSTIC_TEXT : C_LOG_TEXT;
    if (lvl) {
        tg_ui_rect(ui, r.x, r.y + 1, r.w, r.h - 2, 8, C_DIAGNOSTIC_BG);
        tg_ui_rect(ui, r.x + 2, r.y + 4, 4, r.h - 8, 2, lc);
    }
    if (focused) tg_ui_outline(ui, r.x, r.y + 1, r.w, r.h - 2, 8, 2, C_ACCENT);
    int mh = tg_ui_line_height(ui, TG_FONT_MONO), ty = r.y + (r.h - mh) / 2 + 1;
    const char *tag = lvl == 2 ? "ERR" : lvl == 1 ? "WRN" : "INF";
    int bw = tg_ui_text_width(ui, TG_FONT_MONO, tag) + 16;
    tg_ui_rect(ui, r.x + 10, r.y + 6, bw, r.h - 12, 6, lc);
    tg_ui_text(ui, TG_FONT_MONO, r.x + 18, ty, tag, lvl ? ORIGINAL.color[TG_PAL_ACCENT_INK] : C_TEXT);
    int tx = r.x + 10 + bw + 14;
    if (it->value && *it->value) {
        tg_ui_text(ui, TG_FONT_MONO, tx, ty, it->value, lvl ? C_DIAGNOSTIC_TEXT : C_FAINT_TEXT);
        tx += tg_ui_text_width(ui, TG_FONT_MONO, it->value) + 16;
    }
    text_fit(ui, TG_FONT_MONO, tx, ty, it->label, r.x + r.w - 14 - tx, tc);
}

/* TG_STYLEX_STEPPER: a value with the two small arrows of a field that steps, ending at rx. Returns the width. */
static int stepper(tg_ui *ui, pb r, int rx, const char *value) {
    int cx = rx - 7, ty = r.y + r.h / 2 - 8;
    for (int k = 0; k < 6; k++) {
        tg_ui_rect(ui, cx - k, ty + k, 2 * k + 1, 1, 0, C_MUTED);
        tg_ui_rect(ui, cx - (5 - k), ty + 10 + k, 2 * (5 - k) + 1, 1, 0, C_MUTED);
    }
    int max = r.w / 2 - 60, tw = value ? tg_ui_text_width(ui, TG_FONT_BODY, value) : 0;
    if (tw > max) tw = max;
    text_fit(ui, TG_FONT_BODY, rx - 14 - 16 - tw, r.y + (r.h - tg_ui_line_height(ui, TG_FONT_BODY)) / 2 + 2, value ? value : "", tw, C_TEXT);
    return 14 + 16 + tw;
}

/* A thin chevron pointing right, ending at x_end and centered on cy. */
static void chevron(tg_ui *ui, int x_end, int cy, uint32_t c) {
    for (int i = 0; i < 11; i++) {
        tg_ui_rect(ui, x_end - 12 + i, cy - 11 + i, 3, 1, 0, c);
        tg_ui_rect(ui, x_end - 12 + i, cy + 10 - i, 3, 1, 0, c);
    }
}

static void pane_row(tg_ui *ui, const tg_ui_item *it, pb r, int focused) {
    if (it->kind == TG_ITEM_HEADER) {
        int sh = tg_ui_line_height(ui, TG_FONT_SMALL), w = text_fit(ui, TG_FONT_SMALL, r.x, r.y + 2, it->label, r.w, C_ACCENT);
        tg_ui_rect(ui, r.x + w + 18, r.y + 2 + sh / 2, r.w - w - 18, 1, 0, C_LINE);
        return;
    }
    if (it->kind == TG_ITEM_NOTE) {
        text_fit(ui, TG_FONT_SMALL, r.x, r.y + (r.h - 37) / 2 + 1, it->label, r.w, C_MUTED);
        return;
    }
    if (it->kind == TG_ITEM_LIVE || it->kind == TG_ITEM_ROW) { draw_reading(ui, it, r); return; }
    if (it->kind == TG_ITEM_ALERT) { draw_alert(ui, it, r, focused); return; }
    if (it->kind == TG_ITEM_LOG) { draw_log(ui, it, r, focused); return; }
    int lh = tg_ui_line_height(ui, TG_FONT_STRONG);
    int rx = r.x + r.w - 24;
    row_shell(ui, r, focused, it->danger);
    int lx = r.x + 26, vw = 0;
    if (it->icon) {
        tg_icon(ui, it->icon, lx, r.y + (r.h - 28) / 2, 28, it->level, it->danger ? C_DANGER : C_MUTED);
        lx += 40;
    }
    switch (it->kind) {
    case TG_ITEM_TOGGLE:
        vw = toggle(ui, rx, r.y + (r.h - SWITCH_H) / 2, it->value && *it->value == '1');
        break;
    case TG_ITEM_CHOICE:
        if (EXTED(STEPPER)) { vw = stepper(ui, r, rx, it->value); break; }
        {
        int aw = tg_ui_text_width(ui, TG_FONT_STRONG, "‹");
        int cw = (it->value ? tg_ui_text_width(ui, TG_FONT_STRONG, it->value) : 0) + 44;
        if (cw > r.w / 2 - 2 * aw - 32) cw = r.w / 2 - 2 * aw - 32;
        int ch = lh + 12, cy = r.y + (r.h - ch) / 2, vy = r.y + (r.h - lh) / 2 + 2;
        vw = aw + 16 + cw + 16 + aw;
        tg_ui_text(ui, TG_FONT_STRONG, rx - vw, vy, "‹", focused ? C_ACCENT : C_MUTED);
        tg_ui_rect(ui, rx - aw - 16 - cw, cy, cw, ch, ch / 2, C_PANE_CHIP);
        text_fit(ui, TG_FONT_STRONG, rx - aw - 16 - cw + 22, vy, it->value ? it->value : "", cw - 44, focused ? C_ACCENT : C_TEXT);
        tg_ui_text(ui, TG_FONT_STRONG, rx - aw, vy, "›", focused ? C_ACCENT : C_MUTED);
        break;
    }
    case TG_ITEM_PICKER:
        if (EXTED(STEPPER)) { vw = stepper(ui, r, rx, it->value); break; }
        {
        int tw = it->value ? tg_ui_text_width(ui, TG_FONT_STRONG, it->value) : 0;
        int cw = tw + 70, ch = lh + 14, max = r.w / 2;
        if (cw > max) { tw -= cw - max; cw = max; }
        int cx = rx - cw, cy = r.y + (r.h - ch) / 2, vy = r.y + (r.h - lh) / 2 + 2;
        tg_ui_rect(ui, cx, cy, cw, ch, 14, C_PANE_CHIP);
        tg_ui_outline(ui, cx, cy, cw, ch, 14, 2, focused ? C_ACCENT : C_MUTED);
        text_fit(ui, TG_FONT_STRONG, cx + 22, vy, it->value ? it->value : "", tw, focused ? C_ACCENT : C_TEXT);
        int tx = cx + cw - 24 - 18, ty = cy + ch / 2 - 4;
        for (int k = 0; k < 9; k++) tg_ui_rect(ui, tx + k, ty + k, 18 - 2 * k, 1, 0, focused ? C_ACCENT : C_MUTED);
        vw = cw;
        break;
    }
    case TG_ITEM_SLIDER:
        if (EXTED(STEPPER)) { vw = stepper(ui, r, rx, it->value); break; }
        {
        int bw = 280, sbh = 12, bx = rx - bw, by = r.y + (r.h - sbh) / 2;
        int64_t span = (int64_t)it->max - it->min;
        int p = it->pos < it->min ? it->min : it->pos > it->max ? it->max : it->pos;
        int fill = span > 0 ? (int)(((int64_t)p - it->min) * bw / span) : 0;
        if (STYLED(TRACKBAR)) {
            int gy = r.y + r.h / 2 - 3, tx = bx + fill - 11, ty = r.y + (r.h - 40) / 2;
            tg_ui_rect(ui, bx, gy, bw, 6, 3, C_OFF);
            edge(ui, bx, gy, bw, 6, 3, 1, C_MUTED, 1);
            for (int t = 0; t <= 4; t++) tg_ui_rect(ui, bx + t * (bw - 2) / 4, ty + 46, 2, 8, 0, C_MUTED);
            tg_ui_rect(ui, tx, ty, 22, 40, 5, STYLE(thumb));
            edge(ui, tx, ty, 22, 40, 5, 2, focused ? C_ACCENT : STYLE(field_edge), 0);
        } else {
            tg_ui_rect(ui, bx, by, bw, sbh, sbh / 2, C_OFF);
            if (fill > 0) tg_ui_rect(ui, bx, by, fill, sbh, sbh / 2, C_ACCENT);
            tg_ui_rect(ui, bx + fill - 16, by + sbh / 2 - 16, 32, 32, 16, focused ? C_ACCENT : C_LOG_TEXT);
        }
        const char *v = it->value ? it->value : "";
        int tw = tg_ui_text_width(ui, TG_FONT_BODY, v), max = (r.w - bw - 80) / 2;
        if (tw > max) tw = max;
        text_fit(ui, TG_FONT_BODY, bx - 32 - tw, r.y + (r.h - 48) / 2 + 2, v, tw, focused ? C_ACCENT : C_TEXT);
        vw = bw + 32 + tw + 16;
        break;
    }
    case TG_ITEM_SUBMENU: {
        if (EXTED(STEPPER)) {
            chevron(ui, rx, r.y + r.h / 2, C_TEXT);
            vw = 14;
            if (it->value && *it->value) {
                int tw = tg_ui_text_width(ui, TG_FONT_BODY, it->value), max = r.w / 2 - 14;
                if (tw > max) tw = max;
                text_fit(ui, TG_FONT_BODY, rx - 14 - 16 - tw, r.y + (r.h - tg_ui_line_height(ui, TG_FONT_BODY)) / 2 + 2, it->value, tw, C_MUTED);
                vw += 16 + tw;
            }
            break;
        }
        int tl = tg_ui_line_height(ui, TG_FONT_TITLE), cw = tg_ui_text_width(ui, TG_FONT_TITLE, "›");
        tg_ui_text(ui, TG_FONT_TITLE, rx - cw, r.y + (r.h - tl) / 2, "›", focused ? C_ACCENT : C_MUTED);
        vw = cw;
        if (it->value && *it->value) {
            int tw = tg_ui_text_width(ui, TG_FONT_BODY, it->value), max = r.w / 2 - cw;
            if (tw > max) tw = max;
            text_fit(ui, TG_FONT_BODY, rx - cw - 20 - tw, r.y + (r.h - 48) / 2 + 2, it->value, tw, C_MUTED);
            vw += 20 + tw;
        }
        break;
    }
    case TG_ITEM_ACTION: {
        int cw = tg_ui_text_width(ui, TG_FONT_STRONG, "OK");
        tg_ui_text(ui, TG_FONT_STRONG, rx - cw, r.y + (r.h - lh) / 2 + 2, "OK", focused ? C_ACCENT : C_MUTED);
        vw = cw;
        break;
    }
    default: break;
    }
    int ty = it->detail ? r.y + (r.h - 80) / 2 : r.y + (r.h - lh) / 2 + 2;
    if (it->dot) { dot(ui, lx, ty + (lh - 20) / 2, it->dot); lx += 32; }
    int maxw = rx - vw - 24 - lx;
    int tagw = it->tag ? tg_ui_text_width(ui, TG_FONT_SMALL, it->tag) + 34 : 0;
    int lw = text_fit(ui, focused && !EXTED(RING) ? TG_FONT_STRONG : TG_FONT_BODY, lx, ty, it->label, maxw - tagw,
                      it->danger ? C_DANGER : C_TEXT);
    if (it->tag) chip(ui, lx + lw + 14, ty + (lh - 34) / 2, tagw - 12, it->tag, C_MUTED, C_PANE_CHIP);
    if (it->detail) text_fit(ui, TG_FONT_SMALL, lx, ty + 46, it->detail, maxw, C_MUTED);
}

static void draw_bar(tg_ui *ui, const tg_ui_item *it, pb r, int focused) {
    int n = it->value ? atoi(it->value) : 0, dirty = n > 0;
    uint32_t bg = !dirty ? C_PANE_TILE : focused ? C_ACCENT : C_ACCENT_DEEP;
    uint32_t fg = !dirty ? C_MUTED : focused ? C_ACCENT_INK : C_ACCENT;
    int lh = tg_ui_line_height(ui, TG_FONT_STRONG);
    tg_ui_rect(ui, r.x, r.y, r.w, r.h, 20, bg);
    edge(ui, r.x, r.y, r.w, r.h, 20, 2, dirty ? C_ACCENT : C_LINE, 0);
    if (focused) {
        tg_ui_outline(ui, r.x - 3, r.y - 3, r.w + 6, r.h + 6, 23, 3, C_ACCENT);
    }
    dot(ui, r.x + 26, r.y + (r.h - 20) / 2, dirty ? (focused ? C_ACCENT_INK : C_ACCENT) : C_MUTED);
    int lw = tg_ui_text(ui, TG_FONT_STRONG, r.x + 56, r.y + (r.h - lh) / 2 + 2, it->label, fg);
    int vw = tg_ui_text_width(ui, TG_FONT_STRONG, it->value);
    if (it->detail) text_fit(ui, TG_FONT_SMALL, r.x + 78 + lw, r.y + (r.h - 37) / 2,
                             it->detail, r.w - 120 - lw - vw, dirty && !focused ? C_DIRTY_TEXT : fg);
    if (it->value && dirty) {
        tg_ui_text(ui, TG_FONT_STRONG, r.x + r.w - 26 - vw, r.y + (r.h - lh) / 2 + 2, it->value, fg);
    }
}

static int row_box(tg_ui *ui, int *x, int *y, int *w, int *h) {
    if (!ui->row_box_ok) return -1;
    if (x) *x = ui->row_box[0];
    if (y) *y = ui->row_box[1];
    if (w) *w = ui->row_box[2];
    if (h) *h = ui->row_box[3];
    return 0;
}

static int item_h(tg_ui *ui, const tg_ui_item *it) {
    switch (it->kind) {
    case TG_ITEM_HEADER: return P_HEAD;
    case TG_ITEM_HERO: return P_HERO;
    case TG_ITEM_LIVE: return P_LIVE;
    case TG_ITEM_ROW: return P_SLIM;
    case TG_ITEM_ALERT: return P_ALERT;
    case TG_ITEM_NOTE: return P_NOTE;
    case TG_ITEM_LOG: return 46;
    case TG_ITEM_FILTER: return P_STRIP;
    default: {
        int h = ext_size(EXT(row_h), P_ROW, TG_LIMIT_UI_STYLE_ROW_MIN, TG_LIMIT_UI_STYLE_ROW_MAX);
        /* the detail line sits 46 px under the label's top */
        int need = 46 + tg_ui_line_height(ui, TG_FONT_SMALL) + 6;
        return it->detail && h < need ? need : h;
    }
    }
}

static int item_gap(tg_ui *ui, const tg_ui_item *it) {
    switch (it->kind) {
    case TG_ITEM_FILTER: return P_STRIP_GAP;
    case TG_ITEM_LOG: return 6;
    case TG_ITEM_HEADER: return P_HEAD_GAP;
    case TG_ITEM_LIVE: return P_LIVE_GAP;
    case TG_ITEM_HERO: return P_HERO_GAP;
    case TG_ITEM_ROW: return P_SLIM_GAP;
    case TG_ITEM_ALERT: return P_ALERT_GAP;
    case TG_ITEM_NOTE: return P_SLIM_GAP;
    default: return EXT(row_h) ? ext_size(EXT(row_gap), 0, 0, TG_LIMIT_UI_STYLE_GAP_MAX) : P_ROW_GAP;
    }
}

static int strip_item(int kind) { return kind == TG_ITEM_FILTER; }

static int next_row(const tg_ui_item *items, int n, int i) {
    int kind = items[i++].kind;
    if (kind == TG_ITEM_HERO) while (i < n && items[i].kind == kind) i++;
    if (strip_item(kind)) while (i < n && strip_item(items[i].kind)) i++;
    return i;
}

static int first_visible(tg_ui *ui, const tg_ui_item *items, int n, int target, int height) {
    int first = 0, used = 0;
    for (int i = 0; i < n && i <= target; i = next_row(items, n, i)) {
        used += item_h(ui, &items[i]);
        while (used > height && first < i) {
            used -= item_h(ui, &items[first]) + item_gap(ui, &items[first]);
            first = next_row(items, n, first);
        }
        used += item_gap(ui, &items[i]);
    }
    return first;
}

/* whether the rows from `first` all fit in `height` */
static int rows_fit(tg_ui *ui, const tg_ui_item *items, int n, int first, int height) {
    int used = 0;
    for (int i = first; i < n; i = next_row(items, n, i)) {
        used += item_h(ui, &items[i]);
        if (used > height) return 0;
        used += item_gap(ui, &items[i]);
    }
    return 1;
}

static const char *pane_keys(const tg_ui_item *it) {
    switch (it->kind) {
    case TG_ITEM_SUBMENU: return "OK  open";
    case TG_ITEM_TOGGLE: return "OK  switch";
    case TG_ITEM_CHOICE: return "LEFT RIGHT  change";
    case TG_ITEM_PICKER: return "LEFT RIGHT  change   ·   OK  list";
    case TG_ITEM_SLIDER: return "LEFT RIGHT  adjust   ·   OK  step";
    case TG_ITEM_ACTION: return "OK  run";
    case TG_ITEM_BAR: return "OK  apply";
    case TG_ITEM_ALERT: return "OK  open";
    case TG_ITEM_LOG: return "OK  show the line   ·   UP DOWN  scroll";
    case TG_ITEM_FILTER: return "OK  list   ·   LEFT RIGHT  filters   ·   DOWN  lines";
    default: return NULL;
    }
}

/* Keycaps use drawn arrows because the font atlases do not contain arrow glyphs. */
static int hint_key(tg_ui *ui, int x, int y, const char *name, int dir) {
    int h = 30, w = dir ? 30 : tg_ui_text_width(ui, TG_FONT_SMALL, name) + 12;
    tg_ui_rect(ui, x, y, w, h, 5, C_PANE_CHIP);
    edge(ui, x, y, w, h, 5, 1, C_MUTED, 0);
    if (dir) {
        int cx = x + w / 2, cy = y + h / 2;
        if (dir == TG_UI_UP || dir == TG_UI_DOWN) {
            tg_ui_rect(ui, cx - 1, cy - 7, 2, 14, 0, C_TEXT);
            for (int i = 0; i < 6; i++)
                tg_ui_rect(ui, cx - i - 1, cy + (dir == TG_UI_UP ? i - 7 : 6 - i), 2 * i + 2, 2, 0, C_TEXT);
        } else {
            tg_ui_rect(ui, cx - 7, cy - 1, 14, 2, 0, C_TEXT);
            for (int i = 0; i < 6; i++)
                tg_ui_rect(ui, cx + (dir == TG_UI_LEFT ? i - 7 : 6 - i), cy - i - 1, 2, 2 * i + 2, 0, C_TEXT);
        }
    } else {
        tg_ui_text(ui, TG_FONT_SMALL, x + 6, y + (h - tg_ui_line_height(ui, TG_FONT_SMALL)) / 2, name, C_TEXT);
    }
    return w;
}

static void hint_line(tg_ui *ui, int x, int y, int width, const char *line) {
    int end = x + width;
    const char *p = line;
    while (p && *p && x < end) {
        const char *sep = strstr(p, "   ·   ");
        int len = sep ? (int)(sep - p) : (int)strlen(p);
        char part[256];
        if (len >= (int)sizeof part) len = sizeof part - 1;
        memcpy(part, p, (size_t)len);
        part[len] = 0;
        char *label = part;
        int dirs[4], ndirs = 0;
        const char *key = NULL;
        static const struct { const char *name; int dir; } directions[] = {
            { "UP", TG_UI_UP }, { "DOWN", TG_UI_DOWN }, { "LEFT", TG_UI_LEFT }, { "RIGHT", TG_UI_RIGHT }
        };
        while (ndirs < 4) {
            size_t i;
            for (i = 0; i < sizeof directions / sizeof directions[0]; i++) {
                size_t n = strlen(directions[i].name);
                if (!strncmp(label, directions[i].name, n) && (label[n] == ' ' || !label[n])) {
                    dirs[ndirs++] = directions[i].dir;
                    label += n;
                    break;
                }
            }
            if (i == sizeof directions / sizeof directions[0] || label[0] != ' ' || label[1] == ' ') break;
            label++;
        }
        if (!ndirs && !strncmp(part, "OK", 2) && (part[2] == ' ' || !part[2])) { key = "OK"; label += 2; }
        else if (!ndirs && !strncmp(part, "BACK", 4) && (part[4] == ' ' || !part[4])) { key = "BACK"; label += 4; }
        while (*label == ' ') label++;
        if ((ndirs || key) && *label >= 'a' && *label <= 'z') *label -= 'a' - 'A';
        int kw = ndirs ? ndirs * 30 + (ndirs - 1) * 3 : key ? tg_ui_text_width(ui, TG_FONT_SMALL, key) + 12 : 0;
        if (x + kw > end) break;
        for (int i = 0; i < ndirs; i++) x += hint_key(ui, x, y + 3, NULL, dirs[i]) + (i + 1 < ndirs ? 3 : 0);
        if (key) x += hint_key(ui, x, y + 3, key, 0);
        if (kw && *label) x += 7;
        if (*label && x < end) {
            text_fit(ui, TG_FONT_SMALL, x, y, label, end - x, C_MUTED);
            x += tg_ui_text_width(ui, TG_FONT_SMALL, label);
        }
        x += 18;
        p = sep ? sep + strlen("   ·   ") : NULL;
    }
}

static int strip_pill_w(tg_ui *ui, const tg_ui_item *it) {
    return tg_ui_text_width(ui, TG_FONT_SMALL, it->label ? it->label : "") + 54;
}

static void draw_strip(tg_ui *ui, const tg_ui_item *items, int n, pb r, int sel, int focus) {
    int natural = 0, space = r.w - 8 * (n - 1);
    for (int i = 0; i < n; i++) natural += strip_pill_w(ui, &items[i]);
    int x = r.x;
    int h = 46, y = r.y + (r.h - h) / 2, sh = tg_ui_line_height(ui, TG_FONT_SMALL);
    for (int i = 0; i < n; i++) {
        int w = strip_pill_w(ui, &items[i]);
        if (space < natural) w = (int)((int64_t)w * space / natural);
        tg_ui_rect(ui, x, y, w, h, h / 2, C_PANE_CHIP);
        if (i == sel && focus) tg_ui_outline(ui, x + 2, y + 2, w - 4, h - 4, h / 2 - 2, 2, C_ACCENT);
        else tg_ui_outline(ui, x, y, w, h, h / 2, 1, C_LINE);
        text_fit(ui, TG_FONT_SMALL, x + 16, y + (h - sh) / 2 + 2, items[i].label ? items[i].label : "", w - 52, C_TEXT);
        int tx = x + w - 24, ty = y + h / 2 - 4;
        for (int j = 0; j < 9; j++) tg_ui_rect(ui, tx + j, ty + j, 18 - 2 * j, 1, 0, C_TEXT);
        if (i == sel) {
            ui->row_box[0] = x; ui->row_box[1] = y; ui->row_box[2] = w; ui->row_box[3] = h;
            ui->row_box_ok = 1;
        }
        x += w + 8;
    }
}

#ifdef TG_HOST
/* host tests read what each screen says from $TG_UI_TEXT: a block of tab-separated lines per frame */
static void pane_text(const tg_ui_screen *s) {
    const char *path = getenv("TG_UI_TEXT");
    FILE *f = path ? fopen(path, "a") : NULL;
    if (!f) return;
#define TXT_OF(v) ((v) ? (v) : "")
    fprintf(f, "screen\t%s\t%s\t%d\n", TXT_OF(s->head.title), TXT_OF(s->head.note), s->focus);
    for (int i = 0; i < s->nlive; i++)
        fprintf(f, "live\t%s\t%s\t%08x\n", TXT_OF(s->live[i].label), TXT_OF(s->live[i].value), s->live[i].dot);
    for (int i = 0; i < s->n; i++) {
        const tg_ui_item *it = &s->items[i];
        fprintf(f, "item\t%d\t%s\t%s\t%s\t%s\t%08x\t%d\t%d%s\n", it->kind, TXT_OF(it->label), TXT_OF(it->value),
                TXT_OF(it->detail), TXT_OF(it->tag), it->dot, it->icon, it->level,
                s->focus && i == s->sel ? "\t*" : "");
    }
#undef TXT_OF
    fclose(f);
}
#endif

void tg_ui_pane(tg_ui *ui, const tg_ui_screen *s) {
    pb c = cbox(ui);
    ui_state_pane(ui, s);
#ifdef TG_HOST
    pane_text(s);
#endif
    memset(ui->px, 0, (size_t)TG_UI_W * TG_UI_H * 4);
    int tab_h = ext_size(EXT(tab_h), TAB_H, TG_LIMIT_UI_STYLE_TAB_MIN, TG_LIMIT_UI_STYLE_TAB_MAX),
        tab_gap = EXT(tab_h) ? ext_size(EXT(tab_gap), 0, 0, TG_LIMIT_UI_STYLE_GAP_MAX) : TAB_GAP;
    int panels = EXTED(PANELS) != 0, tab_in = panels ? 0 : 12;
    pb rail = { c.x + PAD, c.y + PAD,
                ext_size(EXT(rail_w), RAIL_W, TG_LIMIT_UI_STYLE_RAIL_MIN, TG_LIMIT_UI_STYLE_RAIL_MAX), c.h - 2 * PAD };
    int px = rail.x + rail.w + PANE_GAP;
    if (panels) {
        rail.x = c.x;
        px = c.x + rail.w + PANEL_GAP + PAD;
        tg_ui_rect(ui, c.x, c.y, rail.w, c.h, 40, C_CARD);
        edge(ui, c.x, c.y, rail.w, c.h, 40, 1, C_CARD_EDGE, 0);
        tg_ui_rect(ui, px - PAD, c.y, c.x + c.w - px + PAD, c.h, 40, C_CARD);
        edge(ui, px - PAD, c.y, c.x + c.w - px + PAD, c.h, 40, 1, C_CARD_EDGE, 0);
    } else {
        tg_ui_rect(ui, c.x, c.y, c.w, c.h, 40, C_CARD);
        edge(ui, c.x, c.y, c.w, c.h, 40, 2, C_CARD_EDGE, 0);
    }
    int pw = c.x + c.w - PAD - px;
    int top = c.y + head_h(ui) + 10;
    int hints_y = c.y + c.h - PAD - 37;
    int bar_index = s->n && s->items[s->n - 1].kind == TG_ITEM_BAR ? s->n - 1 : -1;
    int bar_y = hints_y - 12 - P_BAR;
    int foot = bar_index >= 0 ? bar_y - 12 : hints_y - 12;
    int rows = bar_index >= 0 ? bar_index : s->n;
    int pin = s->pinned > 0 && s->pinned <= rows ? s->pinned : 0, pin_h = 0;
    for (int i = rows - pin; i < rows; i++) pin_h += item_h(ui, &s->items[i]) + (i + 1 < rows ? item_gap(ui, &s->items[i]) : 0);
    /* contract limits.settings_strings (6) keeps a console page's strings and header (272 px) under this
     * half of the pane even with an Apply bar (309 px) */
    if (pin_h > (foot - top) / 2) pin = pin_h = 0;
    int pin_y = foot - pin_h;
    int bottom = pin ? pin_y - 12 : foot;

    if (!panels) {
        tg_ui_rect(ui, rail.x, rail.y, rail.w, rail.h, 28, C_RAIL);
        edge(ui, rail.x, rail.y, rail.w, rail.h, 28, 1, C_LINE, 1);
    }
    int bx = rail.x + 22, by = rail.y + 18;
    brand_mark(ui, bx, by + 1, 34);
    text_fit(ui, TG_FONT_STRONG, bx + 64, by - 2, "tinkerglass", rail.w - 22 - 64 - 2, C_TEXT);
    tg_ui_rect(ui, rail.x + 22, rail.y + 74, rail.w - 44, 1, 0, C_LINE);
    int ntabs = s->ntabs < 8 ? s->ntabs : 8, room = rail.h - 92 - 12 - (live_h(s) ? live_h(s) + 12 : 0);
    /* the style's sizes give way to the rail, less the live block: the gaps first, then the tabs */
    if (EXT(tab_h) && ntabs > 0 && room > 0 && ntabs * tab_h + (ntabs - 1) * tab_gap > room) {
        tab_gap = 0;
        if (ntabs > 1 && room > ntabs * tab_h) tab_gap = (room - ntabs * tab_h) / (ntabs - 1);
        if (ntabs * tab_h > room) tab_h = room / ntabs;
    }
    for (int i = 0; i < ntabs; i++) {
        pb t = { rail.x + tab_in, rail.y + 92 + i * (tab_h + tab_gap), rail.w - 2 * tab_in, tab_h };
        draw_tab(ui, &s->tabs[i], t, i == s->tab, s->focus == 0, s->dim_rail);
    }
    draw_live(ui, s, rail);

    draw_head(ui, s, c, px, pw);
    ui->row_box_ok = 0;
    int n = rows - pin;
    int sel = s->focus ? s->sel : -1;
    int target = sel >= n ? n - 1 : sel;
    int first = first_visible(ui, s->items, n, target, bottom - top);
    /* rows hidden below: a marker under the last row shown says how many, in room kept for it */
    int mark_h = tg_ui_line_height(ui, TG_FONT_SMALL) + 8;
    if (!rows_fit(ui, s->items, n, first, bottom - top)) {
        bottom -= mark_h;
        first = first_visible(ui, s->items, n, target, bottom - top);
    }
    int y = top, end = top, more = 0;
    for (int i = first; i < n;) {
        const tg_ui_item *it = &s->items[i];
        int k = next_row(s->items, n, i) - i;
        if (it->kind == TG_ITEM_HERO) {
            int h = item_h(ui, it);
            if (y + h > bottom) { more = n - i; break; }
            int tw = (pw - P_HERO_GAP * (k - 1)) / k;
            for (int j = 0; j < k; j++) {
                pb r = { px + j * (tw + P_HERO_GAP), y, tw, h };
                draw_hero(ui, &s->items[i + j], r);
            }
            end = y + h;
            y += h + item_gap(ui, it);
            i += k;
            continue;
        }
        if (strip_item(it->kind)) {
            if (y + P_STRIP > bottom) { more = n - i; break; }
            pb r = { px, y, pw, P_STRIP };
            draw_strip(ui, it, k, r, sel - i, s->focus);
            end = y + P_STRIP;
            y += P_STRIP + P_STRIP_GAP;
            i += k;
            continue;
        }
        int h = item_h(ui, it);
        if (y + h > bottom) { more = n - i; break; }
        pb r = { px, y, pw, h };
        pane_row(ui, it, r, i == sel && s->focus == 1);
        if (i == sel) {
            ui->row_box[0] = r.x; ui->row_box[1] = r.y; ui->row_box[2] = r.w; ui->row_box[3] = r.h;
            ui->row_box_ok = 1;
        }
        end = y + h;
        y += h + item_gap(ui, it);
        i++;
    }
    if (more) {
        char m[32];
        snprintf(m, sizeof m, "···  %d more", more);
        tg_ui_text(ui, TG_FONT_SMALL, px + (pw - tg_ui_text_width(ui, TG_FONT_SMALL, m)) / 2, end + 6, m, C_ACCENT);
    }
    if (first > 0) tg_ui_text(ui, TG_FONT_SMALL, px + pw / 2, top - 28, "···", C_MUTED);
    for (int i = n, py = pin_y; i < rows; i++) {
        const tg_ui_item *it = &s->items[i];
        pb r = { px, py, pw, item_h(ui, it) };
        pane_row(ui, it, r, i == sel && s->focus == 1);
        py += r.h + item_gap(ui, it);
    }
    if (bar_index >= 0) {
        pb r = { px, bar_y, pw, P_BAR };
        draw_bar(ui, &s->items[bar_index], r, sel == bar_index && s->focus == 1);
        if (sel == bar_index) {
            ui->row_box[0] = r.x; ui->row_box[1] = r.y; ui->row_box[2] = r.w; ui->row_box[3] = r.h;
            ui->row_box_ok = 1;
        }
    }
    char line[400];
    if (s->focus == 0) {
        int enter = tg_ui_move(s->items, s->n, 0, 0) >= 0;
        snprintf(line, sizeof line, "UP DOWN  categories   ·   %sBACK  close", enter ? "OK  open   ·   " : "");
    } else {
        const char *k = sel >= 0 && sel < s->n ? pane_keys(&s->items[sel]) : NULL;
        if (k && s->hint && *s->hint) snprintf(line, sizeof line, "%s   ·   %s", k, s->hint);
        else snprintf(line, sizeof line, "%s", k ? k : s->hint ? s->hint : "");
    }
    hint_line(ui, px, hints_y, pw, line);
}

/* ---- the overlays ------------------------------------------------------- */

static void restore(tg_ui *ui, const uint32_t *save, pb r) {
    for (int y = 0; y < r.h; y++)
        memcpy(ui->px + (size_t)(r.y + y) * TG_UI_W + r.x, save + (size_t)y * r.w, (size_t)r.w * 4);
}

static void scrim(tg_ui *ui) {
    pb c = cbox(ui);
    tg_ui_rect(ui, c.x, c.y, c.w, c.h, 40, C_SCRIM);
}

static int wrap_lines(tg_ui *ui, int font, const char *text, int max_w, char out[3][160], int *n) {
    int lines = 0;
    const char *p = text;
    while (p && *p && lines < 3) {
        int take = (int)strlen(p);
        char buf[160];
        for (;;) {
            if (take > 159) take = 159;
            memcpy(buf, p, (size_t)take);
            buf[take] = 0;
            char *sp = strrchr(buf, ' ');
            if (tg_ui_text_width(ui, font, buf) <= max_w) break;
            if (!sp) { if (take > 1) take--; else break; continue; }
            take = (int)(sp - buf);
            if (take <= 0) break;
        }
        memcpy(out[lines], buf, (size_t)take + 1);
        out[lines][take] = 0;
        p += take;
        while (*p == ' ') p++;
        lines++;
    }
    *n = lines;
    return lines;
}

int tg_ui_dialog(tg_ui *ui, const char *title, const char *text, const char *ok, const char *alt, int danger) {
    pb c = cbox(ui);
    int w = 720, h = 410, x = c.x + (c.w - w) / 2, y = c.y + (c.h - h) / 2;
    pb box = { x, y, w, h };
    uint32_t *base = malloc((size_t)w * (size_t)h * 4);
    if (!base) return -1;
    scrim(ui);
    for (int r = 0; r < h; r++)
        memcpy(base + (size_t)r * w, ui->px + (size_t)(y + r) * TG_UI_W + x, (size_t)w * 4);
    int focus = danger ? 1 : 0;
    for (;;) {
        restore(ui, base, box);
        tg_ui_rect(ui, x, y, w, h, 32, C_MODAL);
        if (danger) tg_ui_outline(ui, x, y, w, h, 32, 2, 0x99ff6b6bu);
        else edge(ui, x, y, w, h, 32, 2, C_CARD_EDGE, 0);
        /* a danger question keeps the palette's text color: no band whose ink a theme sets */
        tg_ui_text(ui, TG_FONT_STRONG, x + 40, y + 30, title,
                   danger ? C_TEXT : title_band(ui, x + 8, y + 20, w - 16, 64, C_TEXT));
        if (text) {
            char lines[3][160];
            int nl = 0;
            wrap_lines(ui, TG_FONT_BODY, text, w - 80, lines, &nl);
            for (int i = 0; i < nl; i++) tg_ui_text(ui, TG_FONT_BODY, x + 40, y + 92 + i * 48, lines[i], C_MUTED);
        }
        int bw = (w - 3 * 28) / 2, by = y + h - 40 - 84, bh = 84;
        int bxx[2] = { x + 28, x + 28 + bw + 28 };
        const char *labels[2] = { ok, alt ? alt : "Cancel" };
        for (int i = 0; i < 2; i++) {
            int sel = i == focus;
            uint32_t fill = i == 0 ? (danger ? C_DANGER : C_ACCENT) : 0;
            if (sel) tg_ui_rect(ui, bxx[i], by, bw, bh, bh / 2, fill ? fill : C_ACCENT_DEEP);
            if (sel) tg_ui_outline(ui, bxx[i], by, bw, bh, bh / 2, 3, i == 0 ? (danger ? C_DANGER : C_ACCENT) : C_MUTED);
            else edge(ui, bxx[i], by, bw, bh, bh / 2, 2, i == 0 ? (danger ? C_DANGER : C_ACCENT) : C_MUTED, 0);
            int lw = tg_ui_text_width(ui, TG_FONT_STRONG, labels[i]);
            uint32_t ink = !sel ? (i == 0 ? (danger ? C_DANGER : C_ACCENT) : C_TEXT)
                               : fill ? (danger ? 0xffffffffu : C_ACCENT_INK) : C_ACCENT;
            tg_ui_text(ui, TG_FONT_STRONG, bxx[i] + (bw - lw) / 2, by + (bh - 48) / 2 + 2, labels[i], ink);
        }
        ui_state_dialog(ui, title, text, ok, alt, danger, focus);
        tg_ui_present(ui);
        int k = tg_ui_key(ui, -1);
        if (k == TG_UI_LEFT) focus = 0;
        if (k == TG_UI_RIGHT) focus = 1;
        if (k == TG_UI_OK || k == TG_UI_BACK || k == TG_UI_EXIT) {
            free(base);
            ui_state_modal_end(ui);
            return k == TG_UI_EXIT ? -1 : k == TG_UI_OK && focus == 0;
        }
    }
}

#define DETAIL_LINES 640

/* the longest prefix of text (at most len bytes, ending on a character) that fits max_w; one
 * character at least, so a narrow box still advances */
static int fit_bytes(tg_ui *ui, int font, const char *text, int len, int max_w) {
    char buf[256];
    int lo = 0, hi = len < 255 ? len : 255;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2, cut = mid;
        while (cut > lo && ((unsigned char)text[cut] & 0xc0) == 0x80) cut--;
        memcpy(buf, text, (size_t)cut);
        buf[cut] = 0;
        if (cut > lo && tg_ui_text_width(ui, font, buf) <= max_w) lo = cut;
        else hi = mid - 1;
    }
    if (lo) return lo;
    int one = 1;
    while (one < len && ((unsigned char)text[one] & 0xc0) == 0x80) one++;
    return one;
}

/* All of text, wrapped at spaces where it can and anywhere where it cannot; start[i] and len[i] are
 * line i's bytes. Returns the line count, DETAIL_LINES at most. */
static int wrap_all(tg_ui *ui, int font, const char *text, int max_w, int *start, int *len) {
    int n = 0, at = 0, total = (int)strlen(text);
    while (at < total && n < DETAIL_LINES) {
        int take = fit_bytes(ui, font, text + at, total - at, max_w);
        if (at + take < total) {
            int sp = take;
            while (sp > 1 && text[at + sp] != ' ') sp--;
            if (text[at + sp] == ' ' && sp > 0) take = sp;
        }
        start[n] = at;
        len[n++] = take;
        at += take;
        while (at < total && text[at] == ' ') at++;
    }
    return n;
}

#ifdef TG_HOST
static void detail_text(const char *title, const char *text, const int *start, const int *len, int n) {
    const char *path = getenv("TG_UI_TEXT");
    FILE *f = path ? fopen(path, "a") : NULL;
    if (!f) return;
    fprintf(f, "detail\t%s\n", title);
    for (int i = 0; i < n; i++) fprintf(f, "wrap\t%.*s\n", len[i], text + start[i]);
    fclose(f);
}
#endif

int tg_ui_detail(tg_ui *ui, const char *title, const char *text, int level) {
    pb c = cbox(ui);
    int w = 1040, h = 640, x = c.x + (c.w - w) / 2, y = c.y + (c.h - h) / 2;
    int pad = 40, top = y + 110, hint_y = y + h - 40 - 37;
    int lh = tg_ui_line_height(ui, TG_FONT_MONO);
    int vis = (hint_y - 16 - top) / lh;
    int start[DETAIL_LINES], len[DETAIL_LINES];
    int n = wrap_all(ui, TG_FONT_MONO, text, w - 2 * pad, start, len);
#ifdef TG_HOST
    detail_text(title, text, start, len, n);
#endif
    pb box = { x, y, w, h };
    uint32_t *base = malloc((size_t)w * (size_t)h * 4);
    if (!base) return -1;
    scrim(ui);
    for (int r = 0; r < h; r++)
        memcpy(base + (size_t)r * w, ui->px + (size_t)(y + r) * TG_UI_W + x, (size_t)w * 4);
    uint32_t tc = level == 2 ? C_DANGER : level == 1 ? TG_UI_DOT_AMBER : C_TEXT;
    int first = 0;
    for (;;) {
        restore(ui, base, box);
        tg_ui_rect(ui, x, y, w, h, 32, level ? C_DIAGNOSTIC_BG : C_MODAL);
        tg_ui_outline(ui, x, y, w, h, 32, 2, level == 2 ? 0x99ff6b6bu : level == 1 ? TG_UI_DOT_AMBER : C_CARD_EDGE);
        text_fit(ui, TG_FONT_STRONG, x + pad, y + 30, title, w - 2 * pad,
                 level ? tc : title_band(ui, x + 8, y + 20, w - 16, 64, tc));
        tg_ui_rect(ui, x + pad, y + 92, w - 2 * pad, 1, 0, C_LINE);
        for (int i = 0; i < vis && first + i < n; i++) {
            char buf[256];
            int k = len[first + i] < 255 ? len[first + i] : 255;
            memcpy(buf, text + start[first + i], (size_t)k);
            buf[k] = 0;
            tg_ui_text(ui, TG_FONT_MONO, x + pad, top + i * lh, buf,
                       level ? C_DIAGNOSTIC_TEXT : C_LOG_TEXT);
        }
        char hint[96];
        if (n > vis) snprintf(hint, sizeof hint, "UP DOWN  scroll   ·   OK  close   ·   %d-%d of %d", first + 1,
                              first + vis < n ? first + vis : n, n);
        else snprintf(hint, sizeof hint, "OK  close");
        hint_line(ui, x + pad, hint_y, w - 2 * pad, hint);
        ui_state_detail(ui, title, text, first, n);
        tg_ui_present(ui);
        int k = tg_ui_key(ui, -1);
        if (k == TG_UI_UP && first > 0) first--;
        if (k == TG_UI_DOWN && first + vis < n) first++;
        if (k == TG_UI_OK || k == TG_UI_BACK || k == TG_UI_LEFT || k == TG_UI_EXIT) {
            free(base);
            ui_state_modal_end(ui);
            return k == TG_UI_EXIT ? -1 : 0;
        }
    }
}

int tg_ui_dropdown(tg_ui *ui, const char *title, const char *const *options, int n, int current) {
    pb c = cbox(ui);
    if (n <= 0) return -1;
    int vis = n > 8 ? 8 : n;
    int w = 520, rowh = 62, h = 16 + 37 + 10 + vis * rowh + 16 + 52;
    int x = c.x + c.w - PAD - w, y = c.y + 214;
    int rx = 0, ry = 0, rw = 0, rh = 0;
    if (row_box(ui, &rx, &ry, &rw, &rh) == 0) {
        x = rw < w ? rx : rx + rw - w;   /* a pill narrower than the list: under its left edge */
        if (x < c.x + PAD) x = c.x + PAD;
        if (x + w > c.x + c.w - PAD) x = c.x + c.w - PAD - w;
        y = ry + rh + 8;
        if (y + h > c.y + c.h - PAD) y = ry - h - 8;
        if (y < c.y + PAD) y = c.y + PAD;
    }
    pb box = { x, y, w, h };
    uint32_t *base = malloc((size_t)w * (size_t)h * 4);
    if (!base) return -1;
    scrim(ui);
    for (int r = 0; r < h; r++)
        memcpy(base + (size_t)r * w, ui->px + (size_t)(y + r) * TG_UI_W + x, (size_t)w * 4);
    int sel = current >= 0 && current < n ? current : 0, start = 0;
    for (;;) {
        if (sel < start) start = sel;
        if (sel >= start + vis) start = sel - vis + 1;
        restore(ui, base, box);
        tg_ui_rect(ui, x, y, w, h, 24, C_MODAL);
        edge(ui, x, y, w, h, 24, 2, C_CARD_EDGE, 0);
        text_fit(ui, TG_FONT_SMALL, x + 22, y + 12, title, w - 44, C_ACCENT);
        for (int j = 0; j < vis && start + j < n; j++) {
            int i = start + j, oy = y + 16 + 37 + j * rowh;
            if (i == sel) {
                tg_ui_rect(ui, x + 12, oy, w - 24, rowh - 6, 14, C_PANE_SEL);
                tg_ui_outline(ui, x + 12, oy, w - 24, rowh - 6, 14, ring_w(ui) ? ring_w(ui) : 2, C_ACCENT);
            }
            text_fit(ui, TG_FONT_STRONG, x + 32, oy + (rowh - 6 - 48) / 2 + 2, options[i], w - 100,
                     i == current ? C_ACCENT : C_TEXT);
            if (i == current) dot(ui, x + w - 40, oy + (rowh - 6 - 14) / 2, C_ACCENT);
        }
        hint_line(ui, x + 22, y + h - 42, w - 44, "UP DOWN  choose   ·   OK  pick   ·   BACK");
        ui_state_dropdown(ui, title, options, n, current, sel);
        tg_ui_present(ui);
        int k = tg_ui_key(ui, -1);
        if (k == TG_UI_UP) sel = (sel - 1 + n) % n;
        else if (k == TG_UI_DOWN) sel = (sel + 1) % n;
        else if (k == TG_UI_OK || k == TG_UI_RIGHT || k == TG_UI_BACK || k == TG_UI_LEFT || k == TG_UI_EXIT) {
            free(base);
            ui_state_modal_end(ui);
            return k == TG_UI_EXIT ? -2 : k == TG_UI_OK || k == TG_UI_RIGHT ? sel : -1;
        }
    }
}
