// SPDX-License-Identifier: AGPL-3.0-or-later
/* The Phase log: its state machine against a pretended runner and radio service (app/fh_plog.c), and its screen
 * through the HUD (hud/fh_screens.c): every state drawn inside the safe area, texts in their boxes and apart, the
 * owner's word rules, incremental frames equal a full redraw, the head views' signs, and the cost of a frame.
 * FH_PLOG_SHOTS=DIR also writes each state as DIR/<name>.ppm. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../app/fh_plog.h"
#include "../hud/fh_hud.h"
#include "../hud/fh_screens.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- a pretended world ---- */
#define NF 16
typedef struct {
    char path[NF][320], text[NF][2048];
    int n;
    int locked, perm, tools, ours, alive, start_rc, started_code, started_done;
    long free_mb;
    int starts, lends, retakes, stops, stop_pid, paused, pauses;
    char events[1024];
    uint32_t live_seq;
} world;

static world W;

static void ev(const char *s) { strncat(W.events, s, sizeof W.events - strlen(W.events) - 2); strcat(W.events, " "); }

static char *file(const char *path, int create) {
    for (int i = 0; i < W.n; i++) if (!strcmp(W.path[i], path)) return W.text[i];
    if (!create || W.n == NF) return NULL;
    snprintf(W.path[W.n], sizeof W.path[0], "%s", path);
    W.text[W.n][0] = 0;
    return W.text[W.n++];
}

static void put(const char *path, const char *fmt, ...) {
    char *t = file(path, 1);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof W.text[0], fmt, ap);
    va_end(ap);
}

static int w_read(void *c, const char *path, char *buf, int n) {
    (void)c;
    const char *t = file(path, 0);
    if (!t) return -1;
    const int k = (int)strlen(t) < n ? (int)strlen(t) : n;
    memcpy(buf, t, (size_t)k);
    return k;
}
static int w_locked(void *c) { (void)c; return W.locked; }
static int w_perm(void *c) { (void)c; return W.perm; }
static long w_free(void *c) { (void)c; return W.free_mb; }
static int w_tools(void *c) { (void)c; return W.tools; }
static int w_start(void *c, const char *dir, int mhz, int secs) { (void)c; (void)dir; (void)mhz; (void)secs; W.starts++; ev("start"); return W.start_rc; }
static int w_started(void *c, int *code) { (void)c; if (!W.started_done) return 0; W.started_done = 0; *code = W.started_code; return 1; }
static void w_lend(void *c) { (void)c; W.lends++; ev(W.locked ? "lend" : "lend-unlocked"); }
static void w_retake(void *c) { (void)c; W.retakes++; ev("retake"); }
static int w_ours(void *c) { (void)c; return W.ours; }
static int w_is_cov4(void *c, int pid) { (void)c; return W.alive && pid == 4321; }
static int w_stop(void *c, int pid) { (void)c; W.stops++; W.stop_pid = pid; ev("stop"); return 0; }
static int w_mkdir(void *c, const char *p) { (void)c; (void)p; return 0; }
static int w_append(void *c, const char *path, const char *line) { (void)c; char *t = file(path, 1); strncat(t, line, sizeof W.text[0] - strlen(t) - 1); return 0; }
static int w_write(void *c, const char *path, const char *text) { (void)c; put(path, "%s", text); return 0; }
static void w_pause(void *c, int on) { (void)c; W.paused = on; W.pauses++; }
static void w_say(void *c, const char *line) { (void)c; (void)line; }

static const fh_plog_io IO = { NULL, w_read, w_locked, w_perm, w_free, w_tools, w_start, w_started, w_lend, w_retake, w_ours,
                               w_is_cov4, w_stop, w_mkdir, w_append, w_write, w_pause, w_say };

static void world_reset(void) {
    memset(&W, 0, sizeof W);
    W.perm = 1; W.tools = 1; W.free_mb = 5000; W.ours = 1; W.alive = 1;
}

