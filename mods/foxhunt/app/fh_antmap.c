// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_antmap.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fh_plog.h"
#include "tg_ui.h"


enum { POL_ASK = -1, POL_UNKNOWN, POL_CIRCULAR, POL_LINEAR };
static const char *const POL[] = { "Unknown", "Circular", "Linear" };

static const char *const PROMPT[FH_MS_COUNT][2] = {
    { "Face the drone, keep still", "Antennas up, hands down" },
    { "Cover the left antenna", "Wrap your hand around it" },
    { "Cover the right antenna", "Wrap your hand around it" },
    { "Cover the brow, left half", "Flat hand from the side" },
    { "Cover the brow, right half", "Flat hand from the side" },
    { "Cover the nose bridge", "Two fingers from below" },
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
static int cover(int t) { return t == T_COVER || t == T_NOSE; }
static int base_window(int t) { return t == T_STILL || cover(t) ? FH_AMAP_COVER_BASE_N : FH_AMAP_BASE_N; }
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
    m->t_gone = 0;
    m->nbuf = m->trig_n = 0;
    const char *event = ph == FH_MP_ACT && cover(type(m->step)) ? "cover" : FH_AMAP_PHASE_KEY[ph];
    logf_(m, 1, "map %s %s t=%llu", FH_AMAP_STEP_KEY[m->step], event, (unsigned long long)now * 1000ull);
}

static void prompt(fh_amap *m) {
    if (cover(type(m->step)) && m->phase == FH_MP_BASE) {
        snprintf(m->now, sizeof m->now, "Hands off, keep still");
        snprintf(m->hint, sizeof m->hint, "Wait for the cover prompt. Keep facing the drone");
        return;
    }
    if (m->phase == FH_MP_BASE && m->step >= FH_MS_FOLD_DOWN) {
        snprintf(m->now, sizeof m->now, "Face forward, keep still");
        snprintf(m->hint, sizeof m->hint, "Wait for the next prompt");
        return;
    }
    snprintf(m->now, sizeof m->now, "%s", PROMPT[m->step][0]);
    snprintf(m->hint, sizeof m->hint, "%s", PROMPT[m->step][1]);
}

static void begin_step(fh_amap *m, uint64_t now) {
    m->rec[m->step] = (fh_amap_rec){ .st = FH_MV_NOW };
    m->sel = 0;
    phase(m, m->step == FH_MS_SWEEP ? FH_MP_ACT : FH_MP_BASE, now);
    prompt(m);
}

void fh_amap_start(fh_amap *m, int src, uint64_t now) {
    memset(m, 0, sizeof *m);
    m->on = 1;
    m->src = src;
    m->nsteps = src == FH_AMAP_SRC_PHASE ? FH_MS_COUNT : FH_MS_SWEEP;
    m->decided = -1;
    for (int i = 0; i < FH_SPOT_N; i++) m->place[i] = -1;
    logf_(m, 0, "map start, levels from the %s", src == FH_AMAP_SRC_PHASE ? "phase log (dB)" : "radio log (dBm)");
    m->pol = POL_ASK;
    m->t_phase = now;
    snprintf(m->now, sizeof m->now, "Transmitter polarisation?");
    snprintf(m->hint, sizeof m->hint, "LHCP or RHCP: choose Circular to skip Fold and Tilt");
}

static float med(const float *v, int n, float *spread) {
    float t[FH_AMAP_BUF];
    memcpy(t, v, sizeof(float) * (size_t)n);
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && t[j - 1] > t[j]; j--) { const float x = t[j]; t[j] = t[j - 1]; t[j - 1] = x; }
    if (spread) *spread = n >= 3 ? t[n - 2] - t[1] : 0;
    return n ? (n & 1 ? t[n / 2] : 0.5f * (t[n / 2 - 1] + t[n / 2])) : 0;
}

static void medians(const fh_amap *m, float out[4], int last) {
    const int from = last && m->nbuf > last ? m->nbuf - last : 0;
    for (int k = 0; k < 4; k++) out[k] = med(m->buf[k] + from, m->nbuf - from, NULL);
}

static void push(fh_amap *m, const float L[4], int window) {
    if (m->nbuf == window || m->nbuf == FH_AMAP_BUF) {
        for (int k = 0; k < 4; k++) memmove(m->buf[k], m->buf[k] + 1, sizeof(float) * (size_t)(m->nbuf - 1));
        m->nbuf--;
    }
    for (int k = 0; k < 4; k++) m->buf[k][m->nbuf] = L[k];
    m->nbuf++;
}

