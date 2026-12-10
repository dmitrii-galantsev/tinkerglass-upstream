// SPDX-License-Identifier: AGPL-3.0-or-later
/* What Fox Hunt shows, for tg ui: PICK, TAKE, the note, the panel, Learn antennas and the hunt, with the
 * rows as they are drawn (so `tg ui set Width 20` works) and the hunt's live numbers. Read-only: nothing
 * here touches the radio, the recorder or the engine. */
#include "fh_report.h"
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "tg_ui.h"
#include "../hud/fh_screens.h"

#define RMAX 12
#define FMAX 16

static tg_ui_report_row rows[RMAX];
static char lab[RMAX][40], val[RMAX][48];
static tg_ui_report_field fields[FMAX];
static char fk[FMAX][16], fv[FMAX][40];

static const char *const OPT_WIDTH[] = { "10 MHz", "20 MHz" };
static const char *const OPT_ARROW[] = { "3D", "Flat", "Off" };
static const char *const OPT_MAP[] = { "Heading up", "North up", "Off" };
static const char *const OPT_TARGET[] = { "Still", "Moving" };

static tg_ui_report_row *row(tg_ui_report *r, const char *label, int kind) {
    if (r->nrows >= RMAX) return NULL;
    const int i = r->nrows++;
    snprintf(lab[i], sizeof lab[i], "%s", label);
    val[i][0] = 0;
    rows[i] = (tg_ui_report_row){ .label = lab[i], .value = val[i], .kind = kind };
    return &rows[i];
}

