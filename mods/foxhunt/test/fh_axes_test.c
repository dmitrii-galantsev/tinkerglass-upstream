// SPDX-License-Identifier: AGPL-3.0-or-later
/* Axes check (app/fh_axes.c): on recorded attitude when the research tree is there (FH_AXES_CSV, else
 * ~/git/ai/foxhunt-research/hw/sessions: the outdoor nods and Quick turns, the still boot, the fan boots), and against a
 * scripted wearer whose tracker may have an axis reversed, drift, or be missing. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../app/fh_axes.h"
#include "tg_ui.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static fh_axes A;
static char LOGS[32768];
static void drain(void) {
    char l[8][256];
    int n;
    while ((n = fh_axes_drain(&A, l, 8)) > 0) for (int i = 0; i < n; i++) { strncat(LOGS, l[i], sizeof LOGS - strlen(LOGS) - 2); strcat(LOGS, "\n"); }
}

/* ---- recorded sessions ---- */
typedef struct { double t; float y, p, r; } smp;
static smp *S;
static int NS;

static int load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    int cap = 0;
    NS = 0;
    if (!fgets(line, sizeof line, f)) { fclose(f); return 0; }
    while (fgets(line, sizeof line, f)) {
        long long t_us, seq, hub, mcu;
        double w, x, y, z;
        if (sscanf(line, "%lld,%lld,%lld,%lld,%lf,%lf,%lf,%lf", &t_us, &seq, &hub, &mcu, &w, &x, &y, &z) != 8) continue;
        if (NS == cap) { cap = cap ? cap * 2 : 65536; S = realloc(S, sizeof *S * (size_t)cap); }
        smp *s = &S[NS++];
        s->t = hub / 1e6;
        s->y = (float)(atan2(2 * (w * z + x * y), 1 - 2 * (y * y + z * z)) * 180 / M_PI);
        const double sp = 2 * (w * y - z * x);
        s->p = (float)(asin(sp < -1 ? -1 : sp > 1 ? 1 : sp) * 180 / M_PI);
        s->r = (float)(atan2(2 * (w * x + y * z), 1 - 2 * (x * x + y * y)) * 180 / M_PI);
    }
    fclose(f);
    return NS;
}

static int at(double t) { int i = 0; while (i < NS - 1 && S[i].t < t) i++; return i; }

/* feeds [a, b] s of the session into a run started at `step`; returns the index after */
static int feed(int step, double a, double b) {
    int i = at(a);
    LOGS[0] = 0;
    fh_axes_start_at(&A, step, (uint64_t)(S[i].t * 1000));
    for (; i < NS && S[i].t <= b; i++) fh_axes_feed(&A, (uint64_t)(S[i].t * 1000), S[i].y, S[i].p, S[i].r, 100);
    drain();
    return i;
}

static float centre(double a, double len) {
    float lo = 1e9f, hi = -1e9f, u = 0, prev = 0;
    int first = 1;
    for (int i = 0; i < NS; i++) {
        if (first) { u = S[i].y; first = 0; }
        else { float d = S[i].y - prev; while (d > 180) d -= 360; while (d < -180) d += 360; u += d; }
        prev = S[i].y;
        if (S[i].t >= a && S[i].t < a + len) { lo = fminf(lo, u); hi = fmaxf(hi, u); }
    }
    return (lo + hi) / 2;
}

