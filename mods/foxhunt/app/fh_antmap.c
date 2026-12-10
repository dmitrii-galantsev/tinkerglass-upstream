// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_antmap.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fh_plog.h"
#include "tg_ui.h"


static const char *const PROMPT[FH_MS_COUNT][2] = {
    { "Face the drone, keep still", "Antennas up, hands down" },
    { "Cover the left antenna", "Whole hand round it, from the side. Keep it there till the bar is full" },
    { "Cover the right antenna", "Whole hand round it, from the side. Keep it there till the bar is full" },
    { "Cover the brow, left half", "Flat hand on it, from the side. Keep it there till the bar is full" },
    { "Cover the brow, right half", "Flat hand on it, from the side. Keep it there till the bar is full" },
    { "Cover the nose bridge", "Two fingers on the middle of the front, from below" },
    { "Fold both antennas down", "Hands away, then OK" },
    { "Put both antennas up", "Hands away, then OK" },
    { "Tilt your head left", "Left ear to the shoulder, 25 degrees or more" },
    { "Tilt your head right", "Right ear to the shoulder, 25 degrees or more" },
    { "Look left, then right", "Slowly, head level. Only with a log running" },
};

enum { T_STILL, T_COVER, T_NOSE, T_FOLD, T_UNFOLD, T_TILT, T_SWEEP };
static int type(int s) {
    return s == FH_MS_STILL ? T_STILL : s <= FH_MS_BROW_R ? T_COVER : s == FH_MS_NOSE ? T_NOSE : s == FH_MS_FOLD_DOWN ? T_FOLD
         : s == FH_MS_UNFOLD ? T_UNFOLD : s == FH_MS_SWEEP ? T_SWEEP : T_TILT;
}
static const int PI_[6] = { 0, 0, 0, 1, 1, 2 }, PJ_[6] = { 1, 2, 3, 2, 3, 3 };

static void logf_(fh_amap *m, int mark, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void logf_(fh_amap *m, int mark, const char *fmt, ...) {
    if (m->nlog >= FH_AMAP_LOG) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m->log[m->nlog], sizeof m->log[0], fmt, ap);
    va_end(ap);
    m->mark[m->nlog++] = mark;
}

static void phase(fh_amap *m, int ph, uint64_t now) {
    m->phase = ph;
    m->t_phase = now;
    m->nbuf = m->trig_n = m->back_n = 0;
    logf_(m, 1, "map %s %s t=%llu", FH_AMAP_STEP_KEY[m->step], FH_AMAP_PHASE_KEY[ph], (unsigned long long)now * 1000ull);
}

static void prompt(fh_amap *m) {
    snprintf(m->now, sizeof m->now, "%s", PROMPT[m->step][0]);
    snprintf(m->hint, sizeof m->hint, "%s", PROMPT[m->step][1]);
}

static void begin_step(fh_amap *m, uint64_t now) {
    m->rec[m->step].st = FH_MV_NOW;
    m->bad = 0;
    m->sel = 0;
    if (type(m->step) == T_FOLD || type(m->step) == T_UNFOLD) m->sel = 1;      /* Again, so a stray OK costs nothing */
    prompt(m);
    phase(m, m->step == FH_MS_SWEEP ? FH_MP_ACT : FH_MP_BASE, now);
}

void fh_amap_start(fh_amap *m, int src, uint64_t now) {
    memset(m, 0, sizeof *m);
    m->on = 1;
    m->src = src;
    m->nsteps = src == FH_AMAP_SRC_PHASE ? FH_MS_COUNT : FH_MS_SWEEP;
    m->decided = -1;
    for (int i = 0; i < FH_SPOT_N; i++) m->place[i] = -1;
    logf_(m, 0, "map start, levels from the %s", src == FH_AMAP_SRC_PHASE ? "phase log (dB)" : "radio log (dBm)");
    begin_step(m, now);
}

static float med(float *v, int n) {
    float t[FH_AMAP_BUF];
    memcpy(t, v, sizeof(float) * (size_t)n);
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && t[j - 1] > t[j]; j--) { const float x = t[j]; t[j] = t[j - 1]; t[j - 1] = x; }
    return n ? (n & 1 ? t[n / 2] : 0.5f * (t[n / 2 - 1] + t[n / 2])) : 0;
}

static void medians(fh_amap *m, float out[4], int last) {
    const int from = last && m->nbuf > last ? m->nbuf - last : 0;
    for (int k = 0; k < 4; k++) out[k] = med(m->buf[k] + from, m->nbuf - from);
}

static void push(fh_amap *m, const float L[4], int window) {
    if (m->nbuf == window || m->nbuf == FH_AMAP_BUF) {
        for (int k = 0; k < 4; k++) memmove(m->buf[k], m->buf[k] + 1, sizeof(float) * (size_t)(m->nbuf - 1));
        m->nbuf--;
    }
    for (int k = 0; k < 4; k++) m->buf[k][m->nbuf] = L[k];
    m->nbuf++;
}