static void live(const char *state, const char *err, int t_ms, const char *extra) {
    put("/run/phase.live", "seq=%u\nstate=%s\npid=4321\nerr=%s\nt_ms=%d\nmax_ms=600000\ngain=3\nseg=0\nrestarts=0\npauses=0\nflips=0\n"
        "gaps=0\nlost=0\nwritten=%d\np=-520,-550,-610,-500\nclip=0\nph=148,-34,-28\nco=99,97,98\n%s",
        ++W.live_seq, state, err, t_ms, t_ms * 220, extra);
}

static fh_plog P;
static uint64_t T;

static void ticks(int n) { for (int i = 0; i < n; i++) { T += 100; fh_plog_tick(&P, T, 1, 1, 5695, 20); } }

static void begin_ready(void) {
    world_reset();
    fh_plog_init(&P, &IO, "/card/phase", "/run", 600);
    T = 1000;
    fh_plog_open(&P, T, 1, 1);
    ticks(1);
}

/* Start, the runner takes list.lock, cov4 searches and records */
static void to_rec(void) {
    begin_ready();
    CHECK(P.state == FH_PLOG_READY, "ready, state %d why %d", P.state, P.why);
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(P.state == FH_PLOG_STARTING && P.step == 1 && W.paused, "starting");
    ticks(3);
    CHECK(W.lends == 0, "nothing lent before the lock");
    W.locked = 1;
    ticks(1);
    CHECK(W.lends == 1 && P.step == 2, "lent once the runner holds the lock");
    live("search", "", 0, "");
    ticks(1);
    CHECK(P.step == 3, "step 3 while cov4 searches the gain");
    live("recording", "", 1000, "");
    ticks(1);
    CHECK(P.state == FH_PLOG_REC, "REC");
}

static void restore_and_end(void) {
    put("/card/phase/x", "");
    char st[400];
    snprintf(st, sizeof st, "%s/STATUS", P.dir);
    put(st, "restored\n");
    W.ours = 0;
    ticks(2);
    CHECK(W.retakes == 1 && P.step == 3, "the lease taken back once the runner says restored");
    W.ours = 1;
    ticks(2);
}

static void test_flow(void) {
    to_rec();
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);                     /* Mark */
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);                     /* Mark */
    fh_plog_key(&P, TG_UI_EXIT, T, 5695, 20);
    CHECK(W.stops == 0, "EXIT and Mark signal nothing");
    fh_plog_key(&P, TG_UI_RIGHT, T, 5695, 20);
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);                     /* Stop */
    CHECK(W.stops == 1 && W.stop_pid == 4321 && P.state == FH_PLOG_STOPPING, "Stop signals cov4's pid");
    char marks[400];
    snprintf(marks, sizeof marks, "%s/marks.txt", P.dir);
    const char *m = file(marks, 0);
    CHECK(m && !strncmp(m, "mark 1 ", 7) && strstr(m, "\nmark 2 "), "two marks: %s", m ? m : "none");
    live("ended", "", 64000, "");
    ticks(2);
    CHECK(P.step == 2 && W.retakes == 0, "waits for our hook");
    restore_and_end();
    CHECK(P.state == FH_PLOG_SAVED && !W.paused, "Saved, the engine running again (state %d why %d)", P.state, P.why);
    CHECK(!strcmp(W.events, "start lend stop retake "), "order: %s", W.events);
    fh_plog_view v;
    fh_plog_view_of(&P, &v);
    CHECK(v.t_s == 64 && v.marks == 2 && v.seg == 1, "saved: %d s, %d marks", v.t_s, v.marks);
    CHECK(fh_plog_key(&P, TG_UI_RIGHT, T, 5695, 20) == 0 && fh_plog_key(&P, TG_UI_OK, T, 5695, 20) == 1, "Done closes");
    printf("flow: %s\n", W.events);
}

