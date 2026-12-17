// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_pick.h"
#include "fh_hud.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BG 0xff03060bu
#define CARD 0xff08121fu
#define EDGE 0x8050d7ffu
#define SEL_FILL 0xff10263bu
#define INK 0xffe8f6ffu
#define SOFT 0xffb4cadcu
#define DIM 0xff7f9bb0u
#define FAINT 0xff3a4a5cu
#define CYAN 0xff34e5ffu
#define AMBER 0xffffa31au
#define RED 0xffff5a4au

#define CX 460
#define CW 1000
#define TOP_H 104
#define ROW_H 62
#define HEAD_H 44

static const char *const IC_CLOCK[] = { "M12 3 A9 9 0 1 0 12 21 A9 9 0 1 0 12 3 Z", "M12 7 V12 L15.5 14.5", NULL };
static const char *const IC_RADAR[] = { "M4 8.5 L13.5 18 M4 8.5 A9.5 9.5 0 0 0 13.5 18", "M9 15.5 L6 21 M4 21 H10",
                                        "M15.5 5 A5 5 0 0 1 19 8.5", "M15.5 1.5 A8.5 8.5 0 0 1 22.5 8.5", NULL };
static const char *const IC_PICTURE[] = { "M3 5 H21 V19 H3 Z", "M3 16 L9 11 L13 15 L16 12 L21 16", NULL };
static const char *const IC_RADIO[] = { "M12 11 V21 M8.5 21 H15.5", "M8.2 5.8 A6 6 0 0 0 8.2 14.2",
                                        "M15.8 5.8 A6 6 0 0 1 15.8 14.2", "M4.8 2.8 A10.5 10.5 0 0 0 4.8 17.2", NULL };
static const char *const IC_TYPE[] = { "M3 6 H21 V18 H3 Z", "M7.5 10 V14 M12 10 V14 M16.5 10 V14", NULL };
static const char *const IC_WIDTH[] = { "M5 5 V19 M19 5 V19", "M8.5 12 H15.5", NULL };
static const char *const IC_LOCK[] = { "M7.5 11 V8 A4.5 4.5 0 0 1 16.5 8 V11", "M5 11 H19 V21 H5 Z", NULL };

static int cmp_rms(const void *a, const void *b) {
    const double x = ((const fh_chan *)a)->rms, y = ((const fh_chan *)b)->rms;
    return (x < y) - (x > y);
}

int fh_pick_parse(const char *text, fh_chan *out, int max) {
    static fh_chan all[128];
    int n = 0;
    for (const char *p = text; p && *p && n < 128;) {
        const char *nl = strchr(p, '\n');
        char line[160];
        const size_t len = nl ? (size_t)(nl - p) : strlen(p);
        snprintf(line, sizeof line, "%.*s", (int)(len < sizeof line ? len : sizeof line - 1), p);
        p = nl ? nl + 1 : NULL;
        char *tok[10], *save = NULL;
        int nt = 0;
        for (char *t = strtok_r(line, " \t\r", &save); t && nt < 10; t = strtok_r(NULL, " \t\r", &save)) tok[nt++] = t;
        if (nt < 7 || tok[0][0] == '#' || tok[0][1]) continue;
        fh_chan c = { tok[0][0], atoi(tok[1]), atoi(tok[2]), atoi(tok[nt - 2]), atoi(tok[nt - 1]) != 0, atof(tok[4]) };
        if (nt >= 10 && atof(tok[5]) > c.rms) c.rms = atof(tok[5]);
        if (c.ch < 1 || c.ch > 8 || c.mhz < FH_PICK_MIN_MHZ || c.mhz > FH_PICK_MAX_MHZ || !(c.rms >= 0)) continue;
        int dup = -1;
        for (int i = 0; i < n && dup < 0; i++) if (all[i].mhz == c.mhz) dup = i;
        if (dup < 0) all[n++] = c;
        else if (c.video && !all[dup].video) all[dup] = c;
    }
    qsort(all, (size_t)n, sizeof *all, cmp_rms);
    if (n > max) n = max;
    memcpy(out, all, (size_t)n * sizeof *out);
    return n;
}

void fh_pick_init(fh_pick *p, int last_mhz, int width) {
    memset(p, 0, sizeof *p);
    p->last_mhz = last_mhz >= FH_PICK_MIN_MHZ && last_mhz <= FH_PICK_MAX_MHZ ? last_mhz : 0;
    p->width = width == 20 ? 20 : 10;
    p->age_min = -1;
    p->search_s = -1;
    p->edit_mhz = p->last_mhz ? p->last_mhz : 5695;
}

