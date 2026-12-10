// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_axes.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "tg_ui.h"

static const char *const PROMPT[FH_AX_COUNT][2] = {
    { "Look ahead, keep still", "5 s, the head still" },
    { "Right ear to the shoulder", "15 degrees or more, then back" },
    { "Left ear to the shoulder", "15 degrees or more, then back" },
    { "Look up", "15 degrees or more, then back" },
    { "Look down", "15 degrees or more, then back" },
    { "Turn right, a quarter", "45 degrees or more" },
    { "Turn left, back and a quarter more", "45 degrees past where you started" },
    { "Face your mark, press OK", "Any fixed thing ahead: the drone, a post, a corner" },
    { "All the way round to the right", "Face the mark again, then OK. The arrow must keep pointing at your mark" },
    { "All the way round to the left", "Face the mark again, then OK. The arrow must keep pointing at your mark" },
};
/* the asked axis (index into d: 0 yaw, 1 pitch, 2 roll) and its sign, steps 1 to 6 */
static const int AXIS_OF[FH_AX_COUNT] = { -1, 2, 2, 1, 1, 0, 0, -1, -1, -1 }, SIGN_OF[FH_AX_COUNT] = { 0, 1, -1, 1, -1, 1, -1, 0, 0, 0 };

static void logf_(fh_axes *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logf_(fh_axes *a, const char *fmt, ...) {
    if (a->nlog >= (int)(sizeof a->log / sizeof a->log[0])) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->log[a->nlog++], sizeof a->log[0], fmt, ap);
    va_end(ap);
}

static float thr(int s) { return AXIS_OF[s] == 0 ? FH_AXES_TURN_DEG : FH_AXES_TILT_DEG; }
static float tmax(int s) { return AXIS_OF[s] == 0 ? FH_AXES_TURN_MAX : FH_AXES_TILT_MAX; }

static void prompt(fh_axes *a) {
    snprintf(a->now, sizeof a->now, "%s", PROMPT[a->step][0]);
    snprintf(a->hint, sizeof a->hint, "%s", PROMPT[a->step][1]);
}

static void begin_step(fh_axes *a, uint64_t now) {
    a->st[a->step] = FH_AV_NOW;
    a->phase = FH_AP_WATCH;
    a->t_step = a->t_phase = now;
    a->nw = 0;
    a->sel = 0;
    a->start[0] = a->yaw_u; a->start[1] = a->pitch; a->start[2] = a->roll;
    memcpy(a->onset, a->start, sizeof a->onset);
    a->armed = 0;
    prompt(a);
    if (a->step == FH_AX_ROUND_R || a->step == FH_AX_ROUND_L) a->t_round = now;
    logf_(a, "axes %s start t=%llu ypr=%.1f,%.1f,%.1f", FH_AXES_STEP_KEY[a->step], (unsigned long long)now * 1000ull, (double)a->yaw_u,
          (double)a->pitch, (double)a->roll);
}

static void reset(fh_axes *a, uint64_t now) {
    memset(a, 0, sizeof *a);
    a->on = 1;
    a->t_last = now;
}

void fh_axes_start(fh_axes *a, uint64_t now) {
    reset(a, now);
    logf_(a, "axes start");
    begin_step(a, now);
}

void fh_axes_start_at(fh_axes *a, int step, uint64_t now) {
    reset(a, now);
    a->step = step;
    a->have_ref = -1;                       /* the first sample becomes step 1's attitude */
    begin_step(a, now);
}

void fh_axes_rounds(float c_r, float t_r, float c_l, float t_l, float *drift, float *scale) {
    *drift = (t_r > 0 && t_l > 0) ? (c_r / t_r + c_l / t_l) / 2 : 0;
    *scale = (c_r - c_l) / 720;
}

