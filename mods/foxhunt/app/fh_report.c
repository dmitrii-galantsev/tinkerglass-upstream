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

#define RMAX 16
#define FMAX 56

static tg_ui_report_row rows[RMAX];
static char lab[RMAX][40], val[RMAX][48];
static tg_ui_report_field fields[FMAX];
static char fk[FMAX][16], fv[FMAX][224];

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

static const char *fh_cal_word(const fh_hud_in *in) {
    if (in->cal.phase == FH_CAL_READY) return "Ready";
    return in->cal.phase == FH_CAL_TURN ? "Turning" : fh_cal_grade_word(in->cal.verdict);
}

/* The calibration chip's progress and the scores, as fh_screens_cal shows them. */
static void cal_rows(tg_ui_report *r, const fh_hud_in *in) {
    static const char *const OPT_MODE[] = { "Quick", "Full" };
    const int done = in->cal.phase == FH_CAL_DONE;
    choices(value(row(r, "Mode", TG_ITEM_CHOICE), "%s", OPT_MODE[in->cal.mode == FH_CAL_FULL]), OPT_MODE, 2);
    value(row(r, "Now", TG_ITEM_ROW), "%s", fh_cal_now_text(in));
    value(row(r, "Progress", TG_ITEM_ROW), "%d%%", (int)lroundf(done ? in->cal.cover : in->cal.progress * 100));
    if (done && in->cal.verdict < 0) value(row(r, "Next", TG_ITEM_ROW), "%s", fh_cal_why_fix(in->cal.why));
    else if (!done) {
        char next[128];
        fh_cal_next_text(in, next, sizeof next);
        value(row(r, "Next", TG_ITEM_ROW), "%s", next);
    }
    if (done) {
        value(row(r, "Repeat", TG_ITEM_ROW), "%.0f deg", (double)in->cal.xerr);
        value(row(r, "Spread", TG_ITEM_ROW), "%.1f dB", (double)in->cal.discr);
        value(row(r, "Front/back", TG_ITEM_ROW), "%.0f dB", (double)in->cal.fb);
        value(row(r, "Scatter", TG_ITEM_ROW), "%.1f dB", (double)in->cal.resid);
    }
    value(row(r, "Verdict", TG_ITEM_ROW), "%s", fh_cal_word(in));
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
            if (p->search_s >= 0) value(row(r, "Search", TG_ITEM_ACTION), "%d s", p->search_s);
            else row(r, p->search_off ? "Search off" : "Search", TG_ITEM_ACTION);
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

/* Map antennas as map.* fields (README.md, "Map antennas") */
static void map_fields(int *nf, const fh_plog_view *v) {
    const fh_amap_view *m = &v->map;
    field(nf, "map.on", "%d", m->on);
    if (!m->on) return;
    const int cur = m->summary ? FH_MS_SUMMARY : m->cur;
    field(nf, "map.step", "%s", m->asking ? "polarisation" : FH_AMAP_STEP_KEY[cur]);
    field(nf, "map.n", "%d", m->cur + 1);
    field(nf, "map.phase", "%s", FH_AMAP_PHASE_KEY[m->phase >= 0 && m->phase <= FH_MP_DONE ? m->phase : 0]);
    field(nf, "map.bar", "%d", (int)lroundf(m->bar * 100));
    field(nf, "map.src", "%s", m->src == FH_AMAP_SRC_PHASE ? "phase" : "log");
    field(nf, "map.base", "%.1f %.1f %.1f %.1f", (double)m->base[0], (double)m->base[1], (double)m->base[2], (double)m->base[3]);
    field(nf, "map.drop", "%.1f %.1f %.1f %.1f", (double)m->delta[0], (double)m->delta[1], (double)m->delta[2], (double)m->delta[3]);
    field(nf, "map.roll", "%d", (int)lroundf(v->roll));
    field(nf, "map.verdict", "%s", m->summary ? "none" : FH_AMAP_VERDICT_KEY[m->st[m->cur]]);
    field(nf, "map.result", "%s", m->summary || !m->res[m->cur][0] ? "--" : m->res[m->cur]);
    char b[128] = "";
    int n = 0;
    for (int k = 0; k < 4; k++) if (m->hit >> k & 1) n += snprintf(b + n, sizeof b - (size_t)n, "%s%d", n ? " " : "", k);
    field(nf, "map.hit", "%s", n ? b : "-");
    n = 0;
    for (int i = 0; i < FH_SPOT_N; i++) n += m->place[i] >= 0 ? snprintf(b + n, sizeof b - (size_t)n, "%s%d", i ? " " : "", m->place[i])
                                                             : snprintf(b + n, sizeof b - (size_t)n, "%s-", i ? " " : "");
    field(nf, "map.place", "%s", b);
    n = 0;
    for (int i = 0; i < FH_SPOT_N; i++)
        n += snprintf(b + n, sizeof b - (size_t)n, "%s%s", i ? " " : "", m->conf[i] == FH_MV_SURE ? "sure" : m->conf[i] == FH_MV_LIKELY ? "likely" : "-");
    field(nf, "map.conf", "%s", b);
    field(nf, "map.placed", "%d", m->placed);
    field(nf, "map.saved", "%d", m->saved);
    n = 0;
    for (int i = 0; i < m->nsteps; i++) n += snprintf(b + n, sizeof b - (size_t)n, "%s%s", i ? " " : "", FH_AMAP_VERDICT_KEY[m->st[i]]);
    field(nf, "map.steps", "%s", b);
    if (m->last >= 0)
        field(nf, "map.last", "%s %.1f %.1f %.1f %.1f %s", FH_AMAP_STEP_KEY[m->last], (double)m->last_drop[0], (double)m->last_drop[1],
              (double)m->last_drop[2], (double)m->last_drop[3], FH_AMAP_VERDICT_KEY[m->st[m->last]]);
    else field(nf, "map.last", "--");
}

/* Axes check as axes.* fields (README.md, "Axes check") */
static void axes_fields(int *nf, const fh_plog_view *v) {
    const fh_axes_view *x = &v->axes;
    field(nf, "axes.on", "%d", x->on);
    if (!x->on) return;
    field(nf, "axes.step", "%s", FH_AXES_STEP_KEY[x->summary ? FH_AX_SUMMARY : x->cur]);
    field(nf, "axes.phase", "%s", FH_AXES_PHASE_KEY[x->phase >= 0 && x->phase <= FH_AP_DONE ? x->phase : 0]);
    field(nf, "axes.bar", "%d", (int)lroundf(x->bar * 100));
    field(nf, "axes.yaw", "%d", (int)lroundf(x->d[0]));
    field(nf, "axes.pitch", "%d", (int)lroundf(x->d[1]));
    field(nf, "axes.roll", "%d", (int)lroundf(x->d[2]));
    field(nf, "axes.verdict", "%s", x->summary ? "none" : FH_AXES_VERDICT_KEY[x->st[x->cur]]);
    field(nf, "axes.result", "%s", x->summary || !x->res[x->cur][0] ? "--" : x->res[x->cur]);
    if (x->have_rest) field(nf, "axes.rest_drift", "%.3f", (double)x->rest_drift); else field(nf, "axes.rest_drift", "--");
    if (x->have_rounds) { field(nf, "axes.drift", "%.2f", (double)x->drift); field(nf, "axes.scale", "%.3f", (double)x->scale); }
    else { field(nf, "axes.drift", "--"); field(nf, "axes.scale", "--"); }
    field(nf, "axes.passed", "%d", x->passed);
    field(nf, "axes.saved", "%d", x->saved);
    static const char *const AX[] = { "pending", "now", "ok", "rough", "reversed", "mixed" };
    field(nf, "axes.axes", "roll=%s pitch=%s yaw=%s", AX[x->axis[0] <= FH_AV_MIXED ? x->axis[0] : 0],
          AX[x->axis[1] <= FH_AV_MIXED ? x->axis[1] : 0], AX[x->axis[2] <= FH_AV_MIXED ? x->axis[2] : 0]);
    char b[160] = "";
    int n = 0;
    for (int i = 0; i < FH_AX_COUNT; i++) n += snprintf(b + n, sizeof b - (size_t)n, "%s%s", i ? " " : "", FH_AXES_VERDICT_KEY[x->st[i]]);
    field(nf, "axes.steps", "%s", b);
    if (x->mark) field(nf, "axes.mark", "%d %d", (int)lroundf(v->mark_az), (int)lroundf(v->mark_el)); else field(nf, "axes.mark", "--");
}

/* The Phase log: its buttons as rows (none while Starting, Saving or Blocked), its numbers as plog.* fields */
static void plog_report(tg_ui_report *r, int *nf, const fh_plog *p, const fh_plog_view *v) {
    static const char *const KEYS[][5] = { [FH_PLOG_READY] = { "Start", "Find", "Map", "Axes", "Options" }, [FH_PLOG_REC] = { "Mark", "Stop", "Map" },
                                           [FH_PLOG_SAVED] = { "New log", "Done" }, [FH_PLOG_FAILED] = { "Retry", "Done" } };
    static char now[96];
    char hint[160];
    fh_screens_plog_lines(v, now, sizeof now, hint, sizeof hint);
    r->screen = "phase";
    r->title = "Phase log";
    r->note = now;
    r->note_failed = v->state == FH_PLOG_FAILED;
    if (v->editing) {
        r->title = "Phase options";
        r->note = v->save_error ? "Save failed" : "OK saves, Back cancels";
        for (int i = 0; i < PH_COUNT; i++) value(row(r, phase_fields[i].label, TG_ITEM_ROW), "%d", p->draft.v[i]);
        r->sel = v->sel;
    } else if (v->axes.on) {
        r->title = "Axes check";
        for (int i = 0; i < v->axes.nbtn; i++) row(r, v->axes.btn[i], TG_ITEM_ACTION);
        r->sel = v->axes.sel;
    } else if (v->map.on) {
        r->title = "Map antennas";
        for (int i = 0; i < v->map.nbtn; i++) row(r, v->map.btn[i], TG_ITEM_ACTION);
        r->sel = v->map.sel;
    } else if (v->find) {
        row(r, "Again", TG_ITEM_ACTION);
        row(r, "Done", TG_ITEM_ACTION);
        r->sel = v->sel;
    } else if (v->state == FH_PLOG_BLOCKED) {
        row(r, "Find", TG_ITEM_ACTION);
        row(r, "Map", TG_ITEM_ACTION);
        row(r, "Axes", TG_ITEM_ACTION);
        r->sel = v->sel;
    } else if (v->state == FH_PLOG_READY || v->state == FH_PLOG_REC || v->state == FH_PLOG_SAVED || v->state == FH_PLOG_FAILED) {
        for (int i = 0; i < 5 && KEYS[v->state][i]; i++) row(r, KEYS[v->state][i], TG_ITEM_ACTION);
        r->sel = v->sel;
    }
    const int rec = v->state == FH_PLOG_REC && !v->no_levels, lv = !v->no_levels;
    field(nf, "plog.state", "%s", fh_plog_state_key(v->state));
    field(nf, "plog.why", "%s", fh_plog_why_key(v->why));
    field(nf, "plog.auto", "%s", fh_auto_key(p->au.state));
    field(nf, "plog.step", "%d", v->step);
    field(nf, "plog.t_s", "%d", v->t_s);
    field(nf, "plog.seg", "%d", v->seg);
    field(nf, "plog.restarts", "%d", v->restarts);
    field(nf, "plog.pauses", "%d", v->pauses);
    field(nf, "plog.flips", "%d", v->flips);
    field(nf, "plog.lost", "%ld", v->lost);
    field(nf, "plog.valid", "%d", p->live.valid);
    field(nf, "plog.ref", "%d", v->ref);
    field(nf, "plog.msps", "%.3f", (double)v->rate);
    if (rec) field(nf, "plog.deg", "%.4f %.4f %.4f", (double)v->ph[0], (double)v->ph[1], (double)v->ph[2]);
    field(nf, "plog.gain", "%d", v->gain);
    field(nf, "plog.marks", "%d", v->marks);
    if (rec) {
        field(nf, "plog.mark", "%s", FH_MARK[v->mark_kind]);
        field(nf, "plog.sweep", "%.1f", (double)v->arrow.sweep);
        if (v->arrow.ready) field(nf, "plog.bearing", "%.1f %.3f %.1f %.3f", (double)v->arrow.best, (double)v->arrow.r,
                                  (double)v->arrow.next, (double)v->arrow.next_r);
    }
    field(nf, "plog.dir", "%s", p->dir[0] ? p->dir : "--");
    field(nf, "plog.imu_hz", "%d", v->imu_hz);
    if (lv) field(nf, "plog.level", "%d %d %d %d", (int)lroundf(v->ant_db[0]), (int)lroundf(v->ant_db[1]), (int)lroundf(v->ant_db[2]),
                  (int)lroundf(v->ant_db[3]));
    else field(nf, "plog.level", "-- -- -- --");
    field(nf, "plog.unit", "%s", v->src_dbm ? "dBm" : "dB");
    if (rec) {
        field(nf, "plog.phase", "%d %d %d", (int)lroundf(v->ph[0]), (int)lroundf(v->ph[1]), (int)lroundf(v->ph[2]));
        field(nf, "plog.coh", "%d %d %d", (int)lroundf(v->co[0] * 100), (int)lroundf(v->co[1] * 100), (int)lroundf(v->co[2] * 100));
    } else {
        field(nf, "plog.phase", "-- -- --");
        field(nf, "plog.coh", "-- -- --");
    }
    static const char *const FIND[] = { "off", "wait", "watch", "nolevels" };
    field(nf, "plog.find", "%s", FIND[v->find & 3]);
    if (v->find == FH_FIND_WATCH) {
        field(nf, "plog.drop", "%d %d %d %d", (int)lroundf(v->drop[0]), (int)lroundf(v->drop[1]), (int)lroundf(v->drop[2]), (int)lroundf(v->drop[3]));
        field(nf, "plog.find_chain", "%d", v->find_chain);
    }
    map_fields(nf, v);
    axes_fields(nf, v);
    field(nf, "plog.yaw", "%d", (int)lroundf(v->yaw));
    field(nf, "plog.pitch", "%d", (int)lroundf(v->pitch));
    field(nf, "plog.roll", "%d", (int)lroundf(v->roll));
}

void fh_report(tg_ui *ui, fh_flow *f, const fh_hud *h, const fh_hud_in *in, const fh_cfg *c, int fps, const fh_plog *pl,
               const fh_plog_view *pv) {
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

    if (pl && pv && fs == FH_FLOW_HUNT) plog_report(&rep, &nf, pl, pv);
    else if (fs == FH_FLOW_NOTE) {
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
    } else if (in->state == FH_ST_CAL || in->cal.active || in->cal.shown) {
        rep.screen = "cal";
        rep.title = "Learn antennas";
        cal_rows(&rep, in);
        field(&nf, "state", "%s", fh_state_word(in));
        field(&nf, "cal", "%s", fh_cal_word(in));
        field(&nf, "cal_mode", "%s", in->cal.mode == FH_CAL_FULL ? "Full" : "Quick");
        field(&nf, "cal_step", "%d", fh_cal_step(in));
        field(&nf, "cal_progress", "%d", (int)lroundf(in->cal.progress * 100));
        field(&nf, "cal_hint", "%s", in->cal.hint ? fh_cal_hint_text(in->cal.hint) : "none");
        field(&nf, "cal_why", "%s", in->cal.phase == FH_CAL_DONE && in->cal.verdict < 0 ? fh_cal_why_word(in->cal.why) : "none");
        field(&nf, "cal_kept", "%d", in->cal.kept);
        if (in->level_db > -127) field(&nf, "level_db", "%d", (int)lroundf(in->level_db));
        else field(&nf, "level_db", "--");
    } else if (h->panel.open) {
        rep.screen = "panel";
        rep.title = "Fox Hunt";
        rep.sel = h->panel.sel - (!h->panel.analog && h->panel.sel == FH_ROW_CLOSE);
        tg_ui_report_row *ch = row(&rep, "Channel", TG_ITEM_ACTION);
        if (c->freq_mhz) value(ch, "%d", c->freq_mhz); else value(ch, "Pick");
        choices(value(row(&rep, "Width", TG_ITEM_CHOICE), "%d MHz", c->width == 20 ? 20 : 10), OPT_WIDTH, 2);
        char cal[32];
        fh_panel_cal_text(in, cal, sizeof cal);
        value(row(&rep, "Learn antennas", TG_ITEM_ACTION), "%s", cal);
        value(row(&rep, "Phase log", TG_ITEM_ACTION), "%s", h->panel.plog[0] ? h->panel.plog : "Off");
        if (in->lag_ms == INT_MIN) value(row(&rep, "Lag check", TG_ITEM_ACTION), "Not run");
        else value(row(&rep, "Lag check", TG_ITEM_ACTION), "%d ms", in->lag_ms);
        choices(value(row(&rep, "Arrow", TG_ITEM_CHOICE), "%s", OPT_ARROW[c->arrow < 0 || c->arrow > 2 ? 0 : c->arrow]), OPT_ARROW, 3);
        choices(value(row(&rep, "Minimap", TG_ITEM_CHOICE), "%s", OPT_MAP[c->minimap < 0 || c->minimap > 2 ? 0 : c->minimap]), OPT_MAP, 3);
        choices(value(row(&rep, "Target", TG_ITEM_CHOICE), "%s", OPT_TARGET[c->target ? 1 : 0]), OPT_TARGET, 2);
        value(row(&rep, "Logging", TG_ITEM_TOGGLE), "%s", c->log ? "On" : "Off");
        value(row(&rep, "Real View hunt", TG_ITEM_ACTION), "%s", fh_view_label(h->panel.view));
        if (h->panel.analog) row(&rep, "Analog FPV", TG_ITEM_ACTION);
        row(&rep, "Close", TG_ITEM_ACTION);
    } else {
        char range[24];
        rep.screen = "hunt";
        field(&nf, "view", "%s", fh_view_label(h->panel.view));
        rep.title = fh_state_word(in);
        range_text(range, sizeof range, h, in, c);
        field(&nf, "state", "%s", fh_state_word(in));
        if (hunt_mhz || h->radio_mhz) field(&nf, "channel", "%d", hunt_mhz ? hunt_mhz : h->radio_mhz);
        else field(&nf, "channel", "Searching");
        field(&nf, "bw", "%d", hunt_bw ? hunt_bw : h->radio_bw ? h->radio_bw : c->width);
        if (in->level_db > -127) field(&nf, "level_db", "%d", (int)lroundf(in->level_db));
        else field(&nf, "level_db", "--");
        if (in->ant_db[0] > -127) field(&nf, "ant", "%d %d %d %d", (int)lroundf(in->ant_db[0]), (int)lroundf(in->ant_db[1]),
                                       (int)lroundf(in->ant_db[2]), (int)lroundf(in->ant_db[3]));
        else field(&nf, "ant", "-- -- -- --");
        field(&nf, "conf", "%d", (int)lroundf(in->conf));
        field(&nf, "bearing_source", "%s", fh_bearing_source(in->bearing_source));
        field(&nf, "az", "%d", (int)lroundf(h->rel_az));
        field(&nf, "el", "%d", (int)lroundf(h->rel_el));
        field(&nf, "range", "%s", range);
        field(&nf, "dist_m", "%d", (int)lroundf(in->dist_m));
        char cal[32];
        fh_panel_cal_text(in, cal, sizeof cal);
        field(&nf, "cal", "%s", cal);
        field(&nf, "radio", "%s", h->picture ? "picture" : radio.word[0] ? radio.word : armed ? "armed" : service ? "service" : "none");
        field(&nf, "fps", "%d", fps);
        field(&nf, "marks", "%u", (unsigned)in->mark_no);
        field(&nf, "phase", "%s", !h->picture && h->panel.plog[0] ? h->panel.plog : "Off");
    }
    tg_ui_report_screen(ui, &rep);
    if (nf) tg_ui_report_fields(ui, fields, nf);
}
