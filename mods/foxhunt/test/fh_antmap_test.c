// SPDX-License-Identifier: AGPL-3.0-or-later
/* Map antennas (app/fh_amap.c) against a model of the goggles: a truth of chain to place, 12 dB off a covered place's
 * chain, a little leak onto its neighbours, 0.7 dB of noise, 7 dB off a folding antenna when folded, the crossed nose
 * pair's levels 20 log10 tan(45 + roll) apart, and a wearer who follows the prompts with delays. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../app/fh_antmap.h"
#include "../app/fh_plog.h"
#include "tg_ui.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { NOSE_A = 5, NOSE_B = 6, ELSE = 7 };      /* places beyond the five groups: the two nose elements, elsewhere */
typedef struct {
    int at[4];                  /* each chain's place: FH_SPOT_FOLD_L..BROW_R, NOSE_A, NOSE_B, ELSE */
    float leak[8][8];           /* dB off a chain at [place] when [covered] is covered (12 on itself) */
    int circular, roll_rev, skip[FH_MS_COUNT], jerk_step, gone_step, unclear_step;
    float floor_db;
} world;

static uint32_t rng = 7;
static float noise(void) {
    float s = 0;
    for (int i = 0; i < 12; i++) { rng = rng * 1664525u + 1013904223u; s += (rng >> 8) * (1.0f / 16777216.0f); }
    return (s - 6) * 0.7f;
}


static void default_leak(world *w) {
    memset(w->leak, 0, sizeof w->leak);
    for (int c = 0; c < 8; c++) w->leak[c][c] = 12;
    w->leak[FH_SPOT_BROW_L][FH_SPOT_FOLD_L] = w->leak[FH_SPOT_FOLD_L][FH_SPOT_BROW_L] = 2;
    w->leak[FH_SPOT_BROW_R][FH_SPOT_FOLD_R] = w->leak[FH_SPOT_FOLD_R][FH_SPOT_BROW_R] = 2;
    for (int b = FH_SPOT_BROW_L; b <= FH_SPOT_BROW_R; b++) { w->leak[NOSE_A][b] = w->leak[NOSE_B][b] = 2; }
    w->leak[NOSE_A][NOSE_B] = w->leak[NOSE_B][NOSE_A] = 12;     /* one cover takes both crossed elements */
}

typedef struct { int covered, folded; float roll, yaw; int gone; } wearer;

static void levels(const world *w, const wearer *p, float L[4]) {
    static const float OFF[4] = { -48, -51, -46, -53 };
    for (int k = 0; k < 4; k++) {
        float v = OFF[k] + noise();
        const int at = w->at[k];
        if (p->covered >= 0) v -= w->leak[p->covered][at];
        if (p->folded && (at == FH_SPOT_FOLD_L || at == FH_SPOT_FOLD_R)) v -= 7;
        if (!w->circular && (at == NOSE_A || at == NOSE_B)) {
            const float law = 20 * log10f(tanf((45 + p->roll) * (float)M_PI / 180));
            v += at == NOSE_A ? law / 2 : -law / 2;
        }
        L[k] = v;
    }
}

static int cover_place(int step, const world *w) {
    switch (step) {
    case FH_MS_FOLD_L: return FH_SPOT_FOLD_L;
    case FH_MS_FOLD_R: return FH_SPOT_FOLD_R;
    case FH_MS_BROW_L: return FH_SPOT_BROW_L;
    case FH_MS_BROW_R: return FH_SPOT_BROW_R;
    case FH_MS_NOSE: return NOSE_A;
    default: (void)w; return -1;
    }
}

static fh_amap M;
static char LOGS[64 * 1024];

static void drain(void) {
    char l[8][320];
    int mk[8], n;
    while ((n = fh_amap_drain(&M, l, mk, 8)) > 0) for (int i = 0; i < n; i++) { strncat(LOGS, l[i], sizeof LOGS - strlen(LOGS) - 2); strcat(LOGS, "\n"); }
}