static void summary(fh_axes *a, uint64_t now) {
    static const char *const NAME[3] = { "Roll", "Pitch", "Yaw" };
    a->summary = 1;
    a->step = FH_AX_SUMMARY;
    a->phase = FH_AP_DONE;
    a->sel = 0;
    fh_axes_view v;
    fh_axes_view_of(a, &v);
    snprintf(a->now, sizeof a->now, "Axes: %d of 3", v.passed);
    int n = 0, rev = 0;
    a->hint[0] = 0;
    for (int x = 0; x < 3; x++)
        if (v.axis[x] == FH_AV_REVERSED) { n += snprintf(a->hint + n, sizeof a->hint - (size_t)n, "%s reversed. ", NAME[x]); rev = 1; }
    if (rev) n += snprintf(a->hint + n, sizeof a->hint - (size_t)n, "Report this. ");
    const float dr = a->have_rounds ? a->drift : a->have_rest ? a->rest_drift : 0;
    if ((a->have_rounds && fabsf(a->drift) > FH_AXES_DRIFT) || (a->st[FH_AX_STILL] == FH_AV_DRIFT && !a->have_rounds))
        snprintf(a->hint + n, sizeof a->hint - (size_t)n, "Drift %.1f. Power off and on, let the goggles lie still for 20 s", (double)fabsf(dr));
    else if (a->have_rounds)
        snprintf(a->hint + n, sizeof a->hint - (size_t)n, "Drift %.2f deg/s, scale %+.1f %%", (double)a->drift, (double)(a->scale * 100));
    else snprintf(a->hint + n, sizeof a->hint - (size_t)n, "Drift not measured");
    logf_(a, "axes summary t=%llu: %s. %s", (unsigned long long)now * 1000ull, a->now, a->hint);
}

static void next_step(fh_axes *a, uint64_t now) {
    a->tries = 0;
    if (++a->step >= FH_AX_COUNT) { summary(a, now); return; }
    begin_step(a, now);
}

static void verdict(fh_axes *a, uint64_t now, int st) {
    a->st[a->step] = st;
    a->phase = st == FH_AV_SMALL || st == FH_AV_SHAKY || st == FH_AV_NOTRACK ? FH_AP_STUCK : FH_AP_VERDICT;
    a->t_phase = now;
    logf_(a, "axes %s %s t=%llu from=%.1f,%.1f,%.1f to=%.1f,%.1f,%.1f res=%s", FH_AXES_STEP_KEY[a->step], FH_AXES_VERDICT_KEY[st],
          (unsigned long long)now * 1000ull, (double)a->start[0], (double)a->start[1], (double)a->start[2], (double)a->yaw_u,
          (double)a->pitch, (double)a->roll, a->res[a->step][0] ? a->res[a->step] : "-");
    if (a->phase == FH_AP_STUCK) {
        snprintf(a->hint, sizeof a->hint, "%s", st == FH_AV_SMALL ? "Not far enough. Again, or Skip"
                                              : st == FH_AV_NOTRACK ? "No head tracker. Again, or Skip" : "Too shaky. Again, or Skip");
    }
}

static void again(fh_axes *a, uint64_t now, const char *why) {
    a->tries++;
    logf_(a, "axes %s again: %s", FH_AXES_STEP_KEY[a->step], why);
    begin_step(a, now);
    snprintf(a->hint, sizeof a->hint, "%s. %s", why, PROMPT[a->step][1]);
}