static int steady(const fh_amap *m) {
    for (int k = 0; k < 4; k++) {
        float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < m->nbuf; i++) { lo = fminf(lo, m->buf[k][i]); hi = fmaxf(hi, m->buf[k][i]); }
        if (hi - lo > FH_AMAP_STEADY_DB) return 0;
    }
    return 1;
}

static float wrap(float a) { while (a > 180) a -= 360; while (a < -180) a += 360; return a; }

/* ---- points and places ---- */

static int group_of(int step) { return step == FH_MS_NOSE ? FH_SPOT_NOSE : step - FH_MS_FOLD_L; }

static void place_all(fh_amap *m) {
    int order[4] = { 0, 1, 2, 3 }, best[4];
    for (int k = 0; k < 4; k++) { best[k] = -1000; for (int g = 0; g <= FH_SPOT_NOSE; g++) if (m->score[k][g] > best[k]) best[k] = m->score[k][g]; }
    for (int i = 1; i < 4; i++) for (int j = i; j > 0 && best[order[j - 1]] < best[order[j]]; j--) { const int x = order[j]; order[j] = order[j - 1]; order[j - 1] = x; }
    int room[FH_SPOT_NOSE + 1] = { 1, 1, 1, 1, 2 };
    for (int i = 0; i < FH_SPOT_N; i++) { m->place[i] = -1; m->conf[i] = 0; }
    for (int oi = 0; oi < 4; oi++) {
        const int k = order[oi];
        int rank[FH_SPOT_NOSE + 1] = { 0, 1, 2, 3, 4 };
        for (int i = 1; i <= FH_SPOT_NOSE; i++)
            for (int j = i; j > 0 && m->score[k][rank[j - 1]] < m->score[k][rank[j]]; j--) { const int x = rank[j]; rank[j] = rank[j - 1]; rank[j - 1] = x; }
        for (int r = 0; r <= FH_SPOT_NOSE; r++) {
            const int g = rank[r], s = m->score[k][g], lead = s - (r < FH_SPOT_NOSE ? m->score[k][rank[r + 1]] : 0);
            const int conf = s >= FH_AMAP_PLACE_SURE && lead >= FH_AMAP_PLACE_SURE_LEAD ? FH_MV_SURE
                           : s >= FH_AMAP_PLACE_LIKELY && lead >= FH_AMAP_PLACE_LIKELY_LEAD ? FH_MV_LIKELY : 0;
            if (!conf) break;
            if (!room[g]) continue;
            room[g]--;
            const int slot = g == FH_SPOT_NOSE && m->place[FH_SPOT_NOSE] >= 0 ? FH_SPOT_NOSE2 : g;
            m->place[slot] = k;
            m->conf[slot] = conf;
            break;
        }
    }
}

static void points(fh_amap *m, int k, int g, int p) { if (k >= 0 && k < 4) m->score[k][g] += p; }

/* ---- verdicts ---- */

static void sorted(const float D[4], int idx[4]) {
    for (int i = 0; i < 4; i++) idx[i] = i;
    for (int i = 1; i < 4; i++) for (int j = i; j > 0 && D[idx[j - 1]] < D[idx[j]]; j--) { const int x = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = x; }
}

static void next_step(fh_amap *m, uint64_t now);

static void restart(fh_amap *m, uint64_t now, const char *why) {
    m->bad = 0;
    m->tries++;
    prompt(m);
    snprintf(m->hint, sizeof m->hint, "%s. %s", why, PROMPT[m->step][1]);
    logf_(m, 0, "map %s again: %s", FH_AMAP_STEP_KEY[m->step], why);
    phase(m, FH_MP_BASE, now);
}

static void finish(fh_amap *m, uint64_t now) {
    fh_amap_rec *r = &m->rec[m->step];
    char b[160] = "";
    for (int k = 0; k < 4; k++) for (int g = 0; g <= FH_SPOT_NOSE; g++)
        if (m->score[k][g]) snprintf(b + strlen(b), sizeof b - strlen(b), " A%d:%s%+d", k, g == 4 ? "nose" : g == 0 ? "fold_l" : g == 1 ? "fold_r" : g == 2 ? "brow_l" : "brow_r", m->score[k][g]);
    char ph[40] = "";
    if (type(m->step) == T_TILT && r->have_ph) snprintf(ph, sizeof ph, " ph01=%.0f,%.0f", (double)r->ph01[0], (double)r->ph01[1]);
    logf_(m, 0, "map %s base=%.1f,%.1f,%.1f,%.1f hold=%.1f,%.1f,%.1f,%.1f rel=%.1f,%.1f,%.1f,%.1f drop=%.1f,%.1f,%.1f,%.1f yaw=%.0f "
          "pitch=%.0f roll=%.0f%s verdict=%s chains=%d%d%d%d points=%s", FH_AMAP_STEP_KEY[m->step], r->base[0], r->base[1], r->base[2],
          r->base[3], r->hold[0], r->hold[1], r->hold[2], r->hold[3], r->rel[0], r->rel[1], r->rel[2], r->rel[3], r->drop[0],
          r->drop[1], r->drop[2], r->drop[3], r->yaw, r->pitch, r->roll, ph, FH_AMAP_VERDICT_KEY[r->st], r->chains & 1,
          r->chains >> 1 & 1, r->chains >> 2 & 1, r->chains >> 3 & 1, b[0] ? b + 1 : "none");
    m->decided = m->step;
    place_all(m);
    phase(m, FH_MP_VERDICT, now);
}