/* runs the whole map; returns at the summary or after max_s */
static void run(world *w, int src, double max_s) {
    wearer p = { -1, 0, 0, 0, 0 };
    LOGS[0] = 0;
    uint64_t t = 1000;
    fh_amap_start(&M, src, t);
    fh_amap_key(&M, TG_UI_OK, t);
    int last_step = -1, last_phase = -1, jerked = 0, gone_done = 0, step_tries = 0;
    double t_act = 0, t_release = 0;
    for (double s = 0; s < max_s && !M.summary && M.on; s += 0.1) {
        t += 100;
        if (M.step != last_step) { last_step = M.step; step_tries = 0; }
        if (M.phase != last_phase) {
            if (M.phase == FH_MP_ACT) { t_act = s; if (M.step < FH_MS_COUNT && w->skip[M.step]) { M.sel = (M.step == FH_MS_FOLD_DOWN || M.step == FH_MS_UNFOLD) ? 2 : 1; fh_amap_key(&M, TG_UI_OK, t); continue; } }
            if (M.phase == FH_MP_BASE && M.step < FH_MS_COUNT && w->skip[M.step]) { M.sel = (M.step == FH_MS_FOLD_DOWN || M.step == FH_MS_UNFOLD) ? 2 : 1; fh_amap_key(&M, TG_UI_OK, t); continue; }
            if (M.phase == FH_MP_RELEASE || M.phase == FH_MP_VERDICT) t_release = s;
            if (M.phase == FH_MP_BASE) step_tries++;
            last_phase = M.phase;
        }
        const int step = M.step, ph = M.phase;
        /* the wearer: a second after the prompt he acts, and lets go half a second after the bar is full */
        p.covered = -1;
        const int c = cover_place(step, w);
        if (c >= 0 && ((ph == FH_MP_ACT && s - t_act > 1.0) || ph == FH_MP_HOLD || (ph == FH_MP_RELEASE && s - t_release < 0.5))) {
            p.covered = c;
            if (step == w->unclear_step) p.covered = 100;
        }
        if (step == FH_MS_FOLD_DOWN && ph == FH_MP_ACT && s - t_act > 1.0) { p.folded = 1; if (s - t_act > 1.5) { M.sel = 0; fh_amap_key(&M, TG_UI_OK, t); } }
        if (step == FH_MS_UNFOLD && ph == FH_MP_ACT && s - t_act > 1.0) { p.folded = 0; if (s - t_act > 1.5) { M.sel = 0; fh_amap_key(&M, TG_UI_OK, t); } }
        const int tilt = step == FH_MS_TILT_L ? -1 : step == FH_MS_TILT_R ? 1 : 0;
        float want = 0;
        if (tilt && ((ph == FH_MP_ACT && s - t_act > 1.0) || ph == FH_MP_HOLD || (ph == FH_MP_RELEASE && s - t_release < 0.5))) want = 27.0f * tilt;
        p.roll += (want - p.roll) * 0.5f;
        p.yaw = 0;
        if (step == w->jerk_step && ph == FH_MP_HOLD && !jerked) { p.yaw = 10; jerked = 1; }
        int ok = 1;
        if (step == w->gone_step && ph == FH_MP_ACT && !gone_done) { if (s - t_act < 3) ok = 0; else gone_done = 1; }
        fh_amap_in in = { { 0 }, ok, p.yaw, 0, w->roll_rev ? -p.roll : p.roll, w->floor_db, 1, 0, 0, 0 };
        if (step == w->unclear_step && p.covered == 100) {
            /* the hand over the place and a neighbour alike */
            p.covered = c;
            levels(w, &p, in.L);
            for (int k = 0; k < 4; k++) if (w->at[k] == NOSE_A) in.L[k] -= 11;
        } else levels(w, &p, in.L);
        fh_amap_feed(&M, t, &in);
        drain();
    }
    (void)step_tries;
    drain();
}

static void init(world *w, int a0, int a1, int a2, int a3) {
    memset(w, 0, sizeof *w);
    w->at[0] = a0; w->at[1] = a1; w->at[2] = a2; w->at[3] = a3;
    w->floor_db = -95;
    w->jerk_step = w->gone_step = w->unclear_step = -1;
    default_leak(w);
}