static void still(fh_axes *a, uint64_t now, int hz) {
    if (hz < FH_AXES_MIN_HZ) {
        a->nw = 0;
        if (now - a->t_step >= FH_AXES_GONE_MS) verdict(a, now, FH_AV_NOTRACK);
        return;
    }
    const int cap = (int)(sizeof a->wt / sizeof a->wt[0]);
    if (a->nw == cap) {
        memmove(a->wt, a->wt + 1, sizeof a->wt[0] * (size_t)(cap - 1)); memmove(a->wy, a->wy + 1, sizeof a->wy[0] * (size_t)(cap - 1));
        memmove(a->wp, a->wp + 1, sizeof a->wp[0] * (size_t)(cap - 1)); memmove(a->wr, a->wr + 1, sizeof a->wr[0] * (size_t)(cap - 1));
        a->nw--;
    }
    a->wt[a->nw] = now; a->wy[a->nw] = a->yaw_u; a->wp[a->nw] = a->pitch; a->wr[a->nw] = a->roll;
    a->nw++;
    int from = 0;
    while (from < a->nw - 1 && now - a->wt[from + 1] >= FH_AXES_STILL_MS) from++;
    if (now - a->wt[from] < FH_AXES_STILL_MS - 50) {
        if (now - a->t_step >= FH_AXES_WAIT_MS) verdict(a, now, FH_AV_SHAKY);
        return;
    }
    float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f }, mp = 0, mr = 0, my = 0;
    double st = 0, sy = 0, stt = 0, sty = 0;
    const int n = a->nw - from;
    for (int i = from; i < a->nw; i++) {
        const float v[3] = { a->wy[i], a->wp[i], a->wr[i] };
        for (int k = 0; k < 3; k++) { lo[k] = fminf(lo[k], v[k]); hi[k] = fmaxf(hi[k], v[k]); }
        const double t = (double)(a->wt[i] - a->wt[from]) / 1000.0;
        st += t; sy += v[0]; stt += t * t; sty += t * v[0];
        mp += v[1]; mr += v[2]; my += v[0];
    }
    if (hi[1] - lo[1] > FH_AXES_STILL_PP || hi[2] - lo[2] > FH_AXES_STILL_PP) {
        memmove(a->wt, a->wt + a->nw - 1, sizeof a->wt[0]); memmove(a->wy, a->wy + a->nw - 1, sizeof a->wy[0]);
        memmove(a->wp, a->wp + a->nw - 1, sizeof a->wp[0]); memmove(a->wr, a->wr + a->nw - 1, sizeof a->wr[0]);
        a->nw = 1;
        snprintf(a->hint, sizeof a->hint, "Shaky: keep still. %s", PROMPT[FH_AX_STILL][1]);
        if (now - a->t_step >= FH_AXES_WAIT_MS) verdict(a, now, FH_AV_SHAKY);
        return;
    }
    const double den = n * stt - st * st;
    a->rest_drift = den > 0 ? (float)((n * sty - st * sy) / den) : 0;
    for (int k = 0; k < 3; k++) a->rest_pp[k] = hi[k] - lo[k];
    a->level[0] = mp / (float)n; a->level[1] = mr / (float)n;
    a->ref[0] = my / (float)n; a->ref[1] = a->level[0]; a->ref[2] = a->level[1];
    a->have_ref = 1;
    a->have_rest = 1;
    a->hz = hz;
    snprintf(a->res[FH_AX_STILL], sizeof a->res[0], "%+.3f", (double)a->rest_drift);
    verdict(a, now, fabsf(a->rest_drift) > FH_AXES_STILL_RATE ? FH_AV_DRIFT : FH_AV_OK);
}

static void motion(fh_axes *a, uint64_t now) {
    const int s = a->step, x = AXIS_OF[s], sg = SIGN_OF[s];
    const float d[3] = { a->yaw_u - a->ref[0], a->pitch - a->ref[1], a->roll - a->ref[2] };
    const float cur[3] = { a->yaw_u, a->pitch, a->roll };
    const float val = d[x] * (float)sg, moved = (cur[x] - a->start[x]) * (float)sg;
    /* the motion's onset: where the head was the last time it was not yet on its way (the purity is measured from there) */
    if (a->phase == FH_AP_WATCH && val < thr(s) / 3) { memcpy(a->onset, cur, sizeof a->onset); a->armed = 1; }
    if (a->phase == FH_AP_WATCH) {
        if (moved <= -thr(s) && val <= -thr(s) / 3) {     /* the wrong way from where the step began, and past step 1's attitude */
            a->got[s] = cur[x] - a->start[x];
            snprintf(a->res[s], sizeof a->res[0], "%+.0f", (double)a->got[s]);
            verdict(a, now, FH_AV_REVERSED);
        } else if (val >= thr(s) && a->armed) {
            a->phase = FH_AP_PEAK;
            a->t_phase = now;
            a->peak = val;
            for (int k = 0; k < 3; k++) a->peak_d[k] = cur[k] - a->onset[k];
        } else if (now - a->t_step >= FH_AXES_WAIT_MS) {
            snprintf(a->res[s], sizeof a->res[0], "%+.0f", (double)(d[x]));
            verdict(a, now, FH_AV_SMALL);
        }
        return;
    }
    if (val > a->peak) {
        a->peak = val;
        for (int k = 0; k < 3; k++) a->peak_d[k] = cur[k] - a->onset[k];
    }
    if (now - a->t_phase < FH_AXES_PEAK_MS && fabsf(val - a->peak) < FH_AXES_PEAK_BACK) return;
    a->got[s] = a->peak * (float)sg;
    snprintf(a->res[s], sizeof a->res[0], "%+.0f", (double)a->got[s]);
    const float asked = fabsf(a->peak_d[x]);
    float other = 0;
    for (int k = 0; k < 3; k++) if (k != x) other = fmaxf(other, fabsf(a->peak_d[k]));
    if (other > FH_AXES_MIXED * asked) {
        if (!a->tries) { again(a, now, "Mixed: only that motion"); return; }
        verdict(a, now, FH_AV_MIXED);
        return;
    }
    verdict(a, now, a->peak > tmax(s) ? FH_AV_ROUGH : FH_AV_OK);
}