int fh_pick_rows(const fh_pick *p, int kind[FH_PICK_ROWS], int idx[FH_PICK_ROWS]) {
    int n = 0;
    if (p->last_mhz) { kind[n] = FH_PR_LAST; idx[n++] = 0; }
    if (!p->search_off) { kind[n] = FH_PR_SEARCH; idx[n++] = 0; }
    for (int i = 0; i < p->nchan && i < FH_PICK_CHANS; i++) { kind[n] = FH_PR_CHAN; idx[n++] = i; }
    kind[n] = FH_PR_TYPE; idx[n++] = 0;
    kind[n] = FH_PR_WIDTH; idx[n++] = 0;
    return n;
}

void fh_pick_home(fh_pick *p) {
    int kind[FH_PICK_ROWS], idx[FH_PICK_ROWS];
    const int n = fh_pick_rows(p, kind, idx);
    p->sel = 0;
    for (int i = 0; i < n; i++) if (kind[i] == FH_PR_LAST || kind[i] == FH_PR_CHAN) { p->sel = i; return; }
    for (int i = 0; i < n; i++) if (kind[i] == FH_PR_SEARCH) p->sel = i;
}

static int clamp_mhz(int v) { return v < FH_PICK_MIN_MHZ ? FH_PICK_MIN_MHZ : v > FH_PICK_MAX_MHZ ? FH_PICK_MAX_MHZ : v; }

static int edit_key(fh_pick *p, int key, int *mhz) {
    static const int place[4] = { 1000, 100, 10, 1 };
    switch (key) {
    case TG_UI_LEFT: p->digit = (p->digit + 3) % 4; break;
    case TG_UI_RIGHT: p->digit = (p->digit + 1) % 4; break;
    case TG_UI_UP: p->edit_mhz = clamp_mhz(p->edit_mhz + place[p->digit]); break;
    case TG_UI_DOWN: p->edit_mhz = clamp_mhz(p->edit_mhz - place[p->digit]); break;
    case TG_UI_OK: p->editing = 0; *mhz = p->edit_mhz; return FH_PICK_TAKE;
    case TG_UI_BACK: p->editing = 0; p->edit_mhz = p->edit_was; break;
    case TG_UI_EXIT: return FH_PICK_EXIT;
    default: break;
    }
    return FH_PICK_NONE;
}

int fh_pick_key(fh_pick *p, int key, int *mhz) {
    if (p->editing) return edit_key(p, key, mhz);
    int kind[FH_PICK_ROWS], idx[FH_PICK_ROWS];
    const int n = fh_pick_rows(p, kind, idx);
    if (p->sel >= n) p->sel = n - 1;
    const int k = kind[p->sel];
    switch (key) {
    case TG_UI_UP: p->sel = (p->sel + n - 1) % n; return FH_PICK_NONE;
    case TG_UI_DOWN: p->sel = (p->sel + 1) % n; return FH_PICK_NONE;
    case TG_UI_LEFT:
    case TG_UI_RIGHT:
        if (k != FH_PR_WIDTH) return FH_PICK_NONE;
        p->width = p->width == 20 ? 10 : 20;
        return FH_PICK_WIDTH;
    case TG_UI_OK:
        switch (k) {
        case FH_PR_LAST: *mhz = p->last_mhz; return FH_PICK_TAKE;
        case FH_PR_CHAN: *mhz = p->chan[idx[p->sel]].mhz; return FH_PICK_TAKE;
        case FH_PR_SEARCH: return p->search_off || p->search_s >= 0 ? FH_PICK_NONE : FH_PICK_SEARCH;
        case FH_PR_TYPE: p->editing = 1; p->digit = 2; p->edit_was = p->edit_mhz; return FH_PICK_NONE;
        default: p->width = p->width == 20 ? 10 : 20; return FH_PICK_WIDTH;
        }
    case TG_UI_BACK: return FH_PICK_BACK;
    case TG_UI_EXIT: return FH_PICK_EXIT;
    default: return FH_PICK_NONE;
    }
}

static uint32_t mix(uint32_t k, uint32_t v) { return (k ^ v) * 16777619u; }