static int steady(fh_amap *m) {
    for (int k = 0; k < 4; k++) {
        m->base[k] = med(m->buf[k], m->nbuf, &m->spread[k]);
        if (m->spread[k] > FH_AMAP_STEADY_DB) return 0;
    }
    return 1;
}

static float wrap(float a) { while (a > 180) a -= 360; while (a < -180) a += 360; return a; }

/* ---- points and places ---- */

static int group_of(int step) { return step == FH_MS_NOSE ? FH_SPOT_NOSE : step - FH_MS_FOLD_L; }

static void place_all(fh_amap *m) {
    memset(m->score, 0, sizeof m->score);
    for (int i = 0; i < FH_SPOT_N; i++) { m->place[i] = -1; m->conf[i] = 0; }
    const fh_amap_rec *down = &m->rec[FH_MS_FOLD_DOWN], *tilt = &m->rec[FH_MS_TILT_R];
    for (int k = 0; k < 4; k++) {
        int *score = m->score[k];
        for (int step = FH_MS_FOLD_L; step <= FH_MS_NOSE; step++) {
            const fh_amap_rec *r = &m->rec[step];
            if (!(r->chains >> k & 1) || (r->st != FH_MV_SURE && r->st != FH_MV_LIKELY)) continue;
            score[group_of(step)] = r->st == FH_MV_SURE ? FH_AMAP_PLACE_SURE : FH_AMAP_PLACE_LIKELY;
        }
        if (m->rec[FH_MS_UNFOLD].st == FH_MV_SURE && down->st == FH_MV_SURE &&
            __builtin_popcount((unsigned)down->chains) <= 2) {
            const int folded = down->chains >> k & 1;
            for (int g = 0; g <= FH_SPOT_NOSE; g++)
                if (score[g] && (g <= FH_SPOT_FOLD_R) == folded) score[g]++;
        }
        if ((tilt->st == FH_MV_SURE || tilt->st == FH_MV_LIKELY) && (tilt->chains >> k & 1) && score[FH_SPOT_NOSE])
            score[FH_SPOT_NOSE]++;
        int best = 0, second = 0;
        for (int g = 1; g <= FH_SPOT_NOSE; g++) {
            if (score[g] > score[best]) { second = score[best]; best = g; }
            else if (score[g] > second) second = score[g];
        }
        const int lead = score[best] - second;
        if (score[best] < FH_AMAP_PLACE_LIKELY || lead < FH_AMAP_PLACE_LIKELY_LEAD) continue;
        const int sure = m->rec[FH_MS_FOLD_L + best].st == FH_MV_SURE && lead >= FH_AMAP_PLACE_SURE_LEAD;
        const int slot = best == FH_SPOT_NOSE && m->place[best] >= 0 ? FH_SPOT_NOSE2 : best;
        if (m->place[slot] >= 0) continue;
        m->place[slot] = k;
        m->conf[slot] = sure ? FH_MV_SURE : FH_MV_LIKELY;
    }
}

/* ---- verdicts ---- */

static void sorted(const float D[4], int idx[4]) {
    for (int i = 0; i < 4; i++) idx[i] = i;
    for (int i = 1; i < 4; i++) for (int j = i; j > 0 && D[idx[j - 1]] < D[idx[j]]; j--) { const int x = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = x; }
}

static void next_step(fh_amap *m, uint64_t now);

static void restart(fh_amap *m, uint64_t now, const char *why) {
    m->rec[m->step] = (fh_amap_rec){ .st = FH_MV_NOW };
    place_all(m);
    m->tries++;
    logf_(m, 0, "map %s again: %s", FH_AMAP_STEP_KEY[m->step], why);
    phase(m, FH_MP_BASE, now);
    prompt(m);
    if (cover(type(m->step))) snprintf(m->hint, sizeof m->hint, "%s. Wait for the cover prompt", why);
}

static void finish(fh_amap *m, uint64_t now) {
    fh_amap_rec *r = &m->rec[m->step];
    place_all(m);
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
    phase(m, FH_MP_VERDICT, now);
}