void fh_axes_feed(fh_axes *a, uint64_t now, float yaw, float pitch, float roll, int hz) {
    if (!a->on || a->summary) return;
    if (!a->have) a->yaw_u = yaw;
    else {
        float dy = yaw - a->yaw_prev;
        while (dy > 180) dy -= 360;
        while (dy < -180) dy += 360;
        a->yaw_u += dy;
    }
    a->have = 1;
    a->yaw_prev = yaw;
    a->pitch = pitch;
    a->roll = roll;
    a->t_last = now;
    if (a->have_ref == -1) {
        a->ref[0] = a->yaw_u; a->ref[1] = pitch; a->ref[2] = roll;
        a->start[0] = a->yaw_u; a->start[1] = pitch; a->start[2] = roll;
        memcpy(a->onset, a->start, sizeof a->onset);
        a->have_ref = 1;
        if (a->step == FH_AX_ROUND_R) a->aim_yaw = a->yaw_u;
        if (a->step == FH_AX_ROUND_L) a->round_from = a->yaw_u;
    }
    if (a->phase == FH_AP_VERDICT) { if (now - a->t_phase >= FH_AXES_VERDICT_MS) next_step(a, now); return; }
    if (a->phase == FH_AP_STUCK) return;
    if (a->step == FH_AX_STILL) still(a, now, hz);
    else if (AXIS_OF[a->step] >= 0) {
        if (hz < FH_AXES_MIN_HZ && now - a->t_step >= FH_AXES_GONE_MS) { verdict(a, now, FH_AV_NOTRACK); return; }
        motion(a, now);
    }
}

static int buttons(const fh_axes *a, const char **b) {
    int n = 0;
    if (a->summary) { b[n++] = "Done"; b[n++] = "Wrong"; return n; }
    if (a->step >= FH_AX_AIM) b[n++] = "OK";
    else b[n++] = "Again";
    b[n++] = "Skip";
    return n;
}

static void aim_ok(fh_axes *a, uint64_t now) {
    const int s = a->step;
    if (s == FH_AX_AIM) {
        a->aim_yaw = a->yaw_u;
        a->mark_yaw = a->yaw_prev;
        a->st[s] = FH_AV_OK;
        snprintf(a->res[s], sizeof a->res[0], "set");
        logf_(a, "axes aim t=%llu yaw=%.1f", (unsigned long long)now * 1000ull, (double)a->yaw_u);
        next_step(a, now);
        return;
    }
    const float from = s == FH_AX_ROUND_R ? a->aim_yaw : a->round_from, g = a->yaw_u - from, sgn = s == FH_AX_ROUND_R ? 1.0f : -1.0f;
    const float t = (float)(now - a->t_round) / 1000.0f;
    if (g * sgn < FH_AXES_ROUND_DEG) {
        snprintf(a->res[s], sizeof a->res[0], "%+.0f", (double)g);
        snprintf(a->hint, sizeof a->hint, "Turn more: %.0f of 360. Face the mark, then OK", (double)fabsf(g));
        logf_(a, "axes %s more t=%llu gained=%.1f", FH_AXES_STEP_KEY[s], (unsigned long long)now * 1000ull, (double)g);
        a->st[s] = FH_AV_MORE;
        return;
    }
    const int k = s == FH_AX_ROUND_R ? 0 : 1;
    a->c[k] = g - 360 * sgn;
    a->T[k] = t;
    snprintf(a->res[s], sizeof a->res[0], "%+.1f", (double)a->c[k]);
    logf_(a, "axes %s ok t=%llu gained=%.1f in %.1f s", FH_AXES_STEP_KEY[s], (unsigned long long)now * 1000ull, (double)g, (double)t);
    if (k == 0) a->round_from = a->yaw_u;
    else {
        fh_axes_rounds(a->c[0], a->T[0], a->c[1], a->T[1], &a->drift, &a->scale);
        a->have_rounds = 1;
        logf_(a, "axes rounds drift=%+.3f scale=%+.4f", (double)a->drift, (double)a->scale);
    }
    a->st[s] = fabsf(a->drift) > FH_AXES_DRIFT || fabsf(a->scale) > FH_AXES_SCALE ? FH_AV_DRIFT : FH_AV_OK;
    if (k == 0) a->st[s] = FH_AV_OK;
    a->phase = FH_AP_VERDICT;
    a->t_phase = now;
    next_step(a, now);
}