static void verdict_cover(fh_amap *m, uint64_t now, int triggered) {
    fh_amap_rec *r = &m->rec[m->step];
    int idx[4];
    sorted(r->drop, idx);
    const float a = r->drop[idx[0]], b = r->drop[idx[1]], c = r->drop[idx[2]];
    const int g = group_of(m->step), nose = m->step == FH_MS_NOSE;
    int st = FH_MV_UNCLEAR, chains = 0;
    if (!triggered) st = m->maxfall < FH_AMAP_NONE_DB ? FH_MV_NONE : FH_MV_UNCLEAR;
    else if (!nose) {
        if (a >= FH_AMAP_SURE_DB && a - b >= FH_AMAP_SURE_GAP) st = FH_MV_SURE;
        else if (a >= FH_AMAP_LIKELY_DB && a - b >= FH_AMAP_LIKELY_GAP) st = FH_MV_LIKELY;
        if (st != FH_MV_UNCLEAR) chains = 1 << idx[0];
    } else {
        if (a >= FH_AMAP_NOSE_SURE && b >= FH_AMAP_NOSE_SURE && c < FH_AMAP_NOSE_REST) st = FH_MV_SURE;
        else if (a >= FH_AMAP_NOSE_LIKELY && b >= FH_AMAP_NOSE_LIKELY && a - c >= FH_AMAP_NOSE_REST && b - c >= FH_AMAP_NOSE_REST) st = FH_MV_LIKELY;
        if (st != FH_MV_UNCLEAR) chains = 1 << idx[0] | 1 << idx[1];
        else if (a >= FH_AMAP_NOSE_ONE && b < FH_AMAP_NOSE_REST) { st = FH_MV_LIKELY; chains = 1 << idx[0]; }
    }
    if (st == FH_MV_UNCLEAR && m->tries == 0) { restart(m, now, triggered ? "Only that spot" : "Cover it fully"); return; }
    r->st = st;
    r->chains = chains;
    if (st == FH_MV_NONE) snprintf(r->res, sizeof r->res, "none");
    else if (st == FH_MV_UNCLEAR) snprintf(r->res, sizeof r->res, "?");
    else if (chains == (1 << idx[0])) snprintf(r->res, sizeof r->res, "A%d  %+d", idx[0], -(int)lroundf(a));
    else snprintf(r->res, sizeof r->res, "A%d A%d  %+d", idx[0] < idx[1] ? idx[0] : idx[1], idx[0] < idx[1] ? idx[1] : idx[0], -(int)lroundf(b));
    for (int k = 0; k < 4; k++) if (chains >> k & 1) points(m, k, g, st == FH_MV_SURE ? 3 : 2);
    finish(m, now);
}

static void verdict_fold(fh_amap *m, uint64_t now) {
    fh_amap_rec *r = &m->rec[m->step];
    int fold = 0, rest_ok = 1, all_sure = 1;
    float sum = 0;
    for (int k = 0; k < 4; k++) {
        const float F = r->hold[k] - r->base[k];
        r->drop[k] = -F;
        if (fabsf(F) >= FH_AMAP_FOLD_DB) { fold |= 1 << k; sum += F; if (fabsf(F) < FH_AMAP_FOLD_SURE) all_sure = 0; }
        else if (fabsf(F) >= FH_AMAP_FOLD_REST) rest_ok = 0;
    }
    r->chains = fold;
    r->st = fold ? (all_sure && rest_ok ? FH_MV_SURE : FH_MV_LIKELY) : FH_MV_NONE;
    if (!fold) snprintf(r->res, sizeof r->res, "none");
    else {
        int n = 0;
        for (int k = 0; k < 4; k++) if (fold >> k & 1) n += snprintf(r->res + n, sizeof r->res - (size_t)n, "A%d ", k);
        const int nf = __builtin_popcount((unsigned)fold);
        snprintf(r->res + n, sizeof r->res - (size_t)n, " %+d", (int)lroundf(sum / nf));
    }
    for (int k = 0; k < 4; k++) {
        const float F = fabsf(r->hold[k] - r->base[k]);
        if (F >= FH_AMAP_FOLD_DB) { points(m, k, 0, 2); points(m, k, 1, 2); points(m, k, 2, -2); points(m, k, 3, -2); points(m, k, 4, -2); }
        else if (F < FH_AMAP_FOLD_REST) { points(m, k, 0, -2); points(m, k, 1, -2); points(m, k, 2, 1); points(m, k, 3, 1); points(m, k, 4, 1); }
    }
    memcpy(m->fold_base, r->base, sizeof m->fold_base);
    m->have_fold_base = 1;
    finish(m, now);
}

