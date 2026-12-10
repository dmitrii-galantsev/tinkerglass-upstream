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

int main(void) {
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
    CHECK(strstr(LOGS, "map fold_l act t=") && strstr(LOGS, "map fold_l base=") && strstr(LOGS, "verdict=sure"), "1: the log lines");
    CHECK(fh_amap_table(&M, text, sizeof text) > 0 && strstr(text, "points A2 fold_l"), "1: the table");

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
    CHECK(M.nsteps == FH_MS_COUNT && FH_MS_COUNT == 11, "the Sweep only in a log");

    printf(fails ? "fh_antmap_test: %d FAILED\n" : "fh_antmap_test: all passed\n", fails);
    return fails != 0;
}