static void test_blocked(void) {
    static const struct { int over, perm, tools; long free_mb; int why; } C[] = {
        { 0, 1, 1, 5000, FH_PLOG_WHY_ANALOG }, { 1, 0, 1, 5000, FH_PLOG_WHY_SELINUX }, { 1, 1, 1, 100, FH_PLOG_WHY_FULL },
        { 1, 1, 0, 5000, FH_PLOG_WHY_TOOL }, { 1, -1, 1, 5000, FH_PLOG_WHY_NONE },
    };
    for (unsigned i = 0; i < sizeof C / sizeof *C; i++) {
        world_reset();
        W.perm = C[i].perm; W.tools = C[i].tools; W.free_mb = C[i].free_mb;
        fh_plog_init(&P, &IO, "/card/phase", "/run", 600);
        T = 1000;
        fh_plog_open(&P, T, 1, C[i].over);
        fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
        if (C[i].why) CHECK(P.state == FH_PLOG_BLOCKED && P.why == C[i].why && W.starts == 0 && W.pauses == 0,
                            "case %u: blocked %d, why %d, starts %d", i, P.state, P.why, W.starts);
        else CHECK(P.state == FH_PLOG_STARTING && W.starts == 1, "case %u: SELinux unknown leaves it to the runner", i);
    }
    world_reset();
    fh_plog_init(&P, &IO, "/card/phase", "/run", 600);
    fh_plog_open(&P, 1000, 0, 0);
    CHECK(fh_plog_key(&P, TG_UI_BACK, 1000, 0, 0) == 1, "Back leaves a blocked screen");
}

static void test_failures(void) {
    /* the runner refuses before detaching: nothing lent, nothing taken back */
    static const struct { int code, why; } R[] = { { 3, FH_PLOG_WHY_TOOL }, { 4, FH_PLOG_WHY_SELINUX }, { 1, FH_PLOG_WHY_RUNNER } };
    for (int i = 0; i < 3; i++) {
        begin_ready();
        fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
        W.started_done = 1; W.started_code = R[i].code;
        ticks(1);
        CHECK(P.state == FH_PLOG_FAILED && P.why == R[i].why && W.lends == 0 && W.retakes == 0 && !W.paused,
              "runner exit %d: state %d why %d", R[i].code, P.state, P.why);
    }
    /* cov4 ends early: with an error, or silently (the live file stands) */
    static const struct { const char *err, *status; int stall, why; } E[] = {
        { "card", "restored\n", 0, FH_PLOG_WHY_CARD }, { "radio", "restored\n", 0, FH_PLOG_WHY_RADIO },
        { "", "restored stock\n", 0, FH_PLOG_WHY_STOCK }, { "", "restored\n", 1, FH_PLOG_WHY_RUNNER },
    };
    for (int i = 0; i < 4; i++) {
        to_rec();
        if (E[i].stall) { W.alive = 0; ticks(25); }
        else { live("ended", E[i].err, 30000, ""); ticks(1); }
        CHECK(P.state == FH_PLOG_STOPPING, "case %d: saving after cov4 ended", i);
        char st[400];
        snprintf(st, sizeof st, "%s/STATUS", P.dir);
        put(st, "%s", E[i].status);
        ticks(2);
        CHECK(W.retakes == 1, "case %d: the lease taken back", i);
        ticks(2);
        CHECK(P.state == FH_PLOG_FAILED && P.why == E[i].why && !W.paused && W.stops == 0, "case %d: failed %d why %d, stops %d", i, P.state,
              P.why, W.stops);
        fh_plog_view v;
        fh_plog_view_of(&P, &v);
        CHECK(v.sel == 0 && fh_plog_key(&P, TG_UI_OK, T, 5695, 20) == 0 && P.state == FH_PLOG_STARTING, "case %d: Retry starts again", i);
    }
    /* the time is up: cov4 ends by itself at max_ms, Saved */
    to_rec();
    put("/run/phase.live", "seq=%u\nstate=ended\npid=4321\nerr=\nt_ms=599900\nmax_ms=600000\nwritten=1\n", ++W.live_seq);
    ticks(1);
    char st[400];
    snprintf(st, sizeof st, "%s/STATUS", P.dir);
    put(st, "restored\n");
    ticks(4);
    CHECK(P.state == FH_PLOG_SAVED, "time up: saved (%d, why %d)", P.state, P.why);
    /* the hunt loses the radio while a log runs */
    to_rec();
    fh_plog_abort(&P, T);
    CHECK(P.state == FH_PLOG_FAILED && P.why == FH_PLOG_WHY_RADIO && !W.paused, "abort");
}