static void verdict_unfold(fh_amap *m, uint64_t now) {
    fh_amap_rec *r = &m->rec[m->step];
    int back = m->have_fold_base;
    for (int k = 0; k < 4 && back; k++) {
        r->drop[k] = m->fold_base[k] - r->hold[k];
        if (fabsf(r->drop[k]) > FH_AMAP_FOLD_BACK) back = 0;
    }
    r->st = !m->have_fold_base ? FH_MV_UNCLEAR : back ? FH_MV_SURE : FH_MV_UNCLEAR;
    snprintf(r->res, sizeof r->res, "%s", !m->have_fold_base ? "?" : back ? "back" : "moved");
    if (!back && m->rec[FH_MS_FOLD_DOWN].st == FH_MV_SURE) m->rec[FH_MS_FOLD_DOWN].st = FH_MV_LIKELY;
    finish(m, now);
}

static void verdict_tilt(fh_amap *m, uint64_t now) {
    fh_amap_rec *r = &m->rec[m->step];
    int big = 0;
    for (int q = 0; q < 6; q++) {
        r->q[q] = (r->hold[PI_[q]] - r->hold[PJ_[q]]) - (r->base[PI_[q]] - r->base[PJ_[q]]);
        if (fabsf(r->q[q]) > fabsf(r->q[big])) big = q;
    }
    for (int k = 0; k < 4; k++) r->drop[k] = r->base[k] - r->hold[k];
    float *mine = m->step == FH_MS_TILT_L ? m->qleft : m->qright;
    memcpy(mine, r->q, sizeof r->q);
    if (m->step == FH_MS_TILT_L) m->have_ql = 1; else m->have_qr = 1;
    r->st = FH_MV_OK;
    snprintf(r->res, sizeof r->res, "A%d A%d  %+d", PI_[big], PJ_[big], (int)lroundf(r->q[big]));
    if (m->step == FH_MS_TILT_R && m->have_ql && m->have_qr) {
        /* the crossed pair turns the other way between the tilts; the two other chains' pair stays */
        int best = 0;
        float d[6];
        for (int q = 0; q < 6; q++) { d[q] = m->qleft[q] - m->qright[q]; if (fabsf(d[q]) > fabsf(d[best])) best = q; }
        const int other = 5 - best, flips = m->qleft[best] * m->qright[best] < 0;
        int st = FH_MV_UNCLEAR;
        if (flips && fabsf(d[other]) < FH_AMAP_TILT_REST) st = fabsf(d[best]) >= FH_AMAP_TILT_SURE ? FH_MV_SURE : fabsf(d[best]) >= FH_AMAP_TILT_LIKELY ? FH_MV_LIKELY : FH_MV_UNCLEAR;
        const int pair = 1 << PI_[best] | 1 << PJ_[best];
        m->rec[FH_MS_TILT_L].st = r->st = st;
        if (st != FH_MV_UNCLEAR) {
            m->rec[FH_MS_TILT_L].chains = r->chains = pair;
            snprintf(m->rec[FH_MS_TILT_L].res, sizeof r->res, "A%d A%d  %+d", PI_[best], PJ_[best], (int)lroundf(m->qleft[best]));
            snprintf(r->res, sizeof r->res, "A%d A%d  %+d", PI_[best], PJ_[best], (int)lroundf(m->qright[best]));
            for (int k = 0; k < 4; k++) points(m, k, FH_SPOT_NOSE, pair >> k & 1 ? (st == FH_MV_SURE ? 3 : 2) : (st == FH_MV_SURE ? -2 : -1));
        } else snprintf(r->res, sizeof r->res, "?");
    }
    finish(m, now);
}