static int cover_hit(const fh_amap *m, const float drop[4], float *gap) {
    int idx[4];
    sorted(drop, idx);
    const float pair = drop[idx[1]] - drop[idx[2]];
    const int two = m->step == FH_MS_NOSE && pair >= FH_AMAP_LIKELY_GAP;
    *gap = two ? pair : drop[idx[0]] - drop[idx[1]];
    const float swing = two ? fmaxf(m->spread[idx[0]], m->spread[idx[1]]) : m->spread[idx[0]];
    if (*gap < fmaxf(FH_AMAP_LIKELY_GAP, swing + FH_AMAP_MARGIN_DB)) return 0;
    return (1 << idx[0]) | (two ? 1 << idx[1] : 0);
}

static void verdict_cover(fh_amap *m, uint64_t now, int triggered) {
    fh_amap_rec *r = &m->rec[m->step];
    int idx[4];
    sorted(r->drop, idx);
    float gap;
    const int hit = cover_hit(m, r->drop, &gap);
    const int nose = m->step == FH_MS_NOSE;
    int st = FH_MV_UNCLEAR, chains = 0;
    if (!triggered) st = m->maxfall < FH_AMAP_LIKELY_GAP ? FH_MV_NONE : FH_MV_UNCLEAR;
    else if (hit && hit == m->trigger && m->matches >= FH_AMAP_HOLD_MATCH) {
        chains = hit;
        st = gap >= FH_AMAP_SURE_GAP && (!nose || hit != (1 << idx[0])) ? FH_MV_SURE : FH_MV_LIKELY;
    }
    if (st == FH_MV_UNCLEAR && m->tries == 0) { restart(m, now, triggered ? "Cover again" : "Only that spot"); return; }
    r->st = st;
    r->chains = chains;
    if (st == FH_MV_NONE) snprintf(r->res, sizeof r->res, "none");
    else if (st == FH_MV_UNCLEAR) snprintf(r->res, sizeof r->res, "?");
    else if (chains == (1 << idx[0])) snprintf(r->res, sizeof r->res, "A%d  %+d", idx[0], -(int)lroundf(gap));
    else snprintf(r->res, sizeof r->res, "A%d A%d  %+d", idx[0] < idx[1] ? idx[0] : idx[1], idx[0] < idx[1] ? idx[1] : idx[0], -(int)lroundf(gap));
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
    finish(m, now);
}

static void verdict_unfold(fh_amap *m, uint64_t now) {
    fh_amap_rec *r = &m->rec[m->step];
    const fh_amap_rec *down = &m->rec[FH_MS_FOLD_DOWN];
    const int have = down->st == FH_MV_SURE || down->st == FH_MV_LIKELY || down->st == FH_MV_NONE;
    int back = have;
    for (int k = 0; k < 4 && have; k++) {
        r->drop[k] = down->base[k] - r->hold[k];
        if (fabsf(r->drop[k]) > FH_AMAP_FOLD_BACK) back = 0;
    }
    r->st = back ? FH_MV_SURE : FH_MV_UNCLEAR;
    snprintf(r->res, sizeof r->res, "%s", !have ? "?" : back ? "back" : "moved");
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
    fh_amap_rec *left = &m->rec[FH_MS_TILT_L];
    if (m->step == FH_MS_TILT_L) m->have_ql = 1;
    r->st = FH_MV_OK;
    snprintf(r->res, sizeof r->res, "A%d A%d  %+d", PI_[big], PJ_[big], (int)lroundf(r->q[big]));
    if (m->step == FH_MS_TILT_R && m->have_ql) {
        int best = 0;
        float d[6];
        for (int q = 0; q < 6; q++) { d[q] = left->q[q] - r->q[q]; if (fabsf(d[q]) > fabsf(d[best])) best = q; }
        const int other = 5 - best, flips = left->q[best] * r->q[best] < 0;
        int st = FH_MV_UNCLEAR;
        if (flips && fabsf(d[other]) < FH_AMAP_TILT_REST) st = fabsf(d[best]) >= FH_AMAP_TILT_SURE ? FH_MV_SURE : fabsf(d[best]) >= FH_AMAP_TILT_LIKELY ? FH_MV_LIKELY : FH_MV_UNCLEAR;
        const int pair = 1 << PI_[best] | 1 << PJ_[best];
        m->rec[FH_MS_TILT_L].st = r->st = st;
        if (st != FH_MV_UNCLEAR) {
            m->rec[FH_MS_TILT_L].chains = r->chains = pair;
            snprintf(m->rec[FH_MS_TILT_L].res, sizeof r->res, "A%d A%d  %+d", PI_[best], PJ_[best], (int)lroundf(left->q[best]));
            snprintf(r->res, sizeof r->res, "A%d A%d  %+d", PI_[best], PJ_[best], (int)lroundf(r->q[best]));
        } else snprintf(r->res, sizeof r->res, "?");
    }
    finish(m, now);
}