static void recorded(const char *root) {
    char p[512];
    snprintf(p, sizeof p, "%s/outdoor-20261210/fhpull-out/csv/20261210-042439-3306-IMU.csv", root);
    if (!load(p)) { printf("skip: no recorded sessions under %s\n", root); return; }
    const double seg[3][2] = { { 88, 96 }, { 120, 126 }, { 295, 301 } };
    double seg_from[3];
    for (int k = 0; k < 3; k++) {
        /* from the head's highest point in the window (the nod down before each aim begins there) */
        double top = seg[k][0];
        float hi = -1e9f;
        for (int i = at(seg[k][0]); i < NS && S[i].t <= seg[k][1]; i++) if (S[i].p > hi) { hi = S[i].p; top = S[i].t; }
        if (k == 2) { top = seg[k][0]; hi = S[at(top)].p; }     /* the nod from +22 starts the window */
        printf("1: %.0f..%.0f s: the nod from %+.1f at %.2f s\n", seg[k][0], seg[k][1], (double)hi, top);
        seg_from[k] = top;
    }
    for (int k = 0; k < 3; k++) {
        feed(FH_AX_DOWN, seg_from[k], seg[k][1] + 2.5);
        /* the right way: a pass, or Mixed (the wearer also turned toward the drone) which only follows a right-way move */
        const int right = A.st[FH_AX_DOWN] == FH_AV_OK || A.st[FH_AX_DOWN] == FH_AV_ROUGH || strstr(LOGS, "axes down again: Mixed");
        CHECK(right, "1: %.0f..%.0f s as Look down: %s (%s)", seg[k][0], seg[k][1], FH_AXES_VERDICT_KEY[A.st[FH_AX_DOWN]], A.res[FH_AX_DOWN]);
        printf("1: as Look down: %s\n", A.st[FH_AX_DOWN] == FH_AV_OK || A.st[FH_AX_DOWN] == FH_AV_ROUGH ? "ok" : "mixed (it also turned)");
        feed(FH_AX_UP, seg_from[k], seg[k][1] + 2.5);
        CHECK(A.st[FH_AX_UP] == FH_AV_REVERSED, "1: %.0f..%.0f s as Look up: %s", seg[k][0], seg[k][1], FH_AXES_VERDICT_KEY[A.st[FH_AX_UP]]);
    }
    /* 4: the two Quick turns as rounds */
    const double turn[2][2] = { { 95.40, 111.27 }, { 125.53, 138.24 } };
    for (int k = 0; k < 2; k++) {
        const int i = feed(FH_AX_ROUND_R, turn[k][0], turn[k][1]);
        A.sel = 0;
        fh_axes_key(&A, TG_UI_OK, (uint64_t)(S[i - 1].t * 1000));
        drain();
        CHECK(k == 0 ? A.st[FH_AX_ROUND_R] == FH_AV_MORE : A.st[FH_AX_ROUND_R] == FH_AV_OK, "4: turn %d: %s (%s)", k + 1,
              FH_AXES_VERDICT_KEY[A.st[FH_AX_ROUND_R]], A.res[FH_AX_ROUND_R]);
        printf("4: Quick turn %d as a round: %s %s\n", k + 1, FH_AXES_VERDICT_KEY[A.st[FH_AX_ROUND_R]], A.res[FH_AX_ROUND_R]);
    }
    /* 2: the still boot */
    snprintf(p, sizeof p, "%s/outdoor-20261210/fhpull-out/csv/20261210-035228-8c34-IMU.csv", root);
    if (load(p)) {
        int i = 0;
        fh_axes_start(&A, (uint64_t)(S[0].t * 1000));
        for (; i < NS && A.step == FH_AX_STILL && A.phase == FH_AP_WATCH; i++)
            fh_axes_feed(&A, (uint64_t)(S[i].t * 1000), S[i].y, S[i].p, S[i].r, 100);
        drain();
        CHECK(A.st[FH_AX_STILL] == FH_AV_OK && fabsf(A.rest_drift + 0.004f) < 0.01f, "2: the still boot: %s, rest drift %+.4f",
              FH_AXES_VERDICT_KEY[A.st[FH_AX_STILL]], (double)A.rest_drift);
        printf("2: still boot: rest drift %+.4f deg/s, pp %.2f %.2f %.2f\n", (double)A.rest_drift, (double)A.rest_pp[0], (double)A.rest_pp[1], (double)A.rest_pp[2]);
    }
    /* 3: the fan boots, one fan period standing in for a round: the yaw's centre over three periods */
    static const struct { const char *file; double t0; int creeps; } FAN[2] = {
        { "field-20261210/fhpull-out/csv/fan-los-20261210-031233-b046-IMU.csv", 240, 1 },
        { "field-20261210/fhpull-out/csv/fan-ed1f-IMU.csv", 21170, 0 } };
    for (int k = 0; k < 2; k++) {
        snprintf(p, sizeof p, "%s/%s", root, FAN[k].file);
        if (!load(p)) continue;
        const float c0 = centre(FAN[k].t0, 12.5), c1 = centre(FAN[k].t0 + 12.5, 12.5), c2 = centre(FAN[k].t0 + 25, 12.5);
        float drift, scale;
        fh_axes_rounds(c1 - c0, 12.5f, c2 - c1, 12.5f, &drift, &scale);
        printf("3: %s: drift %+.3f deg/s\n", FAN[k].creeps ? "the boot that crept" : "the boot before", (double)drift);
        CHECK(FAN[k].creeps ? fabsf(drift) > FH_AXES_DRIFT : fabsf(drift) < 0.02f, "3: %s: drift %+.3f", FAN[k].file, (double)drift);
    }
    free(S);
    S = NULL;
}

