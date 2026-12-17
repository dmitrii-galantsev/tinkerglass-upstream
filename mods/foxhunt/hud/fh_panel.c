// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_panel.h"
#include <limits.h>
#include <stdio.h>

#define ROW_Y0 (FH_PANEL_BY + 92)
#define ROW_H 52

static const char *const LABEL[FH_PANEL_ROWS] = {
    "Channel", "Width", "Learn antennas", "Phase log", "Lag check", "Arrow", "Minimap", "Target", "Logging", "Real View hunt", "Analog FPV", "Close",
};
static const char *const ARROW[] = { "3D", "Flat", "Off" };
static const char *const MAP[] = { "Heading up", "North up", "Off" };
static const char *const TARGET[] = { "Still", "Moving" };

const char *fh_view_label(int view) {
    switch (view) {
    case FH_VIEW_START: return "Opening";
    case FH_VIEW_ON: return "On";
    case FH_VIEW_FAILED: return "Unavailable";
    default: return "Off";
    }
}

void fh_panel_open(fh_panel *p) {
    p->open = 1;
    p->sel = 0;
}

static int cycle(int v, int n, int dir) { return ((v + dir) % n + n) % n; }

static int change(fh_cfg *cfg, int row, int dir) {
    switch (row) {
    case FH_ROW_ARROW: cfg->arrow = cycle(cfg->arrow, 3, dir); return 1;
    case FH_ROW_MINIMAP: cfg->minimap = cycle(cfg->minimap, 3, dir); return 1;
    case FH_ROW_TARGET: cfg->target = cycle(cfg->target, 2, dir); return 1;
    case FH_ROW_LOGGING: cfg->log = !cfg->log; return 1;
    case FH_ROW_WIDTH: cfg->width = cfg->width == 20 ? 10 : 20; return 1;
    default: return 0;
    }
}

int fh_panel_key(fh_panel *p, fh_cfg *cfg, int key, int *row) {
    if (!p->open) return FH_PANEL_NONE;
    switch (key) {
    case TG_UI_UP:
    case TG_UI_DOWN:
        do p->sel = cycle(p->sel, FH_PANEL_ROWS, key == TG_UI_UP ? -1 : 1);
        while (p->sel == FH_ROW_ANALOG && !p->analog);
        return FH_PANEL_NONE;
    case TG_UI_LEFT:
    case TG_UI_RIGHT:
        if (!change(cfg, p->sel, key == TG_UI_RIGHT ? 1 : -1)) return FH_PANEL_NONE;
        if (row) *row = p->sel;
        return FH_PANEL_CHANGED;
    case TG_UI_OK:
        if (p->sel == FH_ROW_CLOSE) { p->open = 0; return FH_PANEL_CLOSED; }
        if (p->sel == FH_ROW_VIEW || p->sel == FH_ROW_ANALOG || p->sel == FH_ROW_CHANNEL || p->sel == FH_ROW_LEARN || p->sel == FH_ROW_PLOG || p->sel == FH_ROW_LAG) {
            p->open = 0;
            if (row) *row = p->sel;
            return FH_PANEL_RUN;
        }
        change(cfg, p->sel, 1);
        if (row) *row = p->sel;
        return FH_PANEL_CHANGED;
    case TG_UI_BACK: p->open = 0; return FH_PANEL_CLOSED;
    case TG_UI_EXIT: return FH_PANEL_EXIT;
    default: return FH_PANEL_NONE;
    }
}

void fh_panel_cal_text(const fh_hud_in *in, char *out, size_t n) {
    static const char *const GRADE[] = { "", "Rough", "Usable", "Good" };
    if (!in->has_cal || in->cal_grade < 1 || in->cal_grade > 3) snprintf(out, n, "None");
    else snprintf(out, n, "%s, %s", in->cal_mode == FH_CAL_FULL ? "Full" : "Quick", GRADE[in->cal_grade]);
}

static int text(fh_canvas *c, tg_ui *ui, int font, int x, int cy, const char *s, uint32_t argb, int align) {
    const int w = tg_ui_text_width(ui, font, s), lh = tg_ui_line_height(ui, font);
    if (align == 1) x -= w;
    else if (align == 2) x -= w / 2;
    tg_ui_text(ui, font, x, cy - lh / 2, s, argb);
    fh_cv_mark(c, x, cy - lh / 2, w, lh);
    return w;
}