static void next_step(fh_amap *m, uint64_t now) {
    m->tries = 0;
    if (m->step == FH_MS_NOSE && m->pol == POL_CIRCULAR) {
        while (m->step < FH_MS_TILT_R) {
            fh_amap_rec *r = &m->rec[++m->step];
            r->st = FH_MV_SKIP;
            snprintf(r->res, sizeof r->res, "skipped");
        }
    }
    if (++m->step >= m->nsteps) {
        m->summary = 1;
        m->step = FH_MS_SUMMARY;
        place_all(m);
        int placed = 0;
        for (int i = 0; i < FH_SPOT_N; i++) placed += m->place[i] >= 0;
        snprintf(m->now, sizeof m->now, "%d of 4 placed", placed);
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
                snprintf(w[g], sizeof w[g], "%s", r->chains ? "not placed" : r->st == FH_MV_NONE ? "not ours" : "open");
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

static int sample_hit(const fh_amap *m, const fh_amap_in *in, float drop[4]) {
    for (int k = 0; k < 4; k++) drop[k] = m->base[k] - in->L[k];
    float gap;
    const int hit = cover_hit(m, drop, &gap);
    return gap >= FH_AMAP_SURE_GAP || head_ok(m, in, FH_AMAP_CLOSE_DEG, FH_AMAP_CLOSE_DEG) ? hit : 0;
}

static float relative_spread(const float ref[4], const float levels[4]) {
    float lo = 1e9f, hi = -1e9f;
    for (int k = 0; k < 4; k++) {
        const float d = ref[k] - levels[k];
        lo = fminf(lo, d);
        hi = fmaxf(hi, d);
    }
    return hi - lo;
}

void fh_amap_feed(fh_amap *m, uint64_t now, const fh_amap_in *in) {
    if (!m->on || m->summary || m->pol == POL_ASK) return;
    memcpy(m->last, in->L, sizeof m->last);
    m->last_ok = in->ok;
    const int t = type(m->step);
    fh_amap_rec *r = &m->rec[m->step];
    if (m->phase == FH_MP_VERDICT) { if (now - m->t_phase >= FH_AMAP_VERDICT_MS) next_step(m, now); return; }
    if (!in->ok || (cover(t) && in->clip)) {
        if (cover(t) && m->phase != FH_MP_BASE && in->clip) restart(m, now, "Step back");
        if (m->phase == FH_MP_BASE || cover(t)) m->nbuf = m->trig_n = 0;
        snprintf(m->hint, sizeof m->hint, "%s", in->clip ? "Step back: the radio clips" : "No levels. It goes on when they come back");
        if (!m->t_gone) m->t_gone = now;
        return;
    }
    if (m->t_gone) { m->t_phase += now - m->t_gone; m->t_gone = 0; prompt(m); }
    const float lim = t == T_TILT ? FH_AMAP_HEAD_TILT_DEG : cover(t) ? FH_AMAP_COVER_HEAD_DEG : FH_AMAP_HEAD_DEG;
    switch (m->phase) {
    case FH_MP_BASE: {
        if (cover(t) && m->rec[FH_MS_STILL].st != FH_MV_OK) {
            snprintf(m->hint, sizeof m->hint, "No clear reference. Redo Still or skip this spot");
            break;
        }
        const int win = base_window(t);
        if (!m->nbuf) { m->att0[0] = in->yaw; m->att0[1] = in->pitch; m->att0[2] = in->roll; }
        else if (!head_ok(m, in, FH_AMAP_HEAD_DEG, FH_AMAP_HEAD_DEG)) { m->nbuf = 0; m->att0[0] = in->yaw; m->att0[1] = in->pitch; m->att0[2] = in->roll; }
        push(m, in->L, win);
        if (m->nbuf < win || !steady(m)) {
            if (now - m->t_phase >= FH_AMAP_REFLECT_MS && m->nbuf == win) {
                prompt(m);
                snprintf(m->hint, sizeof m->hint, "Levels vary. Hold still or skip");
            }
            break;
        }
        if (cover(t) && relative_spread(m->rec[FH_MS_STILL].base, m->base) >= FH_AMAP_STILL_DB) {
            prompt(m);
            snprintf(m->hint, sizeof m->hint, "%s", now - m->t_phase >= FH_AMAP_REFLECT_MS ? "Levels vary. Hands clear?" : "Uncover all antennas and face the original direction");
            m->nbuf = 0;
            break;
        }
        m->att0[0] = in->yaw; m->att0[1] = in->pitch; m->att0[2] = in->roll;
        memcpy(r->base, m->base, sizeof r->base);
        r->have_ph = in->have_ph;
        r->ph01[0] = in->ph01;
        if (t == T_STILL || cover(t)) {
            int far = 0;
            for (int k = 0; k < 4; k++) if (m->src == FH_AMAP_SRC_LOG && m->base[k] < in->floor_db + FH_AMAP_FLOOR_DB) far = 1;
            if (m->src == FH_AMAP_SRC_PHASE && !in->strong) far = 1;
            if (far || in->clip) {
                snprintf(m->hint, sizeof m->hint, "%s", far ? "Go closer: a chain is near the noise" : "Step back: the radio clips");
                snprintf(m->now, sizeof m->now, "%s", far ? "Go closer" : "Step back");
                m->nbuf = 0;
                break;
            }
        }
        if (t == T_STILL) {
            r->st = FH_MV_OK;
            snprintf(r->res, sizeof r->res, "ok");
            finish(m, now);
            break;
        }
        phase(m, FH_MP_ACT, now);
        prompt(m);
        m->maxfall = 0;
        break;
    }
    case FH_MP_ACT:
        if (cover(t)) {
            if (now - m->t_phase <= FH_AMAP_CUE_MS) break;
            float drop[4];
            const int hit = sample_hit(m, in, drop);
            m->trig_n = hit && hit == m->trigger ? m->trig_n + 1 : !!hit;
            m->trigger = hit;
            push(m, drop, FH_AMAP_TRIG_N);
            if (m->nbuf == FH_AMAP_TRIG_N) {
                int idx[4];
                medians(m, drop, 0);
                sorted(drop, idx);
                m->maxfall = fmaxf(m->maxfall, drop[idx[0]] - drop[idx[2]]);
            }
            if (!head_ok(m, in, lim, lim)) { if (m->tries) { r->st = FH_MV_UNCLEAR; snprintf(r->res, sizeof r->res, "?"); finish(m, now); } else restart(m, now, "Keep still"); break; }
            if (m->trig_n >= FH_AMAP_TRIG_N) phase(m, FH_MP_HOLD, now);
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
        if (cover(t)) ok = head_ok(m, in, FH_AMAP_HOLD_ABORT_DEG, FH_AMAP_HOLD_ABORT_DEG);
        else if (t == T_TILT) ok = head_ok(m, in, lim, 1e9f) && fabsf(in->roll - m->trig_roll) <= FH_AMAP_TILT_HOLD_DEG;
        if (!ok) {
            if (m->tries) { r->st = FH_MV_UNCLEAR; snprintf(r->res, sizeof r->res, "?"); finish(m, now); }
            else restart(m, now, "Keep still");
            break;
        }
        if (cover(t)) {
            float drop[4];
            if (!m->nbuf) m->matches = 0;
            m->matches += head_ok(m, in, lim, lim) && sample_hit(m, in, drop) == m->trigger;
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
        if (cover(t)) {
            if (!head_ok(m, in, lim, lim)) m->nbuf = 0;
            else push(m, in->L, FH_AMAP_BACK_N);
            medians(m, r->rel, 0);
            for (int k = 0; k < 4; k++)
                if ((m->trigger & (1 << k)) && fabsf(r->rel[k] - r->base[k]) > FH_AMAP_COVER_BACK_DB) back = 0;
        } else {
            for (int k = 0; k < 4; k++) if (fabsf(in->L[k] - m->base[k]) > FH_AMAP_BACK_DB) back = 0;
            if (back) push(m, in->L, FH_AMAP_BACK_N); else m->nbuf = 0;
        }
        if (back && m->nbuf >= FH_AMAP_BACK_N) {
            medians(m, r->rel, 0);
            if (t == T_TILT) verdict_tilt(m, now); else verdict_cover(m, now, 1);
        } else if (now - m->t_phase >= FH_AMAP_RELEASE_MS) {
            if (m->tries) { r->st = FH_MV_UNCLEAR; snprintf(r->res, sizeof r->res, "?"); finish(m, now); }
            else restart(m, now, "Hands off. Face the same way");
        }
        break;
    }
    default: break;
    }
}

static int nbtn(const fh_amap *m, const char **b) {
    if (m->pol == POL_ASK) {
        for (int i = 0; i < 3; i++) b[i] = POL[i];
        return 3;
    }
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
    b[n++] = cover(type(m->step)) && m->rec[FH_MS_STILL].st != FH_MV_OK ? "Redo" : "Again";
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
    if (m->pol == POL_ASK) {
        m->pol = m->sel;
        logf_(m, 0, "map polarisation %s", POL[m->pol]);
        begin_step(m, now);
        return 0;
    }
    const char *w = b[m->sel];
    if (!strcmp(w, "Save")) return 2;
    if (!strcmp(w, "Redo")) { const int src = m->src; logf_(m, 0, "map redo"); fh_amap_start(m, src, now); return 0; }
    if (!strcmp(w, "Again") || !strcmp(w, "Skip")) {
        if (m->step == FH_MS_TILT_L) { m->have_ql = 0; m->tilt_side = 0; }
        if (m->step == FH_MS_TILT_R && m->have_ql) {
            m->rec[FH_MS_TILT_L].st = FH_MV_OK;
            m->rec[FH_MS_TILT_L].chains = 0;
        }
    }
    if (!strcmp(w, "Again")) { restart(m, now, "Again"); m->tries = 0; return 0; }
    if (!strcmp(w, "Skip")) {
        m->rec[m->step] = (fh_amap_rec){ .st = FH_MV_SKIP };
        place_all(m);
        snprintf(m->rec[m->step].res, sizeof m->rec[0].res, "skipped");
        logf_(m, 0, "map %s skipped", FH_AMAP_STEP_KEY[m->step]);
        next_step(m, now);
        return 0;
    }
    if (!strcmp(w, "Done") && (m->phase == FH_MP_BASE || m->phase == FH_MP_ACT)) {
        if (m->phase == FH_MP_BASE) {
            m->rec[m->step].st = FH_MV_UNCLEAR;
            snprintf(m->rec[m->step].res, sizeof m->rec[0].res, "no base");
            finish(m, now);
            return 0;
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
    v->asking = m->pol == POL_ASK;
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
    const int t = type(m->step), based = m->phase != FH_MP_BASE;
    if (!based && m->nbuf < base_window(t)) v->bar = (float)m->nbuf / base_window(t);
    if (cover(t) && rel && !m->t_gone) {
        snprintf(v->now, sizeof v->now, "Let go, hands down");
        snprintf(v->hint, sizeof v->hint, "Face the same way as before");
    } else if (cover(t) && hold && !m->t_gone) {
        snprintf(v->now, sizeof v->now, "Keep it covered");
        snprintf(v->hint, sizeof v->hint, "Stay still until Let go");
    } else if (cover(t) && m->phase == FH_MP_VERDICT) {
        snprintf(v->now, sizeof v->now, "Hands off");
        snprintf(v->hint, sizeof v->hint, "%s: %s", FH_AMAP_STEP_LABEL[m->step], FH_AMAP_VERDICT_KEY[v->st[m->step]]);
    }
    for (int k = 0; k < 4; k++) {
        v->base[k] = m->base[k];
        v->delta[k] = based && m->last_ok && !m->summary ? m->base[k] - m->last[k] : 0;
        if (t == T_TILT && (m->phase == FH_MP_ACT || hold) && v->delta[k] >= FH_AMAP_TILT_HIT_DB) v->hit |= 1 << k;
    }
    if (cover(t) && (m->phase == FH_MP_ACT || hold) && !m->t_gone) {
        if (hold) v->hit = m->trigger;
        if (m->nbuf) {
            medians(m, v->delta, FH_AMAP_TRIG_N);
            if (hold) for (int k = 0; k < 4; k++) v->delta[k] = m->base[k] - v->delta[k];
        }
    }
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
                         : r->st == FH_MV_NONE ? "none" : "open";
        n += snprintf(out + n, (size_t)(max - n), "spot %s %g %g %s guess %s\n", label, (double)s[i].x_cm, (double)s[i].y_cm, ch, word);
    }
    if (n < max && m->pol != POL_ASK) n += snprintf(out + n, (size_t)(max - n), "polarisation %s\n", POL[m->pol]);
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