static void next_step(fh_amap *m, uint64_t now) {
    m->tries = 0;
    if (++m->step >= m->nsteps) {
        m->summary = 1;
        m->step = FH_MS_SUMMARY;
        place_all(m);
        int placed = 0;
        for (int i = 0; i < FH_SPOT_N; i++) placed += m->place[i] >= 0;
        snprintf(m->now, sizeof m->now, "%d of 4 placed", placed);
        /* the map in words: a place's chains, else whether it is not ours (its step saw nothing, or its chain went
         * elsewhere) or open (skipped, unclear) */
        static const char *const G[5] = { "Fold L", "Fold R", "Brow L", "Brow R", "Nose" };
        static const int STEP[5] = { FH_MS_FOLD_L, FH_MS_FOLD_R, FH_MS_BROW_L, FH_MS_BROW_R, FH_MS_NOSE };
        char w[5][24];
        for (int g = 0; g < 5; g++) {
            int n = 0;
            w[g][0] = 0;
            for (int i = 0; i < FH_SPOT_N; i++)
                if ((i == g || (g == 4 && i == FH_SPOT_NOSE2)) && m->place[i] >= 0)
                    n += snprintf(w[g] + n, sizeof w[g] - (size_t)n, "%sA%d", n ? ", " : "", m->place[i]);
            if (!n) {
                const fh_amap_rec *r = &m->rec[STEP[g]];
                snprintf(w[g], sizeof w[g], "%s", r->st == FH_MV_NONE || ((r->st == FH_MV_SURE || r->st == FH_MV_LIKELY) && r->chains) ? "not ours" : "open");
            }
        }
        int n = 0;
        m->hint[0] = 0;
        static const int ORDER[5] = { 4, 0, 1, 2, 3 };
        for (int o = 0; o < 5; o++) {
            const int g = ORDER[o];
            const int pair = (g == 0 || g == 2) && !strcmp(w[g], w[g + 1]) && !strchr(w[g], 'A');
            if ((g == 1 || g == 3) && !strcmp(w[g], w[g - 1]) && !strchr(w[g], 'A')) continue;
            n += snprintf(m->hint + n, sizeof m->hint - (size_t)n, "%s%s: %s.", n ? " " : "", pair ? (g == 0 ? "Folds" : "Brow") : G[g], w[g]);
        }
        m->sel = 0;
        logf_(m, 1, "map summary t=%llu: %s %s", (unsigned long long)now * 1000ull, m->now, m->hint);
        m->phase = FH_MP_DONE;
        return;
    }
    begin_step(m, now);
}

static int head_ok(const fh_amap *m, const fh_amap_in *in, float lim_yp, float lim_r) {
    return fabsf(wrap(in->yaw - m->att0[0])) <= lim_yp && fabsf(in->pitch - m->att0[1]) <= lim_yp && fabsf(in->roll - m->att0[2]) <= lim_r;
}