uint32_t fh_pick_hash(const fh_pick *p) {
    uint32_t k = 2166136261u;
    const int v[] = { p->screen, p->nchan, p->age_min, p->last_mhz, p->width, p->search_s, p->search_off, p->sel,
                      p->editing, p->edit_mhz, p->digit, p->take_mhz, p->take_bw, p->take_s, p->tone, p->leased };
    for (unsigned i = 0; i < sizeof v / sizeof *v; i++) k = mix(k, (uint32_t)v[i]);
    for (int i = 0; i < p->nchan; i++) k = mix(mix(k, (uint32_t)p->chan[i].mhz), (uint32_t)p->chan[i].dbm);
    for (const char *s = p->note; *s; s++) k = mix(k, (uint8_t)*s);
    for (const char *s = p->detail; *s; s++) k = mix(k, (uint8_t)*s);
    return k;
}

/* ---- drawing ---------------------------------------------------------------------------------------------------- */

typedef struct { fh_canvas *c; tg_ui *ui; uint8_t *buf; } pen;

static int text(pen *g, int font, int x, int cy, const char *s, uint32_t argb, int align) {
    const int w = tg_ui_text_width(g->ui, font, s), lh = tg_ui_line_height(g->ui, font);
    if (align == 1) x -= w;
    else if (align == 2) x -= w / 2;
    tg_ui_text(g->ui, font, x, cy - lh / 2, s, argb);
    fh_cv_mark(g->c, x, cy - lh / 2, w, lh);
    return w;
}

static void icon(pen *g, const char *const *paths, int x, int cy, int size, uint32_t argb) {
    fh_icon_paths(g->c, g->buf, paths, x, cy - size / 2, size, 2.2f, argb);
}

static void chip(pen *g, const fh_pick *p, int right, int cy) {
    if (!p->note[0]) return;
    const uint32_t c = p->tone == FH_TONE_RED ? RED : AMBER;
    const int w = tg_ui_text_width(g->ui, TG_FONT_SMALL, p->note) + 40;
    fh_fill_rrect(g->c, right - w, cy - 22, w, 44, 14, 0xff1a1208u);
    fh_stroke_rrect(g->c, right - w, cy - 22, w, 44, 14, 2, c);
    text(g, TG_FONT_SMALL, right - w / 2, cy, p->note, c, 2);
}

static void card(pen *g, int x, int y, int w, int h) {
    fh_fill_rrect(g->c, x, y, w, h, 28, CARD);
    fh_stroke_rrect(g->c, x, y, w, h, 28, 2, EDGE);
}

static void row(pen *g, const fh_pick *p, int i, int kind, int ci, int y) {
    const int sel = i == p->sel, cy = y + (ROW_H - 8) / 2;
    char label[32] = "", val[32] = "";
    const char *const *ic = NULL;
    uint32_t lc = sel ? INK : SOFT, vc = sel ? CYAN : DIM, icc = sel ? CYAN : DIM;
    if (sel) {
        fh_fill_rrect(g->c, CX + 24, y, CW - 48, ROW_H - 8, 18, SEL_FILL);
        fh_stroke_rrect(g->c, CX + 24, y, CW - 48, ROW_H - 8, 18, 2, CYAN);
    }
    switch (kind) {
    case FH_PR_LAST:
        ic = IC_CLOCK;
        snprintf(label, sizeof label, "Last");
        snprintf(val, sizeof val, "%d  \xc2\xb7  %d", p->last_mhz, p->width);
        break;
    case FH_PR_SEARCH:
        ic = IC_RADAR;
        if (p->search_s >= 0) { snprintf(label, sizeof label, "Search"); snprintf(val, sizeof val, "%d s", p->search_s); vc = AMBER; icc = AMBER; }
        else if (p->search_off) { snprintf(label, sizeof label, "Search off"); lc = vc = icc = FAINT; }
        else snprintf(label, sizeof label, "Search");
        break;
    case FH_PR_CHAN: {
        const fh_chan *ch = &p->chan[ci];
        if (ch->video) ic = IC_PICTURE;
        snprintf(label, sizeof label, "%c%d %d", ch->band, ch->ch, ch->mhz);
        snprintf(val, sizeof val, "%d", ch->dbm);
        const double full = p->chan[0].rms > 0 ? p->chan[0].rms : 1;
        const int bw = 300, bx = CX + CW - 180 - bw, fill = (int)(bw * (ch->rms / full));
        fh_fill_rrect(g->c, bx, cy - 6, bw, 12, 6, 0xff16283au);
        if (fill > 12) fh_fill_rrect(g->c, bx, cy - 6, fill, 12, 6, sel ? CYAN : 0xff3f8fb0u);
        break;
    }
    case FH_PR_TYPE:
        ic = IC_TYPE;
        snprintf(label, sizeof label, "Type");
        if (!p->editing) snprintf(val, sizeof val, "%d", p->edit_mhz);
        break;
    default:
        ic = IC_WIDTH;
        snprintf(label, sizeof label, "Width");
        snprintf(val, sizeof val, "%d MHz", p->width);
        break;
    }
    if (ic) icon(g, ic, CX + 52, cy, 32, icc);
    text(g, TG_FONT_STRONG, CX + 104, cy, label, lc, 0);
    if (kind == FH_PR_TYPE && p->editing) {
        char d[2] = "";
        int x = CX + CW - 52;
        for (int k = 3; k >= 0; k--) {
            int v = p->edit_mhz;
            for (int j = 3; j > k; j--) v /= 10;
            d[0] = (char)('0' + v % 10);
            const int w = tg_ui_text_width(g->ui, TG_FONT_STRONG, d);
            x -= w;
            text(g, TG_FONT_STRONG, x, cy, d, k == p->digit ? CYAN : INK, 0);
            if (k == p->digit) fh_fill_rect(g->c, x, cy + 20, w, 3, CYAN);
            x -= 4;
        }
    } else if (val[0]) text(g, TG_FONT_BODY, CX + CW - 52, cy, val, vc, 1);
}