static int moving_read(void *c, const char *path, char *buf, int n) {
    if (strstr(path, "phase.live")) live("recording", "", 5000, "");
    return w_read(c, path, buf, n);
}

static void test_attach2(void) {
    world_reset();
    fh_plog_init(&P, &IO, "/card/phase", "/run", 600);
    P.io.read = moving_read;
    put("/run/phase.run", "dir=/card/phase/20261210-120000\nmhz=5695\nbw=20\n");
    put("/card/phase/20261210-120000/marks.txt", "mark 1 5\nmark 2 9\n");
    int mhz = 0, bw = 0;
    CHECK(fh_plog_running(&P, 1000, &mhz, &bw) == 1 && mhz == 5695 && bw == 20, "a running log is found");
    T = 1000;
    fh_plog_open(&P, T, 0, 1);
    CHECK(P.state == FH_PLOG_REC && P.marks == 2 && P.lent && W.paused, "attached on REC with its marks");
    fh_plog_key(&P, TG_UI_DOWN, T, 5695, 20);
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(W.stops == 1 && W.stop_pid == 4321, "Stop works on an attached log");
    P.io.read = w_read;
    W.alive = 0;
    put("/run/phase.live", "seq=%u\nstate=ended\npid=4321\nerr=\nt_ms=9000\nmax_ms=600000\n", ++W.live_seq);
    ticks(1);
    put("/card/phase/20261210-120000/STATUS", "restored\n");
    ticks(4);
    CHECK(P.state == FH_PLOG_SAVED && W.retakes == 1, "attached: saved (%d)", P.state);
    world_reset();
    fh_plog_init(&P, &IO, "/card/phase", "/run", 600);
    put("/run/phase.run", "dir=/card/phase/x\nmhz=5695\nbw=20\n");
    live("recording", "", 5000, "");
    CHECK(fh_plog_running(&P, 1000, &mhz, &bw) == 0, "a live file that stands still is not a running log");
}

static void test_find(void) {
    begin_ready();
    fh_plog_key(&P, TG_UI_RIGHT, T, 5695, 20);
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(P.find.phase == FH_FIND_BASE && P.state == FH_PLOG_READY && W.starts == 0, "Find starts, nothing else");
    float db[4] = { -50, -52, -60, -48 };
    for (int i = 0; i < 25; i++) { T += 100; fh_plog_levels(&P, T, db, 1); }
    CHECK(P.find.phase == FH_FIND_WATCH, "Find watches after 2 s");
    fh_plog_view v;
    fh_plog_view_of(&P, &v);
    CHECK(v.find_chain == -1, "nothing dropped yet");
    db[2] = -69; db[1] = -55;                                   /* a hand over the place of chain 2 */
    for (int i = 0; i < 10; i++) { T += 100; fh_plog_levels(&P, T, db, 1); }
    fh_plog_view_of(&P, &v);
    CHECK(v.find_chain == 2 && fabsf(v.drop[2] - 9) < 0.5f && fabsf(v.drop[1] - 3) < 0.5f, "chain 2 dropped 9 dB (%d, %.1f)", v.find_chain, (double)v.drop[2]);
    fh_plog_levels(&P, T + 100, db, 0);
    fh_plog_view_of(&P, &v);
    CHECK(v.find == FH_FIND_NOLEVELS, "no levels");
    fh_plog_key(&P, TG_UI_BACK, T, 5695, 20);
    CHECK(P.find.phase == FH_FIND_OFF && P.state == FH_PLOG_READY, "Back ends Find, the screen stays");
    fh_ant_spot sp[FH_SPOTS];
    CHECK(fh_plog_spots("", sp, FH_SPOTS) == 6 && sp[0].chain == -1 && !sp[0].known && !strcmp(sp[0].label, "Fold L") && !strcmp(sp[5].label, "Nose"),
          "the six places of the teardown: none assigned");
    const int n = fh_plog_spots("# x\nspot Fold_L -8.5 5 2 known\nspot Front_R 3 2.5 - guess\nspot bad\n", sp, FH_SPOTS);
    CHECK(n == 2 && sp[0].chain == 2 && sp[0].known && sp[1].chain == -1 && !sp[1].known, "antennas.txt read (%d)", n);
    char text[512];
    fh_ant_spot back[FH_SPOTS];
    CHECK(fh_plog_spots_format(sp, n, text, sizeof text) > 0 && fh_plog_spots(text, back, FH_SPOTS) == 2 && back[0].chain == 2 &&
          !strcmp(back[0].label, "Fold L") && back[1].y_cm == 2.5f, "antennas.txt written and read back: %s", text);
}