void fh_panel_draw(const fh_panel *p, fh_canvas *c, tg_ui *ui, const fh_cfg *cfg, const fh_hud_in *in) {
    const uint32_t INK = 0xffe8f6ffu, DIM = 0xff7f9bb0u, CYAN = 0xff34e5ffu;
    fh_fill_rrect(c, FH_PANEL_BX, FH_PANEL_BY, FH_PANEL_BW, FH_PANEL_BH, 28, 0xff08121fu);
    fh_stroke_rrect(c, FH_PANEL_BX, FH_PANEL_BY, FH_PANEL_BW, FH_PANEL_BH, 28, 2, 0x8050d7ffu);
    text(c, ui, TG_FONT_STRONG, FH_PANEL_BX + 40, FH_PANEL_BY + 52, "Fox Hunt", CYAN, 0);
    for (int i = 0; i < FH_PANEL_ROWS; i++) {
        if (!p->analog && i == FH_ROW_ANALOG) continue;
        const int y = ROW_Y0 + (i - (!p->analog && i == FH_ROW_CLOSE)) * ROW_H, sel = i == p->sel;
        char val[64] = "";
        switch (i) {
        case FH_ROW_CHANNEL:
            if (cfg->freq_mhz) snprintf(val, sizeof val, "%d", cfg->freq_mhz);
            else snprintf(val, sizeof val, "Pick");
            break;
        case FH_ROW_WIDTH: snprintf(val, sizeof val, "%d MHz", cfg->width == 20 ? 20 : 10); break;
        case FH_ROW_LEARN: fh_panel_cal_text(in, val, sizeof val); break;
        case FH_ROW_PLOG: snprintf(val, sizeof val, "%s", p->plog[0] ? p->plog : "Off"); break;
        case FH_ROW_LAG:
            if (in->lag_ms == INT_MIN) snprintf(val, sizeof val, "Not run");
            else snprintf(val, sizeof val, "%d ms", in->lag_ms);
            break;
        case FH_ROW_ARROW: snprintf(val, sizeof val, "%s", ARROW[cfg->arrow < 0 || cfg->arrow > 2 ? 0 : cfg->arrow]); break;
        case FH_ROW_MINIMAP: snprintf(val, sizeof val, "%s", MAP[cfg->minimap < 0 || cfg->minimap > 2 ? 0 : cfg->minimap]); break;
        case FH_ROW_TARGET: snprintf(val, sizeof val, "%s", TARGET[cfg->target ? 1 : 0]); break;
        case FH_ROW_VIEW: snprintf(val, sizeof val, "%s", fh_view_label(p->view)); break;
        case FH_ROW_LOGGING:
            if (!cfg->log) snprintf(val, sizeof val, "Off");
            else snprintf(val, sizeof val, "%u MB, %u MB free", (unsigned)in->log_mb, (unsigned)in->free_mb);
            break;
        default: break;
        }
        if (sel) {
            fh_fill_rrect(c, FH_PANEL_BX + 24, y, FH_PANEL_BW - 48, ROW_H - 8, 18, 0xff10263bu);
            fh_stroke_rrect(c, FH_PANEL_BX + 24, y, FH_PANEL_BW - 48, ROW_H - 8, 18, 2, CYAN);
        }
        text(c, ui, TG_FONT_STRONG, FH_PANEL_BX + 52, y + (ROW_H - 8) / 2, LABEL[i], sel ? INK : 0xffb4cadcu, 0);
        if (val[0]) text(c, ui, TG_FONT_BODY, FH_PANEL_BX + FH_PANEL_BW - 52, y + (ROW_H - 8) / 2, val, sel ? CYAN : DIM, 1);
    }
    text(c, ui, TG_FONT_SMALL, FH_PANEL_BX + FH_PANEL_BW / 2, FH_PANEL_BY + FH_PANEL_BH - 40,
         "Up Down  Left Right change  OK  Back", DIM, 2);
}