int fh_axes_key(fh_axes *a, int key, uint64_t now) {
    if (!a->on) return 1;
    const char *b[3];
    const int n = buttons(a, b);
    if (key == TG_UI_BACK) {
        logf_(a, "axes left at %s%s", FH_AXES_STEP_KEY[a->step], a->saved ? "" : ", nothing written");
        a->on = 0;
        return 1;
    }
    if (key == TG_UI_LEFT || key == TG_UI_UP) { if (a->sel > 0) a->sel--; return 0; }
    if (key == TG_UI_RIGHT || key == TG_UI_DOWN) { if (a->sel < n - 1) a->sel++; return 0; }
    if (key != TG_UI_OK) return 0;
    const char *w = b[a->sel < n ? a->sel : n - 1];
    if (!strcmp(w, "Done") || !strcmp(w, "Wrong")) {
        a->wrong = !strcmp(w, "Wrong");
        logf_(a, "axes %s", a->wrong ? "wrong: the arrow or a figure moved the wrong way" : "done");
        return 2;
    }
    if (!strcmp(w, "Skip")) {
        a->st[a->step] = FH_AV_SKIP;
        snprintf(a->res[a->step], sizeof a->res[0], "skipped");
        logf_(a, "axes %s skipped", FH_AXES_STEP_KEY[a->step]);
        if (a->step == FH_AX_AIM) { a->st[FH_AX_ROUND_R] = a->st[FH_AX_ROUND_L] = FH_AV_SKIP; a->step = FH_AX_ROUND_L; }
        else if (a->step == FH_AX_ROUND_R) { a->st[FH_AX_ROUND_L] = FH_AV_SKIP; a->step = FH_AX_ROUND_L; }
        next_step(a, now);
        return 0;
    }
    if (!strcmp(w, "Again")) { a->tries = 0; again(a, now, "Again"); a->tries = 0; return 0; }
    if (!strcmp(w, "OK")) aim_ok(a, now);
    return 0;
}

void fh_axes_saved(fh_axes *a, int ok) {
    a->saved = ok;
    logf_(a, "axes %s", ok ? "saved" : "not saved: the file could not be written");
    if (ok) a->on = 0;
}

static int axis_verdict(const fh_axes *a, int s1, int s2) {
    const int v1 = a->st[s1], v2 = a->st[s2];
    if (v1 == FH_AV_REVERSED || v2 == FH_AV_REVERSED) return FH_AV_REVERSED;
    /* mixed after its repeat still moved the right way: the sign is known, the wearer's motion was not pure */
    const int ok1 = v1 == FH_AV_OK || v1 == FH_AV_ROUGH || v1 == FH_AV_MIXED, ok2 = v2 == FH_AV_OK || v2 == FH_AV_ROUGH || v2 == FH_AV_MIXED;
    if (ok1 && ok2) return v1 == FH_AV_ROUGH || v2 == FH_AV_ROUGH ? FH_AV_ROUGH : FH_AV_OK;
    return FH_AV_PENDING;
}

void fh_axes_view_of(const fh_axes *a, fh_axes_view *v) {
    memset(v, 0, sizeof *v);
    v->on = a->on;
    if (!a->on) return;
    v->cur = a->summary ? FH_AX_COUNT : a->step;
    v->phase = a->phase;
    v->summary = a->summary;
    v->saved = a->saved;
    for (int i = 0; i < FH_AX_COUNT; i++) { v->st[i] = a->st[i]; snprintf(v->res[i], sizeof v->res[i], "%s", a->res[i]); }
    v->axis[FH_AXIS_ROLL] = axis_verdict(a, FH_AX_TILT_R, FH_AX_TILT_L);
    v->axis[FH_AXIS_PITCH] = axis_verdict(a, FH_AX_UP, FH_AX_DOWN);
    v->axis[FH_AXIS_YAW] = axis_verdict(a, FH_AX_TURN_R, FH_AX_TURN_L);
    for (int x = 0; x < 3; x++) v->passed += v->axis[x] == FH_AV_OK || v->axis[x] == FH_AV_ROUGH;
    v->nbtn = buttons(a, v->btn);
    v->sel = a->sel < v->nbtn ? a->sel : v->nbtn - 1;
    snprintf(v->now, sizeof v->now, "%s", a->now);
    snprintf(v->hint, sizeof v->hint, "%s", a->hint);
    if (a->have_ref == 1) { v->d[0] = a->yaw_u - a->ref[0]; v->d[1] = a->pitch - a->ref[1]; v->d[2] = a->roll - a->ref[2]; }
    v->rest_drift = a->rest_drift; v->have_rest = a->have_rest;
    v->drift = a->drift; v->scale = a->scale; v->have_rounds = a->have_rounds;
    v->mark = a->st[FH_AX_AIM] == FH_AV_OK && !a->summary;
    v->mark_yaw = a->mark_yaw;
    const int s = a->step;
    if (a->summary) v->bar = 0;
    else if (a->phase == FH_AP_VERDICT || a->phase == FH_AP_PEAK) v->bar = 1;
    else if (s == FH_AX_STILL) v->bar = a->nw > 1 ? fminf(1, (float)(a->wt[a->nw - 1] - a->wt[0]) / FH_AXES_STILL_MS) : 0;
    else if (AXIS_OF[s] >= 0) v->bar = fminf(1, fmaxf(0, v->d[AXIS_OF[s]] * (float)SIGN_OF[s] / thr(s)));
    else if (s == FH_AX_ROUND_R || s == FH_AX_ROUND_L)
        v->bar = fminf(1, fabsf(a->yaw_u - (s == FH_AX_ROUND_R ? a->aim_yaw : a->round_from)) / 360);
}