static void want_place(const char *what, const int place[FH_SPOT_N], const int want[FH_SPOT_N]) {
    for (int i = 0; i < FH_SPOT_N; i++) {
        const int nose = i >= FH_SPOT_NOSE;
        const int ok = nose ? ((place[4] == want[4] && place[5] == want[5]) || (place[4] == want[5] && place[5] == want[4])) : place[i] == want[i];
        CHECK(ok, "%s: place %d has chain %d, want %d (%d %d %d %d %d %d)", what, i, place[i], want[i], place[0], place[1], place[2],
              place[3], place[4], place[5]);
        if (nose) break;
    }
    for (int i = 0; i < FH_SPOT_N - 1; i++) if (i < FH_SPOT_NOSE) continue;
}

static void clear_base(fh_amap_in *in, int src, int step) {
    fh_amap_start(&M, src, 0);
    fh_amap_key(&M, TG_UI_OK, 0);
    in->yaw = 0;
    in->strong = 1;
    in->clip = 0;
    for (int i = 1; i <= 25; i++) fh_amap_feed(&M, i * 100, in);
    CHECK(M.step == FH_MS_FOLD_L, "Still must supply the hands-off reference");
    while (M.step < step) { M.sel = 1; fh_amap_key(&M, TG_UI_OK, 2500); }
}