void fh_amap_feed(fh_amap *m, uint64_t now, const fh_amap_in *in) {
    if (!m->on || m->summary) return;
    memcpy(m->last, in->L, sizeof m->last);
    m->last_ok = in->ok;
    const int t = type(m->step);
    fh_amap_rec *r = &m->rec[m->step];
    if (m->phase == FH_MP_VERDICT) { if (now - m->t_phase >= FH_AMAP_VERDICT_MS) next_step(m, now); return; }
    if (!in->ok) {                      /* no levels: nothing is counted, the step waits */
        if (m->phase == FH_MP_BASE) m->nbuf = 0;
        snprintf(m->hint, sizeof m->hint, "No levels. It goes on when they come back");
        if (!m->t_gone) m->t_gone = now;
        return;
    }
    if (m->t_gone) { m->t_phase += now - m->t_gone; m->t_gone = 0; }
    if (!strncmp(m->hint, "No levels", 9)) prompt(m);
    const float lim = t == T_TILT ? FH_AMAP_HEAD_TILT_DEG : FH_AMAP_HEAD_DEG;
    switch (m->phase) {
    case FH_MP_BASE: {
        const int win = t == T_STILL ? FH_AMAP_STILL_N : FH_AMAP_BASE_N;
        if (!m->nbuf) { m->att0[0] = in->yaw; m->att0[1] = in->pitch; m->att0[2] = in->roll; }
        else if (!head_ok(m, in, FH_AMAP_HEAD_DEG, FH_AMAP_HEAD_DEG)) { m->nbuf = 0; m->att0[0] = in->yaw; m->att0[1] = in->pitch; m->att0[2] = in->roll; }
        push(m, in->L, win);
        if (m->nbuf < win || !steady(m)) break;
        medians(m, m->base, 0);
        memcpy(r->base, m->base, sizeof r->base);
        r->have_ph = in->have_ph;
        r->ph01[0] = in->ph01;
        if (t == T_STILL) {
            int far = 0;
            for (int k = 0; k < 4; k++) if (m->src == FH_AMAP_SRC_LOG && m->base[k] < in->floor_db + FH_AMAP_FLOOR_DB) far = 1;
            if (m->src == FH_AMAP_SRC_PHASE && !in->strong) far = 1;
            if (far || in->clip) {
                snprintf(m->hint, sizeof m->hint, "%s", far ? "Go closer: a chain is near the noise" : "Step back: the radio clips");
                snprintf(m->now, sizeof m->now, "%s", far ? "Go closer" : "Step back");
                m->nbuf = 0;
                break;
            }
            r->st = FH_MV_OK;
            snprintf(r->res, sizeof r->res, "ok");
            finish(m, now);
            break;
        }
        phase(m, FH_MP_ACT, now);
        m->maxfall = 0;
        break;
    }
    case FH_MP_ACT:
        if (t == T_COVER || t == T_NOSE) {
            push(m, in->L, FH_AMAP_TRIG_N);
            float fall = -1e9f;
            for (int k = 0; k < 4; k++) {
                float hi = -1e9f;
                for (int i = 0; i < m->nbuf; i++) hi = fmaxf(hi, m->buf[k][i]);
                fall = fmaxf(fall, m->base[k] - hi);
            }
            if (m->nbuf == FH_AMAP_TRIG_N) m->maxfall = fmaxf(m->maxfall, fall);
            if (!head_ok(m, in, lim, lim)) { if (m->tries) { r->st = FH_MV_UNCLEAR; snprintf(r->res, sizeof r->res, "?"); finish(m, now); } else restart(m, now, "Keep still"); break; }
            if (m->nbuf == FH_AMAP_TRIG_N && fall >= FH_AMAP_TRIG_DB) phase(m, FH_MP_HOLD, now);
            else if (now - m->t_phase >= FH_AMAP_ACT_MS) verdict_cover(m, now, 0);
        } else if (t == T_TILT) {
            /* which way the tracker's roll reads is the Axes check's to say, not ours: the first tilt may go either way,
             * the second has to go the other */
            const int left = m->step == FH_MS_TILT_L;
            const float d = in->roll - m->att0[2], want = left ? 0 : -m->tilt_side;
            const int there = want != 0 ? d * want >= FH_AMAP_TILT_DEG : fabsf(d) >= FH_AMAP_TILT_DEG;
            m->trig_n = there ? m->trig_n + 1 : 0;
            if (m->trig_n >= FH_AMAP_TRIG_N) {
                if (left) m->tilt_side = d < 0 ? -1 : 1;
                m->trig_roll = in->roll;
                phase(m, FH_MP_HOLD, now);
            }
            else if (now - m->t_phase >= FH_AMAP_ACT_MS) { r->st = FH_MV_UNCLEAR; snprintf(r->res, sizeof r->res, "?"); finish(m, now); }
        } else if (t == T_SWEEP) {
            if (now - m->t_phase >= FH_AMAP_SWEEP_MS) { r->st = FH_MV_OK; snprintf(r->res, sizeof r->res, "ok"); finish(m, now); }
        }
        break;
    case FH_MP_WAIT:
        if (now - m->t_phase >= FH_AMAP_FOLD_WAIT_MS) phase(m, FH_MP_HOLD, now);
        break;
    case FH_MP_HOLD: {
        int ok = 1;
        if (t == T_COVER || t == T_NOSE) ok = head_ok(m, in, lim, lim);
        else if (t == T_TILT) ok = head_ok(m, in, lim, 1e9f) && fabsf(in->roll - m->trig_roll) <= FH_AMAP_TILT_HOLD_DEG;
        if (!ok) {
            if (m->tries) { r->st = FH_MV_UNCLEAR; snprintf(r->res, sizeof r->res, "?"); finish(m, now); }
            else restart(m, now, "Keep still");
            break;
        }
        push(m, in->L, FH_AMAP_HOLD_N);
        if (m->nbuf < FH_AMAP_HOLD_N) break;
        medians(m, r->hold, 0);
        r->yaw = wrap(in->yaw - m->att0[0]);
        r->pitch = in->pitch - m->att0[1];
        r->roll = in->roll;
        if (in->have_ph && r->have_ph) r->ph01[1] = in->ph01;
        else r->have_ph = 0;
        for (int k = 0; k < 4; k++) r->drop[k] = r->base[k] - r->hold[k];
        if (t == T_FOLD) verdict_fold(m, now);
        else if (t == T_UNFOLD) verdict_unfold(m, now);
        else phase(m, FH_MP_RELEASE, now);
        break;
    }
    case FH_MP_RELEASE: {
        int back = 1;
        for (int k = 0; k < 4; k++) if (fabsf(in->L[k] - m->base[k]) > FH_AMAP_BACK_DB) back = 0;
        if (back) { push(m, in->L, FH_AMAP_BACK_N); m->back_n++; } else { m->nbuf = 0; m->back_n = 0; }
        if (m->back_n >= FH_AMAP_BACK_N) {
            medians(m, r->rel, 0);
            if (t == T_TILT) verdict_tilt(m, now); else verdict_cover(m, now, 1);
        } else if (now - m->t_phase >= FH_AMAP_RELEASE_MS) {
            if (m->tries) { r->st = FH_MV_UNCLEAR; snprintf(r->res, sizeof r->res, "?"); finish(m, now); }
            else restart(m, now, "Hands off");
        }
        break;
    }
    default: break;
    }
}

static int nbtn(const fh_amap *m, const char **b) {
    if (m->summary) {
        int placed = 0, n = 0;
        for (int i = 0; i < FH_SPOT_N; i++) placed += m->place[i] >= 0;
        if (placed && !m->saved) b[n++] = "Save";
        b[n++] = "Redo";
        return n;
    }
    const int fold = type(m->step) == T_FOLD || type(m->step) == T_UNFOLD;
    int n = 0;
    if (fold) b[n++] = "Done";
    b[n++] = "Again";
    b[n++] = "Skip";
    return n;
}