static tg_ui_report_row *value(tg_ui_report_row *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static tg_ui_report_row *value(tg_ui_report_row *w, const char *fmt, ...) {
    if (!w) return w;
    const int i = (int)(w - rows);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(val[i], sizeof val[i], fmt, ap);
    va_end(ap);
    return w;
}

static void choices(tg_ui_report_row *w, const char *const *options, int n) {
    if (!w) return;
    w->options = options;
    w->noptions = n;
}

static void field(int *n, const char *key, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void field(int *n, const char *key, const char *fmt, ...) {
    if (*n >= FMAX) return;
    snprintf(fk[*n], sizeof fk[*n], "%s", key);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(fv[*n], sizeof fv[*n], fmt, ap);
    va_end(ap);
    fields[*n] = (tg_ui_report_field){ fk[*n], fv[*n] };
    (*n)++;
}

static uint32_t hash(uint32_t k, const char *s) {
    for (; s && *s; s++) k = (k ^ (uint8_t)*s) * 16777619u;
    return k;
}

static const char *fh_cal_word(int verdict) {
    return verdict == FH_CAL_PASS ? "Pass" : verdict == FH_CAL_USABLE ? "Usable"
         : verdict == FH_CAL_TURNING ? "Turning" : "Failed";
}

/* The calibration chip's progress and the scores, as fh_screens_cal shows them. */
static void cal_rows(tg_ui_report *r, const fh_hud_in *in) {
    float band[3];
    for (int b = 0; b < 3; b++) {
        int n = 0;
        for (int s = 0; s < FH_CAL_SECTORS; s++) n += in->cal.looks[b * FH_CAL_SECTORS + s] >= 4;
        band[b] = n / (float)FH_CAL_SECTORS;
    }
    value(row(r, "Coverage", TG_ITEM_ROW), "%d%%", (int)lroundf((band[0] + band[1] + band[2]) / 3 * 100));
    value(row(r, "Up", TG_ITEM_ROW), "%d%%", (int)lroundf(band[0] * 100));
    value(row(r, "Level", TG_ITEM_ROW), "%d%%", (int)lroundf(band[1] * 100));
    value(row(r, "Down", TG_ITEM_ROW), "%d%%", (int)lroundf(band[2] * 100));
    if (in->cal.verdict != FH_CAL_TURNING) {
        value(row(r, "Fit", TG_ITEM_ROW), "%.1f dB", (double)in->cal.resid);
        value(row(r, "Split", TG_ITEM_ROW), "%.1f dB", (double)in->cal.split);
        value(row(r, "Spread", TG_ITEM_ROW), "%.1f dB", (double)in->cal.discr);
        value(row(r, "Front/back", TG_ITEM_ROW), "%.0f dB", (double)in->cal.fb);
        value(row(r, "Cover", TG_ITEM_ROW), "%.0f%%", (double)in->cal.cover);
    }
    value(row(r, "Verdict", TG_ITEM_ROW), "%s", fh_cal_word(in->cal.verdict));
}

/* The distance as the hunt shows it: a band while the range is not honest, else "~<n> m". */
static void range_text(char *out, size_t n, const fh_hud *h, const fh_hud_in *in, const fh_cfg *c) {
    const int ds = h->state;
    const int known = (ds == FH_ST_FIX || ds == FH_ST_BEHIND || ds == FH_ST_NEAR || ds == FH_ST_STALE || ds == FH_ST_LOST) &&
                      in->dist_m > 0;
    static const char *const BAND[4] = { "Very near", "Near", "Mid", "Far" };
    if (!known) snprintf(out, n, "--");
    else if (in->dist_f > 3) snprintf(out, n, "%s", BAND[in->band > 3 ? 3 : in->band]);
    else if (c->units == FH_UNITS_FT) snprintf(out, n, "~%d ft", (int)lroundf(in->dist_m / 0.3048f));
    else snprintf(out, n, "~%d m", (int)lroundf(in->dist_m));
}

static void pick_rows(tg_ui_report *r, const fh_pick *p) {
    int kind[FH_PICK_ROWS], idx[FH_PICK_ROWS];
    const int n = fh_pick_rows(p, kind, idx);
    for (int i = 0; i < n; i++) {
        switch (kind[i]) {
        case FH_PR_LAST:
            value(row(r, "Last", TG_ITEM_ACTION), "%d  \xc2\xb7  %d", p->last_mhz, p->width);
            break;
        case FH_PR_SEARCH: {
            tg_ui_report_row *w = row(r, p->search_off ? "Search off" : "Search", TG_ITEM_ACTION);
            if (p->search_s >= 0) value(w, "%d s", p->search_s);
            break;
        }
        case FH_PR_CHAN: {
            const fh_chan *ch = &p->chan[idx[i]];
            char name[40];
            snprintf(name, sizeof name, "%c%d %d", ch->band, ch->ch, ch->mhz);
            value(row(r, name, TG_ITEM_ACTION), "%d%s", ch->dbm, ch->video ? "  video" : "");
            break;
        }
        case FH_PR_TYPE:
            value(row(r, "Type", TG_ITEM_ACTION), "%d", p->edit_mhz);
            break;
        default:
            choices(value(row(r, "Width", TG_ITEM_CHOICE), "%d MHz", p->width), OPT_WIDTH, 2);
            break;
        }
    }
}

void fh_report(tg_ui *ui, fh_flow *f, const fh_hud *h, const fh_hud_in *in, const fh_cfg *c, int fps, uint64_t now_ms) {
    static uint32_t last_key;
    static int64_t last_fields_ms;
    if (!tg_ui_report_wanted(ui)) return;
    tg_ui_report rep;
    memset(&rep, 0, sizeof rep);
    rep.rows = rows;
    rep.sel = -1;
    int nf = 0;
    fh_radio radio;
    int armed = 0, service = 0;
    if (f) {
        pthread_mutex_lock(&f->mu);
        radio = f->radio;
        armed = f->armed;
        service = f->service;
        pthread_mutex_unlock(&f->mu);
    } else memset(&radio, 0, sizeof radio);
    const int fs = f ? f->screen : FH_FLOW_HUNT;
    const int hunt_mhz = f ? f->hunt_mhz : 0, hunt_bw = f ? f->hunt_bw : 0;

    if (fs == FH_FLOW_NOTE) {
        rep.screen = "note";
        rep.title = f->pick.note;
        rep.note_failed = f->pick.tone == FH_TONE_RED;
        if (f->pick.detail[0]) value(row(&rep, "Channel", TG_ITEM_ROW), "%s", f->pick.detail);
    } else if (fs == FH_FLOW_TAKE) {
        rep.screen = "take";
        rep.title = "Radio";
        value(row(&rep, "Radio", TG_ITEM_ROW), "%d s", f->pick.take_s);
        value(row(&rep, "Channel", TG_ITEM_ROW), "%d  \xc2\xb7  %d", f->pick.take_mhz, f->pick.take_bw);
    } else if (fs == FH_FLOW_PICK) {
        rep.screen = "pick";
        rep.title = "Fox Hunt";
        rep.sel = f->pick.sel;
        rep.note = f->pick.note[0] ? f->pick.note : NULL;
        rep.note_failed = f->pick.tone == FH_TONE_RED;
        pick_rows(&rep, &f->pick);
    } else if (in->state == FH_ST_CAL || in->cal.active) {
        rep.screen = "cal";
        rep.title = "Learn antennas";
        cal_rows(&rep, in);
        field(&nf, "state", "%s", fh_state_word(in));
        field(&nf, "cal", "%s", fh_cal_word(in->cal.verdict));
        tg_ui_report_screen(ui, &rep);
        tg_ui_report_fields(ui, fields, nf);
        return;
    } else if (h->panel.open) {
        rep.screen = "panel";
        rep.title = "Fox Hunt";
        rep.sel = h->panel.sel;
        tg_ui_report_row *ch = row(&rep, "Channel", TG_ITEM_ACTION);
        if (c->freq_mhz) value(ch, "%d", c->freq_mhz); else value(ch, "Pick");
        choices(value(row(&rep, "Width", TG_ITEM_CHOICE), "%d MHz", c->width == 20 ? 20 : 10), OPT_WIDTH, 2);
        value(row(&rep, "Learn antennas", TG_ITEM_ACTION), "%s", in->has_cal ? "Saved" : "None");
        value(row(&rep, "Sync wiggle", TG_ITEM_ACTION), "5 s");
        if (in->lag_ms == INT_MIN) value(row(&rep, "Lag check", TG_ITEM_ACTION), "Not run");
        else value(row(&rep, "Lag check", TG_ITEM_ACTION), "%d ms", in->lag_ms);
        choices(value(row(&rep, "Arrow", TG_ITEM_CHOICE), "%s", OPT_ARROW[c->arrow < 0 || c->arrow > 2 ? 0 : c->arrow]), OPT_ARROW, 3);
        choices(value(row(&rep, "Minimap", TG_ITEM_CHOICE), "%s", OPT_MAP[c->minimap < 0 || c->minimap > 2 ? 0 : c->minimap]), OPT_MAP, 3);
        choices(value(row(&rep, "Target", TG_ITEM_CHOICE), "%s", OPT_TARGET[c->target ? 1 : 0]), OPT_TARGET, 2);
        value(row(&rep, "Logging", TG_ITEM_TOGGLE), "%s", c->log ? "On" : "Off");
        row(&rep, "Close", TG_ITEM_ACTION);
    } else {
        char range[24];
        rep.screen = "hunt";
        rep.title = fh_state_word(in);
        range_text(range, sizeof range, h, in, c);
        field(&nf, "state", "%s", fh_state_word(in));
        field(&nf, "channel", "%d", hunt_mhz ? hunt_mhz : h->radio_mhz ? h->radio_mhz : in->mhz);
        field(&nf, "bw", "%d", hunt_bw ? hunt_bw : h->radio_bw ? h->radio_bw : c->width);
        if (in->level_db > -127) field(&nf, "level_db", "%d", (int)lroundf(in->level_db));
        else field(&nf, "level_db", "--");
        if (in->ant_db[0] > -127) field(&nf, "ant", "%d %d %d %d", (int)lroundf(in->ant_db[0]), (int)lroundf(in->ant_db[1]),
                                       (int)lroundf(in->ant_db[2]), (int)lroundf(in->ant_db[3]));
        else field(&nf, "ant", "-- -- -- --");
        field(&nf, "conf", "%d", (int)lroundf(in->conf));
        field(&nf, "az", "%d", (int)lroundf(h->rel_az));
        field(&nf, "el", "%d", (int)lroundf(h->rel_el));
        field(&nf, "range", "%s", range);
        field(&nf, "dist_m", "%d", (int)lroundf(in->dist_m));
        field(&nf, "cal", "%s", in->cal.active ? fh_cal_word(in->cal.verdict) : in->has_cal ? "Saved" : "None");
        field(&nf, "radio", "%s", radio.word[0] ? radio.word : armed ? "armed" : service ? "service" : "none");
        field(&nf, "fps", "%d", fps);
        field(&nf, "marks", "%u", (unsigned)in->mark_no);
    }
    uint32_t k = 2166136261u;
    k = hash(k, rep.screen);
    k = hash(k, rep.title);
    k = hash(k, rep.note);
    k = (k ^ (uint32_t)(rep.note_failed + 2)) * 16777619u;
    k = (k ^ (uint32_t)(rep.sel + 1)) * 16777619u;
    k = (k ^ (uint32_t)(rep.nrows + 1)) * 16777619u;
    for (int i = 0; i < rep.nrows; i++) {
        k = hash(k, rows[i].label);
        k = hash(k, rows[i].value);
        k = (k ^ (uint32_t)rows[i].kind) * 16777619u;
    }
    if (k != last_key) {
        tg_ui_report_screen(ui, &rep);
        last_key = k;
    }
    if (nf && (int64_t)now_ms - last_fields_ms >= 250) {
        tg_ui_report_fields(ui, fields, nf);
        last_fields_ms = (int64_t)now_ms;
    }
}