static void outdoor(void) {
    fh_amap_view v;
    fh_amap_in in = { { 14.3f, 25, 23.8f, 10.4f }, 1, 0, 0, 0, -90, 1, 0, 0, 0 };
    fh_amap_start(&M, FH_AMAP_SRC_PHASE, 0);
    fh_amap_key(&M, TG_UI_OK, 0);
    for (int i = 1; i <= 15; i++) fh_amap_feed(&M, i * 100, &in);
    CHECK(M.phase == FH_MP_VERDICT && M.rec[FH_MS_STILL].st == FH_MV_OK, "outdoor: Still in the quiet part of mark 17");
    fh_amap_start(&M, FH_AMAP_SRC_PHASE, 0);
    fh_amap_key(&M, TG_UI_OK, 0);
    M.sel = 1;
    fh_amap_key(&M, TG_UI_OK, 0);
    for (int i = 1; i <= 25; i++) fh_amap_feed(&M, i * 100, &in);
    fh_amap_view_of(&M, &v);
    CHECK(v.phase == FH_MP_BASE && !strcmp(v.btn[0], "Redo"), "skipping Still must not turn a covered spot into the reference");
    fh_amap_key(&M, TG_UI_OK, 2500);
    CHECK(M.step == FH_MS_STILL, "Redo returns to Still");

    static const float covered_base[][4] = { { 14.4f, 24.9f, 2.9f, 16.5f }, { 17.1f, 24.6f, 1.7f, 15.3f } };
    const fh_amap_in clear = in;
    for (int j = 0; j < 2; j++) {
        in = clear;
        clear_base(&in, FH_AMAP_SRC_PHASE, FH_MS_FOLD_L);
        memcpy(in.L, covered_base[j], sizeof in.L);
        for (int i = 26; i <= 55; i++) fh_amap_feed(&M, i * 100, &in);
        fh_amap_view_of(&M, &v);
        CHECK(M.phase == FH_MP_BASE && strstr(v.now, "Hands off"), "already covered at base %d", j);
        for (int i = 56; i <= 70; i++) fh_amap_feed(&M, i * 100, &clear);
        CHECK(M.phase == FH_MP_ACT, "clear again %d", j);
        in.yaw = 12;
        for (int i = 71; i <= 78; i++) fh_amap_feed(&M, i * 100, &in);
        CHECK(M.phase == FH_MP_ACT && !M.tries, "reaction must not trigger or restart %d", j);
        for (int i = 79; i <= 103; i++) fh_amap_feed(&M, i * 100, &in);
        CHECK(M.phase == FH_MP_BASE && M.tries, "sustained movement must restart %d", j);
    }

    static const struct { int step, hit; float base[4], drop[4]; } runs[] = {
        { FH_MS_FOLD_L, 4, { 14.4f, 25.4f, 22.7f, 12 }, { 2.7f, -0.4f, 21.8f, -4.2f } },
        { FH_MS_FOLD_L, 4, { 12.8f, 25.8f, 23.6f, 12.4f }, { -3.9f, 1.4f, 22.8f, -3.2f } },
        { FH_MS_FOLD_R, 8, { -56.1f, -47.8f, -50, -57.7f }, { 4.5f, -1.5f, 3, 21.6f } },
        { FH_MS_FOLD_R, 8, { -62.3f, -46.4f, -50.1f, -59 }, { 1.9f, 1.7f, 0.8f, 8.6f } },
        { FH_MS_FOLD_L, 4, { -64.3f, -47.6f, -51.1f, -68.6f }, { -3, -0.6f, 13.5f, -0.7f } },
        { FH_MS_NOSE, 3, { -58.8f, -47.7f, -47.5f, -65.6f }, { 10.1f, 17.3f, 4.1f, -3.4f } },
        { FH_MS_FOLD_R, 0, { -56.5f, -47.6f, -51.1f, -61.3f }, { 3.1f, 0.5f, 0.2f, -2.8f } },
        { FH_MS_FOLD_L, 0, { 14.4f, 24.9f, 2.9f, 16.5f }, { 2.1f, -0.1f, 1.6f, 1.1f } },
        { FH_MS_FOLD_L, 0, { 17.1f, 24.6f, 1.7f, 15.3f }, { 1.4f, 0, -20.8f, 1.4f } },
        { FH_MS_NOSE, 0, { -52, -46, -50, -60 }, { 12, 12, 12, 12 } },
    };
    for (unsigned j = 0; j < sizeof runs / sizeof *runs; j++) for (int shift = 0; shift <= 10; shift += 10) {
        memcpy(in.L, runs[j].base, sizeof in.L);
        clear_base(&in, runs[j].base[0] > 0 ? FH_AMAP_SRC_PHASE : FH_AMAP_SRC_LOG, runs[j].step);
        fh_amap_view_of(&M, &v);
        CHECK(strstr(v.now, "Hands off"), "outdoor %u: don't cover during base: %s", j, v.now);
        for (int i = 1; i <= 160 && M.phase != FH_MP_VERDICT && !M.tries; i++) {
            const int cover = M.phase == FH_MP_ACT || M.phase == FH_MP_HOLD;
            for (int k = 0; k < 4; k++) in.L[k] = runs[j].base[k] + (cover ? shift - runs[j].drop[k] : 0);
            in.yaw = cover && !shift ? 5 : 0;
            fh_amap_feed(&M, 2500 + i * 100, &in);
            fh_amap_view_of(&M, &v);
            if (M.phase == FH_MP_RELEASE) CHECK(strstr(v.now, "Let go"), "outdoor %u: release prompt", j);
            if (!runs[j].hit) CHECK(M.phase != FH_MP_HOLD, "outdoor %u: spurious trigger", j);
        }
        CHECK(M.phase == FH_MP_VERDICT && M.rec[M.step].chains == runs[j].hit, "outdoor %u shift %d phase %d hit %d", j, shift, M.phase, M.rec[M.step].chains);
    }
    for (int bad = 0; bad < 4; bad++) {
        memcpy(in.L, runs[0].base, sizeof in.L);
        clear_base(&in, FH_AMAP_SRC_PHASE, FH_MS_FOLD_L);
        in.strong = bad != 0;
        for (int i = 1; i <= 130 && M.phase != FH_MP_VERDICT && !M.tries; i++) {
            memcpy(in.L, runs[0].base, sizeof in.L);
            in.clip = bad == 1 && M.phase == FH_MP_HOLD;
            if (M.phase != FH_MP_BASE) in.L[bad == 2 && M.phase == FH_MP_HOLD ? 1 : 2] -= 20;
            if (M.phase == FH_MP_RELEASE && bad != 3) in.L[2] += 20;
            fh_amap_feed(&M, 2500 + i * 100, &in);
        }
        CHECK(!M.rec[M.step].chains && (bad ? M.tries : M.phase == FH_MP_BASE), "bad %d: weak, clipped, changed chain or never released", bad);
    }
}