int fh_amap_key(fh_amap *m, int key, uint64_t now) {
    if (!m->on) return 1;
    const char *b[3];
    const int n = nbtn(m, b);
    if (key == TG_UI_BACK) {
        logf_(m, 0, "map left at %s%s", FH_AMAP_STEP_KEY[m->step], m->saved ? "" : ", nothing saved");
        m->on = 0;
        return 1;
    }
    if (key == TG_UI_LEFT || key == TG_UI_UP) { if (m->sel > 0) m->sel--; return 0; }
    if (key == TG_UI_RIGHT || key == TG_UI_DOWN) { if (m->sel < n - 1) m->sel++; return 0; }
    if (key != TG_UI_OK) return 0;
    if (m->sel >= n) m->sel = n - 1;
    const char *w = b[m->sel];
    if (!strcmp(w, "Save")) return 2;
    if (!strcmp(w, "Redo")) { const int src = m->src; logf_(m, 0, "map redo"); fh_amap_start(m, src, now); return 0; }
    if (!strcmp(w, "Again")) { m->tries = 0; m->rec[m->step].st = FH_MV_NOW; restart(m, now, "Again"); m->tries = 0; return 0; }
    if (!strcmp(w, "Skip")) {
        m->rec[m->step].st = FH_MV_SKIP;
        snprintf(m->rec[m->step].res, sizeof m->rec[0].res, "skipped");
        logf_(m, 0, "map %s skipped", FH_AMAP_STEP_KEY[m->step]);
        next_step(m, now);
        return 0;
    }
    if (!strcmp(w, "Done") && (m->phase == FH_MP_BASE || m->phase == FH_MP_ACT)) {
        if (m->phase == FH_MP_BASE) {           /* Done before the base settled: the base so far, or the last levels */
            if (m->nbuf) medians(m, m->base, 0); else memcpy(m->base, m->last, sizeof m->base);
            memcpy(m->rec[m->step].base, m->base, sizeof m->base);
        }
        phase(m, FH_MP_WAIT, now);
    }
    return 0;
}

void fh_amap_saved(fh_amap *m, int ok) {
    m->saved = ok;
    logf_(m, 0, "map %s", ok ? "saved" : "not saved: the file could not be written");
}

void fh_amap_view_of(const fh_amap *m, fh_amap_view *v) {
    memset(v, 0, sizeof *v);
    v->on = m->on;
    if (!m->on) return;
    v->nsteps = m->nsteps;
    v->cur = m->summary ? m->nsteps : m->step;
    v->phase = m->phase;
    v->summary = m->summary;
    v->src = m->src;
    v->saved = m->saved;
    for (int i = 0; i < m->nsteps; i++) { v->st[i] = m->rec[i].st; snprintf(v->res[i], sizeof v->res[i], "%s", m->rec[i].res); }
    v->nbtn = nbtn(m, v->btn);
    v->sel = m->sel < v->nbtn ? m->sel : v->nbtn - 1;
    snprintf(v->now, sizeof v->now, "%s", m->now);
    snprintf(v->hint, sizeof v->hint, "%s", m->hint);
    for (int i = 0; i < FH_SPOT_N; i++) { v->place[i] = m->place[i]; v->conf[i] = m->conf[i]; v->placed += m->place[i] >= 0; }
    const int hold = m->phase == FH_MP_HOLD, rel = m->phase == FH_MP_RELEASE;
    v->bar = hold ? (float)m->nbuf / FH_AMAP_HOLD_N : rel ? 1.0f : m->phase == FH_MP_VERDICT ? 1.0f : 0;
    const int based = m->phase != FH_MP_BASE || type(m->step) == T_STILL;
    for (int k = 0; k < 4; k++) {
        v->base[k] = m->base[k];
        v->delta[k] = based && m->last_ok && !m->summary ? m->base[k] - m->last[k] : 0;
        if (m->phase == FH_MP_ACT && v->delta[k] >= FH_AMAP_TRIG_DB) v->hit |= 1 << k;
    }
    if (m->phase == FH_MP_HOLD && type(m->step) != T_FOLD && type(m->step) != T_UNFOLD)
        for (int k = 0; k < 4; k++) if (v->delta[k] >= FH_AMAP_TRIG_DB) v->hit |= 1 << k;
    if (m->phase == FH_MP_VERDICT) {
        v->hit = m->rec[m->step].chains;
        memcpy(v->delta, m->rec[m->step].drop, sizeof v->delta);
    }
    v->last = m->decided;
    if (m->decided >= 0) memcpy(v->last_drop, m->rec[m->decided].drop, sizeof v->last_drop);
}

static const char *chain_words(int chains, char *b) {
    int n = snprintf(b, 24, "%s", __builtin_popcount((unsigned)chains) == 1 ? "chain " : "chains ");
    if (!chains) snprintf(b + n, (size_t)(24 - n), "-");
    for (int k = 0, f = 1; k < 4; k++) if (chains >> k & 1) { n += snprintf(b + n, (size_t)(24 - n), "%s%d", f ? "" : ",", k); f = 0; }
    return b;
}

static const char *conf_word(int c) { return c == FH_MV_SURE ? "sure" : c == FH_MV_LIKELY ? "likely" : "open"; }