/* ---- the screen ---- */
static fh_hud H;
static const uint32_t BG = 0xff03060bu;
static fh_screens_text TX[256];
static int NTX;

static void frame(const fh_plog_view *v, double t) {
    fh_hud_in in;
    memset(&in, 0, sizeof in);
    const float q[4] = { 1, 0, 0, 0 };
    fh_hud_out o;
    H.plog = v;
    fh_hud_frame(&H, &in, q, t, &o);
}

static void dump(const char *dir, const char *name) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s.ppm", dir, name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", TG_UI_W, TG_UI_H);
    for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++) {
        const uint8_t rgb[3] = { (uint8_t)(H.cv.px[i] >> 16), (uint8_t)(H.cv.px[i] >> 8), (uint8_t)H.cv.px[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static int part_of(const tg_ui_box *b) {
    for (int p = 0; p < FH_PL_PARTS; p++) {
        tg_ui_box r;
        fh_screens_plog_box(p, &r);
        if (b->x >= r.x && b->y >= r.y && b->x + b->w <= r.x + r.w && b->y + b->h <= r.y + r.h) return p;
    }
    return -1;
}

static int words(const char *s) {
    int n = 0;
    for (const char *p = s; *p;) {
        while (*p && !(*p >= 'A' && *p <= 'Z') && !(*p >= 'a' && *p <= 'z')) p++;
        if (!*p) break;
        int k = 0;
        while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) { p++; k++; }
        if (k >= 2) n++;
    }
    return n;
}

static void check_shot(const char *name, const fh_plog_view *v) {
    fh_screens_text_log(TX, 256, &NTX);
    fh_hud_invalidate(&H);
    frame(v, 1.3);
    fh_screens_text_log(NULL, 0, NULL);
    int out = 0;
    for (int y = 0; y < TG_UI_H; y++)
        for (int x = 0; x < TG_UI_W; x++)
            if ((x < FH_SAFE_X0 || x >= FH_SAFE_X1 || y < FH_SAFE_Y0 || y >= FH_SAFE_Y1) && H.cv.px[(size_t)y * TG_UI_W + x] != BG) out++;
    CHECK(out == 0, "%s: %d pixels outside the safe area", name, out);
    tg_ui_box b;
    fh_screens_plog_box(FH_PL_KEYS, &b);
    for (int i = 0; i < NTX; i++) {
        const fh_screens_text *t = &TX[i];
        CHECK(part_of(&t->box) >= 0, "%s: \"%s\" outside its part (%d,%d %dx%d)", name, t->s, t->box.x, t->box.y, t->box.w, t->box.h);
        CHECK(!strstr(t->s, "\xe2\x80\x94") && !strstr(t->s, "\xe2\x86") && !strstr(t->s, "->") && !strstr(t->s, "\xe2\x80\x93"),
              "%s: an em dash or arrow in \"%s\"", name, t->s);
        const int line = t->box.y >= 870 && t->box.x < 1700;        /* the state's line and the one under it */
        CHECK(line || words(t->s) <= 2, "%s: more than two words in \"%s\"", name, t->s);
        for (int j = 0; j < i; j++) {
            /* the glyphs: a line box less a quarter of its height above and below (the fonts' leading) */
            const tg_ui_box *a = &TX[j].box, *c = &t->box;
            const int ay0 = a->y + a->h / 4, ay1 = a->y + a->h - a->h / 4, cy0 = c->y + c->h / 4, cy1 = c->y + c->h - c->h / 4;
            const int over = a->x < c->x + c->w && c->x < a->x + a->w && ay0 < cy1 && cy0 < ay1;
            CHECK(!over, "%s: \"%s\" overlaps \"%s\"", name, t->s, TX[j].s);
        }
    }
    const char *shots = getenv("FH_PLOG_SHOTS");
    if (shots) dump(shots, name);
}

static fh_plog_view base_view(void) {
    fh_plog_view v;
    memset(&v, 0, sizeof v);
    v.max_s = 600; v.seg = 1; v.free_gb = 12.4f; v.imu_hz = 100; v.gain = 3; v.find_chain = -1;
    v.nspots = fh_plog_spots("", v.spot, FH_SPOTS);
    const float a[4] = { -52, -55, -61, -50 }, ph[3] = { 148, -34, -28 }, co[3] = { 0.99f, 0.97f, 0.98f };
    memcpy(v.ant_db, a, sizeof a); memcpy(v.ph, ph, sizeof ph); memcpy(v.co, co, sizeof co);
    return v;
}

static void dbm(fh_plog_view *v) { const float a[4] = { -44, -47, -53, -42 }; memcpy(v->ant_db, a, sizeof a); v->src_dbm = 1; }

static void test_screen(tg_ui *ui) {
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_hud_init(&H, ui, &cfg);
    fh_plog_view v;
    v = base_view(); v.state = FH_PLOG_READY; dbm(&v); v.pitch = -3; v.roll = 1; snprintf(v.last, sizeof v.last, "04:31, 59 MB");
    check_shot("01-ready", &v);
    v = base_view(); v.state = FH_PLOG_STARTING; v.step = 2; v.src_dbm = 1; v.no_levels = 1; v.yaw = 2; v.pitch = -2;
    check_shot("02-starting", &v);
    v = base_view(); v.state = FH_PLOG_REC; v.t_s = 133; v.card_mbs = 0.22f; v.size_mb = 29.3f; v.marks = 2; v.yaw = 4; v.pitch = -2; v.roll = 1;
    check_shot("03-recording", &v);
    v.t_s = 171; v.size_mb = 37.6f; v.marks = 3; v.yaw = 62; v.pitch = -4; v.roll = 6; v.sel = 1;
    v.ant_db[0] = -49; v.ant_db[1] = -51; v.ant_db[2] = -57; v.ant_db[3] = -66; v.ph[0] = 131; v.ph[1] = 77; v.ph[2] = -164; v.co[2] = 0.62f;
    check_shot("04-recording-turned", &v);
    v = base_view(); v.state = FH_PLOG_REC; v.t_s = 252; v.card_mbs = 0.21f; v.size_mb = 55.4f; v.marks = 5; v.seg = 2; v.restarts = 1;
    v.flips = 1; v.lost = 15360; v.yaw = -38; v.pitch = 12; v.roll = -3;
    check_shot("05-recording-events", &v);
    v = base_view(); v.state = FH_PLOG_REC; v.t_s = 21; v.size_mb = 4.6f; v.no_signal = 1; v.gain = 35;
    for (int i = 0; i < 4; i++) v.ant_db[i] = -92.0f + i;
    for (int i = 0; i < 3; i++) v.co[i] = 0.08f;
    check_shot("06-no-signal", &v);
    v = base_view(); v.state = FH_PLOG_STOPPING; v.step = 2; v.t_s = 271; v.size_mb = 59.6f; v.marks = 5; v.no_levels = 1; v.src_dbm = 1; v.pitch = -30;
    check_shot("07-saving", &v);
    v = base_view(); v.state = FH_PLOG_SAVED; v.t_s = 271; v.size_mb = 59.6f; v.marks = 5; dbm(&v); v.roll = 24;
    check_shot("08-saved", &v);
    v = base_view(); v.state = FH_PLOG_FAILED; v.why = FH_PLOG_WHY_STOCK; v.t_s = 96; v.size_mb = 21.1f; v.no_levels = 1; v.src_dbm = 1;
    check_shot("09-failed-radio-reset", &v);
    v = base_view(); v.state = FH_PLOG_BLOCKED; v.why = FH_PLOG_WHY_ANALOG; dbm(&v); v.yaw = -90;
    check_shot("10-blocked-analog", &v);
    v = base_view(); v.state = FH_PLOG_BLOCKED; v.why = FH_PLOG_WHY_SELINUX; dbm(&v);
    check_shot("11-blocked-laptop", &v);
    v = base_view(); v.state = FH_PLOG_FAILED; v.why = FH_PLOG_WHY_CARD; v.t_s = 388; v.size_mb = 85.0f; dbm(&v);
    check_shot("12-card-error", &v);
    for (int w = FH_PLOG_WHY_ANALOG; w < FH_PLOG_WHY_COUNT; w++) {
        char n[32];
        v = base_view(); v.state = FH_PLOG_FAILED; v.why = w; dbm(&v);
        snprintf(n, sizeof n, "failed-%s", fh_plog_why_key(w));
        fh_screens_text_log(TX, 256, &NTX);
        fh_hud_invalidate(&H);
        frame(&v, 1.3);
        fh_screens_text_log(NULL, 0, NULL);
        for (int i = 0; i < NTX; i++) CHECK(part_of(&TX[i].box) >= 0, "%s: \"%s\" outside its part", n, TX[i].s);
        v.state = FH_PLOG_BLOCKED;
        frame(&v, 1.4);
    }
    v = base_view(); v.state = FH_PLOG_REC; v.imu_hz = 0;
    check_shot("13-no-attitude", &v);
    v = base_view(); v.state = FH_PLOG_READY; dbm(&v); v.find = FH_FIND_WATCH; v.find_chain = 2;
    v.drop[0] = 1; v.drop[1] = 3; v.drop[2] = 9; v.drop[3] = 0; v.ant_db[2] = -62;
    check_shot("14-find", &v);
    v = base_view(); v.state = FH_PLOG_REC; v.t_s = 133; v.size_mb = 29.3f;
    v.nspots = fh_plog_spots("spot Fold_L -8.5 5 0 known\nspot Fold_R 8.5 5 3 known\nspot Brow_L -3 3.8 - guess\nspot Brow_R 3 3.8 1 guess\n"
                             "spot Nose 0 -2.5 2 guess\nspot Nose 0 -2.5 - guess\n", v.spot, FH_SPOTS);
    check_shot("15-mapped", &v);

    /* incremental frames equal a full redraw */
    static uint32_t inc[TG_UI_W * TG_UI_H];
    v = base_view(); v.state = FH_PLOG_REC;
    fh_hud_invalidate(&H);
    double t = 10;
    for (int i = 0; i < 240; i++, t += 1.0 / 60) {
        v.t_s = 100 + i / 60; v.yaw = (float)(40 * sin(t)); v.pitch = (float)(10 * sin(t * 0.7)); v.roll = (float)(8 * cos(t));
        v.ant_db[i % 4] = -60.0f + (float)(i % 13); v.ph[i % 3] = (float)(i * 7 % 360 - 180); v.co[i % 3] = 0.3f + (i % 7) / 10.0f;
        v.size_mb = 20 + i * 0.01f; v.card_mbs = 0.2f + (i % 5) * 0.01f; v.marks = i / 50; v.sel = i / 120;
        frame(&v, t);
    }
    for (int i = 0; i < 30; i++, t += 1.0 / 60) frame(&v, t);     /* the throttled parts catch up */
    memcpy(inc, H.cv.px, sizeof inc);
    fh_hud_invalidate(&H);
    frame(&v, t);
    int diff = 0;
    for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++) diff += inc[i] != H.cv.px[i];
    CHECK(diff == 0, "incremental frames differ from a full redraw in %d pixels", diff);

    /* the head views turn the right way: yaw right clockwise, pitch up lifts the front, roll right ear down clockwise */
    static const float CY[3] = { 52, 229, 255 };
    const struct { const char *what; int axis; float a; int x, y; } probe[] = {
        { "yaw +90", 0, 90, 1462 + 47, 318 }, { "yaw -90", 0, -90, 1462 - 47, 318 },
        { "pitch +20", 1, 20, 1462 + 48, 492 - 17 }, { "pitch -20", 1, -20, 1462 + 48, 492 + 17 },
        { "roll +20", 2, 20, 1462 + 11, 666 - 29 }, { "roll -20", 2, -20, 1462 - 11, 666 - 29 },
    };
    for (unsigned i = 0; i < sizeof probe / sizeof *probe; i++) {
        v = base_view(); v.state = FH_PLOG_READY; dbm(&v);
        float *ax = probe[i].axis == 0 ? &v.yaw : probe[i].axis == 1 ? &v.pitch : &v.roll;
        int hit[2];
        for (int s = 0; s < 2; s++) {
            *ax = s ? -probe[i].a : probe[i].a;
            fh_hud_invalidate(&H);
            frame(&v, 2);
            const uint32_t px = H.cv.px[(size_t)probe[i].y * TG_UI_W + probe[i].x];
            hit[s] = abs((int)(px >> 16 & 255) - (int)CY[0]) + abs((int)(px >> 8 & 255) - (int)CY[1]) + abs((int)(px & 255) - (int)CY[2]) < 60;
        }
        CHECK(hit[0] && !hit[1], "%s: the front marker is at (%d, %d) only for this sign (%d %d)", probe[i].what, probe[i].x, probe[i].y, hit[0], hit[1]);
    }

    /* the cost: seconds of REC at 60 frames a second while the head turns: levels and phases at 10 Hz, yaw at 20 */
    v = base_view(); v.state = FH_PLOG_REC;
    fh_hud_invalidate(&H);
    frame(&v, 100);
    memset(&H.prof, 0, sizeof H.prof);
    int redraws[FH_PL_PARTS] = { 0 };
    struct timespec a0, a1;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &a0);
    t = 100;
    const int secs = 5;
    for (int i = 0; i < 60 * secs; i++) {
        t += 1.0 / 60;
        v.t_s = 100 + i / 60;
        if (i % 6 == 0) { v.ant_db[i / 6 % 4] = -60.0f + (float)(i / 6 % 9); v.ph[i / 6 % 3] += 7; v.size_mb += 0.02f; }
        if (i % 3 == 0) { v.yaw = (float)(60 * sin(t)); v.pitch = (float)(2 * sin(t * 0.5)); v.roll = (float)(2 * cos(t * 0.4)); }   /* turning */
        frame(&v, t);
        for (int part = 0; part < FH_PL_PARTS; part++) if (H.el[FH_EL_COUNT + part].t_drawn == t) redraws[part]++;
    }
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &a1);
    if (getenv("FH_PLOG_PROF")) for (int part = 0; part < FH_PL_PARTS; part++) printf("part %d: %d redraws\n", part, redraws[part]);
    if (getenv("FH_PLOG_PROF"))
        for (int part = 0; part < FH_PL_PARTS; part++) {
            struct timespec b0, b1;
            clock_gettime(CLOCK_MONOTONIC, &b0);
            for (int i = 0; i < 100; i++) fh_screens_plog(&H.cv, H.ui, &v, part, t);
            clock_gettime(CLOCK_MONOTONIC, &b1);
            printf("part %d: %.0f us\n", part, ((b1.tv_sec - b0.tv_sec) * 1e9 + (b1.tv_nsec - b0.tv_nsec)) / 100e3);
        }
    if (getenv("FH_PLOG_PROF"))
        for (int i = 0; i < FH_PROF_N; i++)
            if (H.prof.n[i]) printf("prof %d: %u runs, %u us mean, %u max\n", i, H.prof.n[i], H.prof.sum_us[i] / H.prof.n[i], H.prof.max_us[i]);
    const double ms = ((a1.tv_sec - a0.tv_sec) * 1e3 + (a1.tv_nsec - a0.tv_nsec) * 1e-6) / secs;
    printf("screen: %.2f ms of drawing per second of REC on this host (%.3f ms per 10 Hz frame)\n", ms, ms / 10);
    CHECK(ms / 10 < 0.5, "the Phase log costs %.2f ms a 10 Hz frame here; budget 0.5", ms / 10);
}

int main(void) {
    test_flow();
    test_blocked();
    test_failures();
    test_attach2();
    test_find();
    tg_ui *ui = tg_ui_open("fh_plog_test");
    if (!ui) { printf("FAIL no tg_ui (TG_UI_FONTS)\n"); return 1; }
    test_screen(ui);
    tg_ui_close(ui);
    printf(fails ? "fh_plog_test: %d FAILED\n" : "fh_plog_test: all passed\n", fails);
    return fails != 0;
}