static void release(void) {
    const fh_amap_in hold = { .L = {-47.9f, -44, -47, -66}, .ok = 1, .yaw = -4, .pitch = -5, .roll = 2 };
    const fh_amap_in back = { .L = {-54.7f, -47, -54.8f, -51.2f}, .ok = 1 };
    for (int j = 0; j < 4; j++) {
        fh_amap_in base = { .L = {-46, -42, -42.7f, -49.1f}, .ok = 1, .floor_db = -95 };
        clear_base(&base, FH_AMAP_SRC_LOG, j < 2 ? FH_MS_FOLD_R : FH_MS_NOSE);
        for (int i = 26; i < 160 && !M.tries && M.phase != FH_MP_VERDICT; i++) {
            fh_amap_in in = base;
            if (M.phase == FH_MP_ACT || M.phase == FH_MP_HOLD) {
                in = hold;
                if (j >= 2) in.L[1] -= 12;
            } else if (M.phase == FH_MP_RELEASE) {
                in = back;
                if (j == 1) for (int k = 0; k < 4; k++) in.L[k] = base.L[k] - 4.1f;
                if (j == 2) in.L[1] = base.L[1] + 4;
            }
            fh_amap_feed(&M, i * 100, &in);
        }
        const fh_amap_rec *r = &M.rec[M.step];
        if (!j) CHECK(fabsf(r->drop[3] - 16.9f) < .01f && fabsf(r->rel[3] - r->base[3] + 2.1f) < .01f,
                      "run 4 right cover: drop %.1f, release %.1f", r->drop[3], r->rel[3] - r->base[3]);
        if (j % 2) CHECK(M.tries && !r->chains, "release %d: every hit must return", j);
        else CHECK(r->st == FH_MV_SURE && r->chains == (j ? 10 : 8), "release %d: unrelated fades must not veto a cover", j);
    }
}

static void indoor(void) {
    fh_amap_view v;
    fh_amap_in in = { .L = {-46, -47, -47, -46}, .ok = 1, .floor_db = -95 };
    clear_base(&in, FH_AMAP_SRC_LOG, FH_MS_FOLD_L);
    const float drops[][4] = {
        [FH_MS_FOLD_L] = {0.5f, -1.8f, 15, 0.2f}, [FH_MS_FOLD_R] = {1.4f, -1.5f, -2, 15.5f},
        [FH_MS_NOSE] = {20.5f, 16.6f, 3, -1.5f}, [FH_MS_FOLD_DOWN] = {0.6f, -0.5f, 0.2f, -2.8f},
        [FH_MS_UNFOLD] = {3.6f, -0.9f, 1.2f, -2.9f}
    };
    for (int i = 26; i < 600 && !M.summary; i++) {
        if (M.step == FH_MS_BROW_L || M.step == FH_MS_BROW_R || M.step >= FH_MS_TILT_L) {
            M.sel = 1;
            fh_amap_key(&M, TG_UI_OK, i * 100);
            continue;
        }
        if (M.step >= FH_MS_FOLD_DOWN && M.phase == FH_MP_ACT) {
            CHECK(M.sel == 0, "fold step %d should default to Done", M.step);
            fh_amap_key(&M, TG_UI_OK, i * 100);
        }
        fh_amap_in sample = in;
        if (M.phase == FH_MP_ACT || M.phase == FH_MP_HOLD)
            for (int k = 0; k < 4; k++) sample.L[k] -= drops[M.step][k];
        if (M.phase == FH_MP_HOLD && M.step == FH_MS_FOLD_L && M.nbuf == 6) sample.L[1] -= 25;
        if (M.phase == FH_MP_HOLD && M.step == FH_MS_FOLD_R && M.nbuf == 3) sample.pitch = -7.3f;
        fh_amap_feed(&M, i * 100, &sample);
        fh_amap_view_of(&M, &v);
        if (M.step == FH_MS_FOLD_L && M.phase == FH_MP_ACT && M.trig_n == 1) CHECK(!v.hit, "a flash is not a hit");
        if (M.step == FH_MS_FOLD_L && M.phase == FH_MP_HOLD && M.nbuf == 7) CHECK(v.hit == 4, "hold must stay on A2");
    }
    char text[4096];
    CHECK(M.summary && v.placed == 4 && v.place[0] == 2 && v.place[1] == 3 && v.place[4] == 0 && v.place[5] == 1,
          "indoor summary: %s", M.hint);
    CHECK(fh_amap_file(&M, "x", 5695, 20, text, sizeof text) > 0 && strstr(text, "spot Fold_L -8.5 5 2 guess sure"), "preserve direct cover");
    CHECK(M.score[2][FH_SPOT_BROW_L] == 0 && M.score[2][FH_SPOT_NOSE] == 0, "no evidence from an inconclusive fold");

    clear_base(&in, FH_AMAP_SRC_LOG, FH_MS_FOLD_L);
    for (int i = 26; i <= 40; i++) {
        fh_amap_in sample = in;
        sample.L[2] += (i % 3 - 1) * 1.4f;
        fh_amap_feed(&M, i * 100, &sample);
    }
    in.L[2] -= 5.4f;
    in.yaw = 1.6f;
    for (int i = 41; i <= 60; i++) fh_amap_feed(&M, i * 100, &in);
    CHECK(M.phase == FH_MP_ACT, "a motion-sized fade must not trigger");
    in.L[2] += 5.4f;
    clear_base(&in, FH_AMAP_SRC_LOG, FH_MS_FOLD_L);
    for (int i = 26; i <= 100; i++) {
        fh_amap_in sample = in;
        if (i % 2) sample.L[2] -= 9;
        fh_amap_feed(&M, i * 100, &sample);
    }
    fh_amap_view_of(&M, &v);
    CHECK(M.phase == FH_MP_BASE && strstr(v.hint, "Levels vary"), "warn about unstable levels: %s", v.hint);

    clear_base(&in, FH_AMAP_SRC_LOG, FH_MS_FOLD_L);
    for (int i = 26; i <= 40; i++) {
        fh_amap_in sample = in;
        if (i == 33) sample.L[3] -= 9.3f;
        fh_amap_feed(&M, i * 100, &sample);
    }
    CHECK(M.phase == FH_MP_ACT, "one bad reading must not stall Wait");
    for (int i = 41; i <= 60; i++) {
        fh_amap_in sample = in;
        sample.yaw = 6;
        sample.L[2] -= 7;
        fh_amap_feed(&M, i * 100, &sample);
    }
    CHECK(M.phase == FH_MP_ACT, "weak hit too far from the reference attitude");
    for (int i = 61; i <= 120 && !M.tries && M.phase != FH_MP_VERDICT; i++) {
        fh_amap_in sample = in;
        if (M.phase == FH_MP_ACT || (M.phase == FH_MP_HOLD && M.nbuf % 3)) sample.L[2] -= 15;
        fh_amap_feed(&M, i * 100, &sample);
    }
    CHECK(M.tries && !M.rec[M.step].chains, "median alone cannot confirm an intermittent cover");
}