int fh_amap_file(const fh_amap *m, const char *made, int mhz, int bw, char *out, int max) {
    fh_ant_spot s[FH_SPOTS];
    fh_plog_spots("", s, FH_SPOTS);
    static const int STEP[FH_SPOT_N] = { FH_MS_FOLD_L, FH_MS_FOLD_R, FH_MS_BROW_L, FH_MS_BROW_R, FH_MS_NOSE, FH_MS_NOSE };
    int n = snprintf(out, (size_t)max, "source %s\nmade %s mhz %d width %d\n", m->src == FH_AMAP_SRC_PHASE ? "phase" : "log", made, mhz, bw);
    for (int i = 0; i < FH_SPOT_N && n < max; i++) {
        char label[16], ch[4] = "-";
        snprintf(label, sizeof label, "%s", s[i].label);
        for (char *c = label; *c; c++) if (*c == ' ') *c = '_';
        if (m->place[i] >= 0) snprintf(ch, sizeof ch, "%d", m->place[i]);
        const fh_amap_rec *r = &m->rec[STEP[i]];
        const char *word = m->place[i] >= 0 ? conf_word(m->conf[i])
                         : r->st == FH_MV_NONE || ((r->st == FH_MV_SURE || r->st == FH_MV_LIKELY) && r->chains) ? "none" : "open";
        n += snprintf(out + n, (size_t)(max - n), "spot %s %g %g %s guess %s\n", label, (double)s[i].x_cm, (double)s[i].y_cm, ch, word);
    }
    char cw[24];
    for (int i = 0; i < m->nsteps && n < max; i++) {
        const fh_amap_rec *r = &m->rec[i];
        if (type(i) == T_TILT)
            n += snprintf(out + n, (size_t)(max - n), "step %s roll %.0f q01 %.1f q02 %.1f q03 %.1f q12 %.1f q13 %.1f q23 %.1f verdict %s %s\n",
                          FH_AMAP_STEP_KEY[i], (double)r->roll, (double)r->q[0], (double)r->q[1], (double)r->q[2], (double)r->q[3],
                          (double)r->q[4], (double)r->q[5], FH_AMAP_VERDICT_KEY[r->st], chain_words(r->chains, cw));
        else
            n += snprintf(out + n, (size_t)(max - n), "step %s drop %.1f,%.1f,%.1f,%.1f verdict %s %s\n", FH_AMAP_STEP_KEY[i],
                          (double)r->drop[0], (double)r->drop[1], (double)r->drop[2], (double)r->drop[3], FH_AMAP_VERDICT_KEY[r->st],
                          chain_words(r->chains, cw));
    }
    return n < max ? n : -1;
}

int fh_amap_table(const fh_amap *m, char *out, int max) {
    int n = snprintf(out, (size_t)max, "# Map antennas: step verdict res base(4) hold(4) rel(4) drop(4) roll\n");
    for (int i = 0; i < m->nsteps && n < max; i++) {
        const fh_amap_rec *r = &m->rec[i];
        n += snprintf(out + n, (size_t)(max - n), "%s %s \"%s\" %.1f,%.1f,%.1f,%.1f %.1f,%.1f,%.1f,%.1f %.1f,%.1f,%.1f,%.1f %.1f,%.1f,%.1f,%.1f %.0f\n",
                      FH_AMAP_STEP_KEY[i], FH_AMAP_VERDICT_KEY[r->st], r->res, (double)r->base[0], (double)r->base[1], (double)r->base[2],
                      (double)r->base[3], (double)r->hold[0], (double)r->hold[1], (double)r->hold[2], (double)r->hold[3], (double)r->rel[0],
                      (double)r->rel[1], (double)r->rel[2], (double)r->rel[3], (double)r->drop[0], (double)r->drop[1], (double)r->drop[2],
                      (double)r->drop[3], (double)r->roll);
    }
    for (int k = 0; k < 4 && n < max; k++)
        n += snprintf(out + n, (size_t)(max - n), "points A%d fold_l %d fold_r %d brow_l %d brow_r %d nose %d\n", k, m->score[k][0],
                      m->score[k][1], m->score[k][2], m->score[k][3], m->score[k][4]);
    for (int i = 0; i < FH_SPOT_N && n < max; i++)
        n += snprintf(out + n, (size_t)(max - n), "place %d chain %d %s\n", i, m->place[i], conf_word(m->conf[i]));
    return n < max ? n : -1;
}

int fh_amap_drain(fh_amap *m, char (*lines)[320], int *mark, int max) {
    const int n = m->nlog < max ? m->nlog : max;
    for (int i = 0; i < n; i++) { memcpy(lines[i], m->log[i], sizeof m->log[0]); mark[i] = m->mark[i]; }
    memmove(m->log, m->log + n, sizeof m->log[0] * (size_t)(m->nlog - n));
    memmove(m->mark, m->mark + n, sizeof m->mark[0] * (size_t)(m->nlog - n));
    m->nlog -= n;
    return n;
}