/* ---- a scripted wearer ---- */
typedef struct {
    int flip[3];            /* the tracker's sign per axis: yaw, pitch, roll */
    float drift_dps, scale; /* yaw */
    int hz, mixed_once, small_step, skip_from;
    float aim_err;
} wearer;

static void run(const wearer *w, double max_s) {
    LOGS[0] = 0;
    uint64_t t = 1000;
    fh_axes_start(&A, t);
    float ty = 0, tp = 0, tr = 0;      /* the true attitude; yaw unwrapped */
    int mixed_done = 0, again_done = 0;
    uint64_t t_step = 0;
    double ts = 0, ok_at = -1;
    float round_from = 0;
    for (double s = 0; s < max_s && A.on && !A.summary; s += 0.01) {
        t += 10;
        if (A.t_step != t_step) { t_step = A.t_step; ts = s; ok_at = -1; round_from = ty; }
        if ((A.step == FH_AX_ROUND_R || A.step == FH_AX_ROUND_L) && A.st[A.step] == FH_AV_MORE) { A.sel = 1; fh_axes_key(&A, TG_UI_OK, t); drain(); continue; }
        if (w->skip_from >= 0 && A.step >= w->skip_from && !A.summary) { A.sel = 1; fh_axes_key(&A, TG_UI_OK, t); drain(); continue; }
        const double e = s - ts;
        float gy = 0, gp = 0, gr = 0;
        const float amp = A.step == w->small_step && !again_done ? 10 : 30;
        switch (A.step) {
        case FH_AX_TILT_R: case FH_AX_TILT_L: gr = e > 0.8 && e < 2.5 ? (A.step == FH_AX_TILT_R ? amp : -amp) : 0; break;
        case FH_AX_UP: case FH_AX_DOWN: gp = e > 0.8 && e < 2.5 ? (A.step == FH_AX_UP ? amp : -amp) : 0; break;
        default: break;
        }
        if (A.tries) mixed_done = 1;
        if (A.step == FH_AX_TILT_R && w->mixed_once && !mixed_done && e > 0.8 && e < 2.5) gy = 25;
        const float yaw_goal = A.step == FH_AX_TURN_R && e > 0.8 ? 90 : A.step == FH_AX_TURN_L && e > 0.8 ? -90
                             : A.step >= FH_AX_TURN_L ? (A.step == FH_AX_TURN_L ? 90 : ty) : 0;
        if (A.step <= FH_AX_TURN_L) ty += (yaw_goal + gy - ty) * 0.08f;
        if (A.step == FH_AX_ROUND_R || A.step == FH_AX_ROUND_L) {
            const float dir = A.step == FH_AX_ROUND_R ? 1 : -1, done = (ty - round_from) * dir;
            if (done < 360 + w->aim_err * dir) ty += dir * 0.18f;          /* 18 deg/s */
            else if (ok_at < 0) ok_at = s;
        }
        tp += (gp - tp) * 0.08f;
        tr += (gr - tr) * 0.08f;
        if (A.step == FH_AX_AIM && e > 1) { A.sel = 0; fh_axes_key(&A, TG_UI_OK, t); drain(); round_from = ty; continue; }
        if ((A.step == FH_AX_ROUND_R || A.step == FH_AX_ROUND_L) && ok_at >= 0 && s - ok_at > 0.5) {
            A.sel = 0; fh_axes_key(&A, TG_UI_OK, t); drain(); round_from = ty; ok_at = -1; continue;
        }
        if (A.phase == FH_AP_STUCK && A.step == w->small_step && !again_done) {
            again_done = 1; A.sel = 0; fh_axes_key(&A, TG_UI_OK, t); drain(); continue;
        }
        float my = (float)w->flip[0] * ty * (1 + w->scale) + w->drift_dps * (float)s;
        my = fmodf(my + 540.0f, 360.0f) - 180;
        fh_axes_feed(&A, t, my, (float)w->flip[1] * tp, (float)w->flip[2] * tr, w->hz);
        drain();
    }
    drain();
}