int main(void) {
    release();
    indoor();
    outdoor();
    world w;
    fh_amap_view v;
    /* 1: the hypothesis of iq4-results: 0 and 1 the crossed pair, 2 and 3 the folding pair */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    run(&w, FH_AMAP_SRC_LOG, 300);
    fh_amap_view_of(&M, &v);
    CHECK(M.summary && v.placed == 4, "1: summary, %d placed: %s / %s", v.placed, M.now, M.hint);
    { const int want[6] = { 2, 3, -1, -1, 0, 1 }; want_place("1", v.place, want); }
    for (int i = 0; i < FH_SPOT_N; i++) if (v.place[i] >= 0) CHECK(v.conf[i] == FH_MV_SURE, "1: place %d %s", i, v.conf[i] == FH_MV_LIKELY ? "likely" : "?");
    CHECK(M.rec[FH_MS_TILT_R].st == FH_MV_SURE && M.rec[FH_MS_TILT_R].chains == 3, "1: the tilts name the crossed pair (%d, %x)", M.rec[FH_MS_TILT_R].st, M.rec[FH_MS_TILT_R].chains);
    CHECK(v.nbtn == 2 && !strcmp(v.btn[0], "Save"), "1: Save offered");
    printf("1: %s. %s\n", M.now, M.hint);
    char text[4096];
    CHECK(fh_amap_file(&M, "2026-12-10T23:41:07", 5695, 10, text, sizeof text) > 0, "1: the file");
    fh_ant_spot s[FH_SPOTS];
    const int ns = fh_plog_spots(text, s, FH_SPOTS);
    CHECK(ns == 6 && s[0].chain == 2 && s[1].chain == 3 && s[2].chain == -1 && ((s[4].chain == 0 && s[5].chain == 1) || (s[4].chain == 1 && s[5].chain == 0)),
          "1: the file reads back to the same map:\n%s", text);
    CHECK(strstr(text, "source log\nmade 2026-12-10T23:41:07 mhz 5695 width 10\nspot Fold_L -8.5 5 2 guess sure\n") && strstr(text, "step tilt_l roll"),
          "1: the file's form:\n%s", text);
    CHECK(strstr(LOGS, "map fold_l cover t=") && strstr(LOGS, "map fold_l release t=") && strstr(LOGS, "map fold_l base=") && strstr(LOGS, "verdict=sure"), "1: the log lines");
    CHECK(fh_amap_table(&M, text, sizeof text) > 0 && strstr(text, "points A2 fold_l"), "1: the table");

    w.skip[FH_MS_NOSE] = 1;
    run(&w, FH_AMAP_SRC_LOG, 300);
    CHECK(M.rec[FH_MS_TILT_R].st == FH_MV_SURE && M.place[FH_SPOT_NOSE] == -1 && M.place[FH_SPOT_NOSE2] == -1,
          "a roll response alone must not fill a skipped spot");

    /* 2: other truths come out as they are */
    struct { const char *what; int at[4]; int want[6]; int placed; } T[] = {
        { "brow pair", { FH_SPOT_BROW_L, FH_SPOT_BROW_R, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R }, { 2, 3, 0, 1, -1, -1 }, 4 },
        { "nose as 1 and 3", { FH_SPOT_FOLD_L, NOSE_A, FH_SPOT_FOLD_R, NOSE_B }, { 0, 2, -1, -1, 1, 3 }, 4 },
        { "one nose element not ours", { NOSE_A, FH_SPOT_BROW_R, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R }, { 2, 3, -1, 1, 0, -1 }, 4 },
    };
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++) {
        init(&w, T[i].at[0], T[i].at[1], T[i].at[2], T[i].at[3]);
        run(&w, FH_AMAP_SRC_LOG, 300);
        fh_amap_view_of(&M, &v);
        CHECK(M.summary && v.placed == T[i].placed, "2 %s: %d placed (%s)", T[i].what, v.placed, M.hint);
        want_place(T[i].what, v.place, T[i].want);
        printf("2 %s: %s. %s\n", T[i].what, M.now, M.hint);
    }

    /* 3: a hand on the fold dims the brow's chain as much: the fold step says it does not fold */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_BROW_L, FH_SPOT_FOLD_R);
    w.leak[FH_SPOT_FOLD_L][FH_SPOT_BROW_L] = 9;
    run(&w, FH_AMAP_SRC_LOG, 300);
    fh_amap_view_of(&M, &v);
    { const int want[6] = { -1, 3, 2, -1, 0, 1 }; want_place("3", v.place, want); }
    CHECK(M.rec[FH_MS_FOLD_L].chains == 4 && strstr(v.hint, "Fold L: not placed."), "3: lost placement: %s", v.hint);
    printf("3: %s. %s\n", M.now, M.hint);

    /* 4: nobody reacts to Brow L (none: not ours), Brow R skipped (open) */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    w.skip[FH_MS_BROW_R] = 1;
    run(&w, FH_AMAP_SRC_LOG, 300);
    CHECK(M.rec[FH_MS_BROW_L].st == FH_MV_NONE && M.rec[FH_MS_BROW_R].st == FH_MV_SKIP, "4: brow verdicts %d %d", M.rec[FH_MS_BROW_L].st, M.rec[FH_MS_BROW_R].st);
    CHECK(strstr(M.hint, "Brow L: not ours.") && strstr(M.hint, "Brow R: open."), "4: %s", M.hint);
    fh_amap_file(&M, "x", 5695, 10, text, sizeof text);
    CHECK(strstr(text, "spot Brow_L -3 3.8 - guess none\nspot Brow_R 3 3.8 - guess open\n"), "4: the file says so:\n%s", text);

    /* 5: two chains fall alike on Fold L: unclear, once again, then the chain stays in the tray */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    w.unclear_step = FH_MS_FOLD_L;
    run(&w, FH_AMAP_SRC_LOG, 300);
    fh_amap_view_of(&M, &v);
    CHECK(M.rec[FH_MS_FOLD_L].st == FH_MV_UNCLEAR && strstr(LOGS, "map fold_l again: Only that spot"), "5: unclear after one repeat (%d)", M.rec[FH_MS_FOLD_L].st);
    CHECK(v.placed == 3 && !strcmp(M.now, "3 of 4 placed"), "5: %s", M.now);

    /* 6: the head moves in a hold: Keep still, the step again, the repeat's verdict */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    w.jerk_step = FH_MS_FOLD_R;
    run(&w, FH_AMAP_SRC_LOG, 300);
    CHECK(strstr(LOGS, "map fold_r again: Keep still") && M.rec[FH_MS_FOLD_R].st == FH_MV_SURE, "6: %d", M.rec[FH_MS_FOLD_R].st);

    /* 7: levels gone for 3 s in a step: it waits, then goes on; a chain only 6 dB over the floor: Go closer, no verdicts */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    w.gone_step = FH_MS_BROW_L;
    run(&w, FH_AMAP_SRC_LOG, 300);
    fh_amap_view_of(&M, &v);
    CHECK(M.summary && M.rec[FH_MS_BROW_L].st == FH_MV_NONE && v.placed == 4, "7: went on after the gap (%d)", M.rec[FH_MS_BROW_L].st);
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    w.floor_db = -59;
    run(&w, FH_AMAP_SRC_LOG, 20);
    CHECK(M.step == FH_MS_STILL && !strcmp(M.now, "Go closer") && M.rec[FH_MS_FOLD_L].st == FH_MV_PENDING, "7: %s at step %d", M.now, M.step);

    /* 8: a circular transmitter antenna: the tilts say nothing, the map from covers and folding is the same */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    w.circular = 1;
    run(&w, FH_AMAP_SRC_LOG, 300);
    fh_amap_view_of(&M, &v);
    CHECK(M.rec[FH_MS_TILT_R].st == FH_MV_UNCLEAR && M.rec[FH_MS_TILT_L].st == FH_MV_UNCLEAR, "8: tilts unclear (%d %d)", M.rec[FH_MS_TILT_L].st, M.rec[FH_MS_TILT_R].st);
    { const int want[6] = { 2, 3, -1, -1, 0, 1 }; want_place("8", v.place, want); }

    /* 8b: a tracker whose roll reads the other way: the tilts still trigger and name the same pair */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    w.roll_rev = 1;
    run(&w, FH_AMAP_SRC_LOG, 300);
    CHECK(M.rec[FH_MS_TILT_R].st == FH_MV_SURE && M.rec[FH_MS_TILT_R].chains == 3 && M.rec[FH_MS_TILT_L].roll > 20 && M.rec[FH_MS_TILT_R].roll < -20,
          "8b: reversed roll (%d, %x, %.0f, %.0f)", M.rec[FH_MS_TILT_R].st, M.rec[FH_MS_TILT_R].chains, M.rec[FH_MS_TILT_L].roll, M.rec[FH_MS_TILT_R].roll);

    /* 9: everything skipped: nothing placed, no Save; Back in the middle leaves with the log lines there */
    init(&w, NOSE_A, NOSE_B, FH_SPOT_FOLD_L, FH_SPOT_FOLD_R);
    for (int i = 0; i < FH_MS_COUNT; i++) w.skip[i] = 1;
    run(&w, FH_AMAP_SRC_LOG, 60);
    fh_amap_view_of(&M, &v);
    CHECK(M.summary && v.placed == 0 && v.nbtn == 1 && !strcmp(v.btn[0], "Redo") && fh_amap_key(&M, TG_UI_OK, 1) == 0, "9: nothing to save (%d buttons)", v.nbtn);
    CHECK(M.on && M.step == FH_MS_STILL, "9: Redo starts again");
    CHECK(fh_amap_key(&M, TG_UI_BACK, 2) == 1 && !M.on, "9: Back leaves");
    drain();
    CHECK(strstr(LOGS, "map left at still, nothing saved"), "9: logged");
    fh_amap_start(&M, FH_AMAP_SRC_PHASE, 0);
    fh_amap_key(&M, TG_UI_OK, 0);
    CHECK(M.nsteps == FH_MS_COUNT && FH_MS_COUNT == 11, "the Sweep only in a log");

    printf(fails ? "fh_antmap_test: %d FAILED\n" : "fh_antmap_test: all passed\n", fails);
    return fails != 0;
}