static void draw_pick(pen *g, const fh_pick *p) {
    int kind[FH_PICK_ROWS], idx[FH_PICK_ROWS];
    const int n = fh_pick_rows(p, kind, idx), ch = TOP_H + n * ROW_H + HEAD_H + 20, cy = 540 - ch / 2;
    card(g, CX, cy, CW, ch);
    text(g, TG_FONT_STRONG, CX + 40, cy + 52, "Fox Hunt", CYAN, 0);
    chip(g, p, CX + CW - 40, cy + 52);
    int y = cy + TOP_H;
    for (int i = 0; i < n; i++) {
        const int first_found = kind[i] == FH_PR_CHAN ? idx[i] == 0 : kind[i] == FH_PR_TYPE && kind[i - 1] == FH_PR_SEARCH;
        if (first_found) {
            char age[16];
            if (p->age_min < 0) snprintf(age, sizeof age, "None");
            else if (p->age_min < 60) snprintf(age, sizeof age, "%d min", p->age_min);
            else snprintf(age, sizeof age, "%d h", p->age_min / 60);
            text(g, TG_FONT_SMALL, CX + 52, y + HEAD_H / 2 - 4, "Found", DIM, 0);
            text(g, TG_FONT_SMALL, CX + CW - 52, y + HEAD_H / 2 - 4, age, DIM, 1);
            y += HEAD_H;
        }
        row(g, p, i, kind[i], idx[i], y);
        y += ROW_H;
    }
}

static void draw_take(pen *g, const fh_pick *p) {
    const int w = 640, h = 360, x = 960 - w / 2, y = 540 - h / 2;
    card(g, x, y, w, h);
    icon(g, IC_RADIO, 960 - 40, y + 96, 80, AMBER);
    char s[32];
    text(g, TG_FONT_TITLE, 960, y + 190, "Radio", INK, 2);
    snprintf(s, sizeof s, "%d s", p->take_s);
    text(g, TG_FONT_STRONG, 960, y + 250, s, AMBER, 2);
    snprintf(s, sizeof s, "%d  \xc2\xb7  %d", p->take_mhz, p->take_bw);
    text(g, TG_FONT_BODY, 960, y + 305, s, DIM, 2);
}

static void draw_note(pen *g, const fh_pick *p) {
    const int w = 640, h = 320, x = 960 - w / 2, y = 540 - h / 2;
    card(g, x, y, w, h);
    icon(g, IC_LOCK, 960 - 36, y + 90, 72, p->tone == FH_TONE_RED ? RED : AMBER);
    text(g, TG_FONT_TITLE, 960, y + 180, p->note, INK, 2);
    if (p->detail[0]) text(g, TG_FONT_BODY, 960, y + 245, p->detail, DIM, 2);
}

void fh_pick_draw(const fh_pick *p, fh_canvas *c, tg_ui *ui, uint8_t *icon_buf) {
    pen g = { c, ui, icon_buf };
    fh_cv_unclip(c);
    fh_fill_rect(c, 0, 0, TG_UI_W, TG_UI_H, BG);
    if (p->screen == FH_SCR_TAKE) draw_take(&g, p);
    else if (p->screen == FH_SCR_NOTE) draw_note(&g, p);
    else draw_pick(&g, p);
}