static wearer W0(void) { wearer w = { { 1, 1, 1 }, 0, 0, 100, 0, -1, -1, 0 }; return w; }

int main(void) {
    const char *root = getenv("FH_AXES_CSV");
    char def[512];
    if (!root) { snprintf(def, sizeof def, "%s/git/ai/foxhunt-research/hw/sessions", getenv("HOME") ? getenv("HOME") : "."); root = def; }
    recorded(root);

    fh_axes_view v;
    wearer w = W0();
    run(&w, 200);
    fh_axes_view_of(&A, &v);
    CHECK(A.summary && v.passed == 3 && v.have_rounds && fabsf(v.drift) < 0.05f && fabsf(v.scale) < 0.005f, "a good tracker: %s / %s", A.now, A.hint);
    CHECK(!strcmp(A.now, "Axes: 3 of 3") && strstr(A.hint, "Drift ") && strstr(A.hint, "0.00 deg/s") && v.nbtn == 2 && !strcmp(v.btn[0], "Done") && !strcmp(v.btn[1], "Wrong"),
          "the end: %s / %s", A.now, A.hint);
    printf("good: %s. %s\n", A.now, A.hint);
    char text[2048];
    CHECK(fh_axes_file(&A, "2026-12-11T10:02:44", 412, text, sizeof text) > 0 && strstr(text, "made 2026-12-11T10:02:44 boot_s 412\nrate_hz 100 rest_drift ")
          && strstr(text, "roll right +30 left -30 ok\n") && strstr(text, "yaw right +90 left -90 ok\n") && strstr(text, " ok\narrow ok\n"),
          "axes.txt:\n%s", text);
    CHECK(strstr(LOGS, "axes tilt_r start t=") && strstr(LOGS, "axes tilt_r ok t=") && strstr(LOGS, "from=") && strstr(LOGS, "axes rounds drift="), "the log:\n%s", LOGS);
    CHECK(fh_axes_key(&A, TG_UI_OK, 1) == 2 && !A.wrong, "Done asks for the file");
    fh_axes_saved(&A, 1);
    CHECK(!A.on, "saved: Axes ends");

    static const char *const NAME[3] = { "Yaw", "Pitch", "Roll" };
    for (int x = 0; x < 3; x++) {
        w = W0();
        w.flip[x] = -1;
        run(&w, 200);
        char want[32];
        snprintf(want, sizeof want, "%s reversed.", NAME[x]);
        fh_axes_view_of(&A, &v);
        CHECK(A.summary && strstr(A.hint, want) && strstr(A.hint, "Report this") && v.passed == 2, "%s flipped: %s / %s", NAME[x], A.now, A.hint);
        for (int y = 0; y < 3; y++) if (y != x) CHECK(!strstr(A.hint, NAME[y]) || strstr(A.hint, "Drift"), "only %s named: %s", NAME[x], A.hint);
    }

    w = W0();
    w.mixed_once = 1;
    run(&w, 200);
    CHECK(strstr(LOGS, "axes tilt_r again: Mixed") && A.st[FH_AX_TILT_R] == FH_AV_OK, "mixed repeats once, then ok (%s)\n%.1500s", FH_AXES_VERDICT_KEY[A.st[FH_AX_TILT_R]], LOGS);

    w = W0();
    w.small_step = FH_AX_UP;
    run(&w, 200);
    CHECK(strstr(LOGS, "axes up small") && strstr(LOGS, "axes up again: Again") && A.st[FH_AX_UP] == FH_AV_OK, "too small waits, Again, then ok\n%s", LOGS);

    w = W0();
    w.hz = 0;
    run(&w, 5);
    fh_axes_view_of(&A, &v);
    CHECK(A.st[FH_AX_STILL] == FH_AV_NOTRACK && A.phase == FH_AP_STUCK && !strcmp(v.btn[0], "Again") && !strcmp(v.btn[1], "Skip"),
          "no samples: No tracker (%s)", FH_AXES_VERDICT_KEY[A.st[FH_AX_STILL]]);

    w = W0();
    w.drift_dps = 0.4f;
    run(&w, 200);
    fh_axes_view_of(&A, &v);
    CHECK(A.st[FH_AX_STILL] == FH_AV_DRIFT && v.have_rounds && fabsf(v.drift - 0.4f) < 0.05f && strstr(A.hint, "Power off and on"),
          "a creeping tracker: still %s, drift %.3f: %s", FH_AXES_VERDICT_KEY[A.st[FH_AX_STILL]], (double)v.drift, A.hint);

    w = W0();
    w.skip_from = FH_AX_STILL;
    run(&w, 5);
    fh_axes_view_of(&A, &v);
    CHECK(A.summary && v.passed == 0 && strstr(A.hint, "Drift not measured"), "all skipped: %s / %s", A.now, A.hint);
    fh_axes_file(&A, "x", 1, text, sizeof text);
    CHECK(strstr(text, "rest skipped\nroll right - left - open\n") && strstr(text, "round skipped\n"), "skipped in the file:\n%s", text);
    CHECK(fh_axes_key(&A, TG_UI_BACK, 1) == 1 && !A.on, "Back leaves");

    /* the rounds' arithmetic: a set drift and scale come back, within what the aim adds */
    float d, sc;
    const float D = 0.1f, SC = 0.01f, T = 20;
    fh_axes_rounds(360 * SC + D * T, T, -360 * SC + D * T, T, &d, &sc);
    CHECK(fabsf(d - D) < 1e-4f && fabsf(sc - SC) < 1e-5f, "rounds: drift %.4f scale %.5f", (double)d, (double)sc);
    fh_axes_rounds(360 * SC + D * T + 3, T, -360 * SC + D * T - 3, T, &d, &sc);
    CHECK(fabsf(d - D) <= 3 / T && fabsf(sc - SC) <= 6.0f / 720 + 1e-5f, "rounds with 3 degrees of aim: drift %.4f scale %.5f", (double)d, (double)sc);
    w = W0();
    w.scale = 0.03f;
    run(&w, 200);
    fh_axes_view_of(&A, &v);
    CHECK(fabsf(v.scale - 0.03f) < 0.005f && A.st[FH_AX_ROUND_L] == FH_AV_DRIFT, "a 3 %% yaw scale: %.4f, %s", (double)v.scale,
          FH_AXES_VERDICT_KEY[A.st[FH_AX_ROUND_L]]);

    printf(fails ? "fh_axes_test: %d FAILED\n" : "fh_axes_test: all passed\n", fails);
    return fails != 0;
}