static const char *word(int st) { return st == FH_AV_PENDING ? "open" : FH_AXES_VERDICT_KEY[st]; }

int fh_axes_file(const fh_axes *a, const char *made, long boot_s, char *out, int max) {
    fh_axes_view v;
    fh_axes_view_of(a, &v);
    int n = snprintf(out, (size_t)max, "made %s boot_s %ld\n", made, boot_s);
    if (a->have_rest)
        n += snprintf(out + n, (size_t)(max - n), "rate_hz %d rest_drift %+.3f rest_pp %.1f,%.1f,%.1f level_pitch %.1f level_roll %.1f\n", a->hz,
                      (double)a->rest_drift, (double)a->rest_pp[0], (double)a->rest_pp[1], (double)a->rest_pp[2], (double)a->level[0], (double)a->level[1]);
    else n += snprintf(out + n, (size_t)(max - n), "rest %s\n", word(a->st[FH_AX_STILL]));
    static const struct { const char *axis, *a, *b; int s1, s2, x; } L[3] = {
        { "roll", "right", "left", FH_AX_TILT_R, FH_AX_TILT_L, FH_AXIS_ROLL },
        { "pitch", "up", "down", FH_AX_UP, FH_AX_DOWN, FH_AXIS_PITCH },
        { "yaw", "right", "left", FH_AX_TURN_R, FH_AX_TURN_L, FH_AXIS_YAW } };
    for (int i = 0; i < 3 && n < max; i++) {
        char g1[16] = "-", g2[16] = "-";
        if (a->res[L[i].s1][0] == '+' || a->res[L[i].s1][0] == '-') snprintf(g1, sizeof g1, "%s", a->res[L[i].s1]);
        if (a->res[L[i].s2][0] == '+' || a->res[L[i].s2][0] == '-') snprintf(g2, sizeof g2, "%s", a->res[L[i].s2]);
        n += snprintf(out + n, (size_t)(max - n), "%s %s %s %s %s %s\n", L[i].axis, L[i].a, g1, L[i].b, g2, word(v.axis[L[i].x]));
    }
    if (a->have_rounds && n < max)
        n += snprintf(out + n, (size_t)(max - n), "round right %.1f in %.1f s  left %.1f in %.1f s  drift %+.2f scale %+.1f %s\n",
                      (double)(a->c[0] + 360), (double)a->T[0], (double)(a->c[1] - 360), (double)a->T[1], (double)a->drift,
                      (double)(a->scale * 100), fabsf(a->drift) <= FH_AXES_DRIFT && fabsf(a->scale) <= FH_AXES_SCALE ? "ok" : "fail");
    else if (n < max) n += snprintf(out + n, (size_t)(max - n), "round %s\n", word(a->st[FH_AX_ROUND_R]));
    if (n < max) n += snprintf(out + n, (size_t)(max - n), "arrow %s\n", a->wrong ? "wrong" : "ok");
    return n < max ? n : -1;
}

int fh_axes_drain(fh_axes *a, char (*lines)[256], int max) {
    const int n = a->nlog < max ? a->nlog : max;
    for (int i = 0; i < n; i++) memcpy(lines[i], a->log[i], sizeof a->log[0]);
    memmove(a->log, a->log + n, sizeof a->log[0] * (size_t)(a->nlog - n));
    a->nlog -= n;
    return n;
}
