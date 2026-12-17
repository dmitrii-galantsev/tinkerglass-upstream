// SPDX-License-Identifier: AGPL-3.0-or-later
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
#define NF 96
typedef struct {
    char path[NF][320], text[NF][2048];
    int n;
    int perm;
    long free_mb;
    int starts, stops, paused, pauses;
    uint32_t live_seq;
} world;

static world W;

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
static int w_perm(void *c) { (void)c; return W.perm; }
static long w_free(void *c) { (void)c; return W.free_mb; }
static int w_start(void *c, const char *dir, const phase_options *opts) { (void)c; (void)dir; (void)opts; W.starts++; return 0; }
static int w_stop(void *c, const char *dir) { (void)c; (void)dir; W.stops++; return 0; }
static int w_mkdir(void *c, const char *p) {
    (void)c;
    if (file(p, 0)) return -1;
    file(p, 1);
    return 0;
}
static int w_append(void *c, const char *path, const char *line) { (void)c; char *t = file(path, 1); strncat(t, line, sizeof W.text[0] - strlen(t) - 1); return 0; }
static int w_write(void *c, const char *path, const char *text) { (void)c; put(path, "%s", text); return 0; }
static void w_pause(void *c, int on) { (void)c; W.paused = on; W.pauses++; }
static void w_say(void *c, const char *line) { (void)c; (void)line; }

static const fh_plog_io IO = { NULL, w_read, w_perm, w_free, w_start, w_stop, NULL, w_mkdir, w_append, w_write, w_pause, w_say };

static void world_reset(void) {
    memset(&W, 0, sizeof W);
    W.perm = 1; W.free_mb = 5000;
}

static void live(const char *state, const char *err, int t_ms, const char *extra) {
    put("/run/phase.live", "seq=%u\nstate=%s\npid=4321\nerr=%s\nt_ms=%d\nmax_ms=600000\ngain=3\nseg=0\nrestarts=0\npauses=0\nflips=0\n"
        "gaps=0\nlost=0\nwritten=%d\np=-520,-550,-610,-500\nclip=0\nph=148,-34,-28\nco=99,97,98\n%s",
        ++W.live_seq, state, err, t_ms, t_ms * 220, extra);
}

static fh_plog P;
static uint64_t T;

static void ticks(int n) { for (int i = 0; i < n; i++) { T += 100; fh_plog_tick(&P, T, 1); } }

static void begin_ready(void) {
    world_reset();
    fh_plog_init(&P, &IO, "/card/phase", "/run", 600);
    T = 1000;
    fh_plog_open(&P, T, 1);
    ticks(1);
}

static void to_rec(void) {
    begin_ready();
    CHECK(P.state == FH_PLOG_READY, "ready, state %d why %d", P.state, P.why);
    P.zero_yaw = -40;
    fh_plog_attitude(&P, T, 9.75, 0, 0, 100, -90);
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(P.state == FH_PLOG_STARTING && P.step == 1 && W.paused, "starting");
    live("search", "", 0, "");
    ticks(1);
    CHECK(P.step == 3, "step 3 while cov4 searches the gain");
    live("recording", "", 1000, "");
    ticks(1);
    CHECK(P.state == FH_PLOG_REC, "REC");
}

static void test_flow(void) {
    begin_ready();
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(P.state == FH_PLOG_READY && !W.starts, "no manual start without a reference");
    setenv("TZ", "UTC+6", 1);
    tzset();
    time_t before = time(NULL);
    to_rec();
    time_t after = time(NULL);
    char first[64], last[64];
    strftime(first, sizeof first, "/card/phase/%Y%m%d-%H%M%S", gmtime(&before));
    strftime(last, sizeof last, "/card/phase/%Y%m%d-%H%M%S", gmtime(&after));
    CHECK(!strcmp(P.dir, first) || !strcmp(P.dir, last), "UTC log folder: %s, expected %s", P.dir, first);
    char opts[400];
    snprintf(opts, sizeof opts, "%s/options.txt", P.dir);
    CHECK(strstr(file(opts, 0), "reference_yaw=-30.250\n"), "reference at OK");
    live("recording", "", 2000, "imu_stale=1\n");
    ticks(1);
    CHECK(strstr(file(opts, 0), "imu_lost_ms=2000\n"), "record missing attitude");
    fh_plog_view view;
    fh_plog_view_of(&P, &view);
    char now[96], hint[160];
    fh_screens_plog_lines(&view, now, sizeof now, hint, sizeof hint);
    CHECK(strstr(now, "No tracker"), "missing attitude shown");
    live("recording", "", 3000, "att=170.0,0,0\nsweep=75.2\nbearing=-160.0,0.913,85.2,0.642\n");
    ticks(1);
    fh_plog_view_of(&P, &view);
    CHECK(view.arrow.ready && fabs(view.arrow.best - 30) < .01 && fabs(view.arrow.next + 84.8) < .01 &&
          fabs(view.arrow.r - .913) < .001 && fabs(view.arrow.next_r - .642) < .001, "relative arrow and runner across north");
    to_rec();
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(P.marks == 1, "mark");
    char marks[400];
    snprintf(marks, sizeof marks, "%s/marks.txt", P.dir);
    for (int i = 0; i < 4; i++) {
        fh_plog_key(&P, TG_UI_UP, T, 5695, 20);
        fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
        if (i < 3) fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    }
    const char *log = file(marks, 0);
    CHECK(log && strstr(log, " clear\nmark 2 ") && strstr(log, " left start\nmark 3 ") && strstr(log, " left end\nmark 4 ") &&
          strstr(log, " right start\nmark 5 ") && strstr(log, " right end\nmark 6 ") && strstr(log, " nose start\nmark 7 ") &&
          strstr(log, " nose end\nmark 8 ") && strstr(log, " centre\n"), "named marks: %s", log ? log : "none");
    P.mark_n = TG_LIMIT_FOXHUNT_PHASE_MARKS;
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(P.marks == 8, "mark cap");
    fh_plog_key(&P, TG_UI_RIGHT, T, 5695, 20);
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(P.state == FH_PLOG_STOPPING && W.stops == 1 && W.paused, "supervisor stop requested");
    live("ended", "", 1500, "");
    ticks(2);
    CHECK(P.state == FH_PLOG_STOPPING, "wait for the supervisor");
    char path[400];
    snprintf(path, sizeof path, "%s/STATUS", P.dir);
    put(path, "done ok\n");
    ticks(1);
    CHECK(P.state == FH_PLOG_SAVED && !W.paused, "saved");
    to_rec();
    ticks(23);
    CHECK(P.state == FH_PLOG_STOPPING && W.stops == 1, "stalled metrics stop the worker");
    fh_plog_abort(&P, T);
    char status[400];
    snprintf(status, sizeof status, "%s/STATUS", P.dir);
    CHECK(P.state == FH_PLOG_FAILED && !W.paused && !file(status, 0),
          "radio lost: the supervisor's STATUS is left to it");
    to_rec();
    snprintf(status, sizeof status, "%s/STATUS", P.dir);
    put(status, "starting\n");
    fh_plog_abort(&P, T);
    fh_plog_settle(&P, T + TG_LIMIT_FOXHUNT_PHASE_QUIT_MS);
    CHECK(!strcmp(file(status, 0), "starting\n"), "the supervisor has its time to close the log");
    put(status, "interrupted guard\n");
    fh_plog_settle(&P, T + TG_LIMIT_FOXHUNT_PHASE_QUIT_MS + 1000);
    CHECK(!strcmp(file(status, 0), "interrupted guard\n"), "a STATUS the supervisor closed is never replaced: %s",
          file(status, 0));
    put(status, "starting\n");
    fh_plog_settle(&P, T + 60000);
    CHECK(!strcmp(file(status, 0), "starting\n"), "settled once");
    to_rec();
    snprintf(status, sizeof status, "%s/STATUS", P.dir);
    put(status, "starting\n");
    fh_plog_abort(&P, T);
    fh_plog_settle(&P, T + TG_LIMIT_FOXHUNT_PHASE_QUIT_MS + 1000);
    CHECK(!strcmp(file(status, 0), "failed supervisor\n"), "nobody closed the log: the app does: %s", file(status, 0));
    to_rec();
    snprintf(status, sizeof status, "%s/STATUS", P.dir);
    put(status, "failed worker\n");
    fh_plog_abort(&P, T);
    fh_plog_settle(&P, T + 60000);
    CHECK(!strcmp(file(status, 0), "failed worker\n") && !P.open_status[0], "a failure the supervisor wrote stays");
    to_rec();
    snprintf(status, sizeof status, "%s/STATUS", P.dir);
    put(status, "interrupted lease\n");
    live("ended", "", 1500, "");
    ticks(2);
    CHECK(P.state == FH_PLOG_FAILED && P.why == FH_PLOG_WHY_RUNNER && !W.paused,
          "an interrupted STATUS ends the run, not as saved (%d, %d)", P.state, P.why);
    begin_ready();
    W.free_mb = 0;
    ticks(6);
    CHECK(P.state == FH_PLOG_BLOCKED && !W.starts, "no space");
    begin_ready();
    for (int i = 0; i < 4; i++) fh_plog_key(&P, TG_UI_RIGHT, T, 5695, 20);
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    fh_plog_key(&P, TG_UI_LEFT, T, 5695, 20);
    CHECK(P.editing && P.draft.v[PH_GAIN] == 40 && P.options.v[PH_GAIN] == 41, "draft gain");
    fh_plog_key(&P, TG_UI_OK, T, 5695, 20);
    CHECK(!P.editing && P.options.v[PH_GAIN] == 40, "apply gain");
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

/* Map antennas through the Phase log: Skip through, nothing written without Save; Save writes the file of the levels'
 * source; in a log every phase is a line in marks.txt, outside one none */
static int count_files(const char *part) { int n = 0; for (int i = 0; i < W.n; i++) n += strstr(W.path[i], part) != NULL; return n; }
static void key(int k) { fh_plog_key(&P, k, T, 5695, 20); }
static void skip_all(void) {
    for (int i = 0; i < 12 && P.map.on && !P.map.summary; i++) { key(TG_UI_RIGHT); key(TG_UI_RIGHT); key(TG_UI_OK); }
}

static void test_map(void) {
    begin_ready();
    fh_plog_map_paths(&P, "/data", "/sess");
    key(TG_UI_RIGHT); key(TG_UI_RIGHT); key(TG_UI_OK);
    CHECK(P.map.on && P.map.src == FH_AMAP_SRC_LOG && P.map.nsteps == 10 && W.starts == 0, "Map starts from Ready on the radio log's levels");
    fh_plog_view v;
    fh_plog_view_of(&P, &v);
    CHECK(v.map.nbtn == 3 && !strcmp(v.map.btn[1], "Circular"), "ask about the transmitter before Still");
    key(TG_UI_RIGHT); key(TG_UI_OK);
    for (int i = 0; i < 6; i++) { key(TG_UI_RIGHT); key(TG_UI_OK); }
    CHECK(P.map.summary && P.map.rec[FH_MS_TILT_R].st == FH_MV_SKIP, "circular: covers only");
    skip_all();
    fh_plog_view_of(&P, &v);
    CHECK(v.map.summary && v.map.placed == 0 && v.map.nbtn == 1 && !strcmp(v.map.btn[0], "Redo"), "skipped through: only Redo");
    CHECK(!file("/data/antennas.txt", 0) && !file("/data/antennas-phase.txt", 0), "nothing written without Save");
    CHECK(count_files("/sess/antmap-") == 1, "the table in the session");
    key(TG_UI_OK);
    CHECK(P.map.on && !P.map.summary && P.map.step == FH_MS_STILL, "Redo");
    key(TG_UI_BACK);
    CHECK(!P.map.on && P.state == FH_PLOG_READY && !file("/data/antennas.txt", 0), "Back leaves Map, the screen stays, no file");
    CHECK(count_files("marks.txt") == 0, "no marks outside a log");

    key(TG_UI_RIGHT); key(TG_UI_RIGHT); key(TG_UI_OK);
    key(TG_UI_OK);
    skip_all();
    P.map.place[FH_SPOT_FOLD_L] = 2; P.map.conf[FH_SPOT_FOLD_L] = FH_MV_SURE;
    fh_plog_view_of(&P, &v);
    CHECK(v.map.nbtn == 2 && !strcmp(v.map.btn[0], "Save") && v.map.sel == 0, "Save offered and selected");
    key(TG_UI_OK);
    const char *f = file("/data/antennas.txt", 0);
    CHECK(f && strstr(f, "source log\nmade ") && strstr(f, " mhz 5695 width 20\nspot Fold_L -8.5 5 2 guess sure\n") && P.map_saves == 1 && P.map.saved,
          "Save wrote antennas.txt: %s", f ? f : "(none)");
    fh_plog_view_of(&P, &v);
    CHECK(v.map.nbtn == 1 && !strcmp(v.map.btn[0], "Redo"), "saved: Redo left");
    key(TG_UI_BACK);

    to_rec();
    fh_plog_map_paths(&P, "/data", "/sess");
    key(TG_UI_RIGHT); key(TG_UI_RIGHT); key(TG_UI_OK);
    CHECK(P.map.on && P.map.src == FH_AMAP_SRC_PHASE && P.map.nsteps == 11 && P.state == FH_PLOG_REC, "Map in a log: cov4's levels, with Sweep");
    key(TG_UI_RIGHT); key(TG_UI_OK);
    for (int i = 0; i < 3; i++) { live("recording", "", 2000 + i * 100, ""); ticks(1); }
    key(TG_UI_RIGHT); key(TG_UI_RIGHT); key(TG_UI_OK);
    char mp[400];
    snprintf(mp, sizeof mp, "%s/marks.txt", P.dir);
    f = file(mp, 0);
    CHECK(f && strstr(f, "mark 1 ") && strstr(f, " map still base\n") && strstr(f, " map fold_l base\n"), "a mark per phase: %s", f ? f : "(none)");
    for (int i = 0; i < 5; i++) { key(TG_UI_RIGHT); key(TG_UI_OK); }
    CHECK(P.map.step == FH_MS_SWEEP, "circular: still sweep during Phase");
    CHECK(P.marks == 0, "Map's marks are not the wearer's");
    live("ended", "", 3000, "");
    ticks(1);
    CHECK(!P.map.on && P.state == FH_PLOG_STOPPING, "the log ends: Map with it");
}

/* Axes check through the Phase log: from Ready and from Blocked, nothing written before Done, Done writes axes.txt */
static void test_axes(void) {
    begin_ready();
    fh_plog_map_paths(&P, "/data", "/sess");
    for (int i = 0; i < 3; i++) key(TG_UI_RIGHT);
    key(TG_UI_OK);
    CHECK(P.axes.on && P.axes.step == FH_AX_STILL && W.starts == 0, "Axes starts from Ready");
    for (int i = 0; i < 12 && !P.axes.summary; i++) { key(TG_UI_RIGHT); key(TG_UI_OK); }
    fh_plog_view v;
    fh_plog_view_of(&P, &v);
    CHECK(v.axes.summary && v.axes.nbtn == 2 && !strcmp(v.axes.btn[0], "Done") && !strcmp(v.axes.btn[1], "Wrong"), "skipped through: Done, Wrong");
    CHECK(!file("/data/axes.txt", 0), "nothing written before Done");
    key(TG_UI_BACK);
    CHECK(!P.axes.on && !file("/data/axes.txt", 0) && P.state == FH_PLOG_READY, "Back: nothing written, the screen stays");
    for (int i = 0; i < 3; i++) key(TG_UI_RIGHT);
    key(TG_UI_OK);
    for (int i = 0; i < 12 && !P.axes.summary; i++) { key(TG_UI_RIGHT); key(TG_UI_OK); }
    key(TG_UI_RIGHT);
    key(TG_UI_OK);
    const char *f = file("/data/axes.txt", 0);
    CHECK(f && strstr(f, "made ") && strstr(f, "rest skipped\n") && strstr(f, "arrow wrong\n") && !P.axes.on && P.axes_saves == 1,
          "Wrong writes axes.txt: %s", f ? f : "(none)");
    /* Blocked: Find, Map, Axes */
    W.perm = 0;
    ticks(6);
    CHECK(P.state == FH_PLOG_BLOCKED, "blocked");
    key(TG_UI_RIGHT); key(TG_UI_RIGHT); key(TG_UI_OK);
    CHECK(P.axes.on, "Axes from Blocked");
    fh_plog_attitude(&P, T, 10, 0, 0, 100, -90);
    CHECK(P.axes.have, "the attitude reaches it");
    key(TG_UI_BACK);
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

/* Map antennas drawn at every step and phase of a run against a simple wearer, and incremental frames equal a full redraw */
static void map_view(fh_plog_view *v, const fh_amap *m, const float L[4], float roll, int state) {
    *v = base_view();
    v->state = state;
    v->src_dbm = state != FH_PLOG_REC;
    memcpy(v->ant_db, L, sizeof v->ant_db);
    v->roll = roll;
    fh_amap_view_of(m, &v->map);
    v->nspots = fh_plog_spots("", v->spot, FH_SPOTS);
    for (int i = 0; i < FH_SPOT_N; i++) { v->spot[i].chain = v->map.place[i]; v->spot[i].known = v->map.conf[i] == FH_MV_SURE; }
}

static void test_map_screen(void) {
    static const int AT[FH_MS_COUNT] = { -1, 2, 3, -1, -1, 0, -1, -1, -1, -1, -1 };   /* the chain a cover takes */
    for (int src = 0; src < 2; src++) {
        static fh_amap m;
        uint64_t now = 1000;
        fh_amap_start(&m, src, now);
        fh_amap_key(&m, TG_UI_OK, now);
        int last = -1, shots = 0, step = -1, folded = 0;
        uint64_t t_act = 0, t_rel = 0;
        float roll = 0;
        static uint32_t inc[TG_UI_W * TG_UI_H];
        fh_hud_invalidate(&H);
        double t = 50;
        for (int i = 0; i < 4000 && !m.summary; i++) {
            now += 100;
            t += 0.1;
            if (m.step != step) { step = m.step; }
            if (m.phase == FH_MP_ACT && last != FH_MP_ACT) t_act = now;
            if (m.phase == FH_MP_RELEASE && last != FH_MP_RELEASE) t_rel = now;
            float L[4] = { -48, -51, -46, -53 };
            const int ph = m.phase;
            const int on = (ph == FH_MP_ACT && now - t_act > 1000) || ph == FH_MP_HOLD || (ph == FH_MP_RELEASE && now - t_rel < 500);
            if (on && AT[step] >= 0) { L[AT[step]] -= 12; if (step == FH_MS_NOSE) L[1] -= 12; }
            if (step == FH_MS_FOLD_DOWN && ph == FH_MP_ACT && now - t_act > 1000) { folded = 1; m.sel = 0; fh_amap_key(&m, TG_UI_OK, now); }
            if (step == FH_MS_UNFOLD && ph == FH_MP_ACT && now - t_act > 1000) { folded = 0; m.sel = 0; fh_amap_key(&m, TG_UI_OK, now); }
            if (folded) { L[2] -= 7; L[3] -= 7; }
            const float want = on && step == FH_MS_TILT_L ? -27 : on && step == FH_MS_TILT_R ? 27 : 0;
            roll += (want - roll) * 0.5f;
            const float law = 20 * log10f(tanf((45 + roll) * (float)M_PI / 180));
            L[0] += law / 2; L[1] -= law / 2;
            const fh_amap_in in = { { L[0], L[1], L[2], L[3] }, 1, 0, 0, roll, -95, 1, 0, 0, 0 };
            fh_amap_feed(&m, now, &in);
            fh_plog_view v;
            map_view(&v, &m, L, roll, src ? FH_PLOG_REC : FH_PLOG_READY);
            if (m.phase != last || m.summary) {
                char n[48];
                snprintf(n, sizeof n, "map-%s-%02d-%s-%s", src ? "phase" : "log", m.step + 1, FH_AMAP_STEP_KEY[m.step], FH_AMAP_PHASE_KEY[m.phase]);
                if (src == 0 || m.summary) check_shot(n, &v); else { fh_hud_invalidate(&H); frame(&v, t); }
                shots++;
                last = m.phase;
            } else frame(&v, t);
        }
        fh_plog_view v;
        float L[4] = { -48, -51, -46, -53 };
        map_view(&v, &m, L, 0, src ? FH_PLOG_REC : FH_PLOG_READY);
        CHECK(m.summary && m.place[FH_SPOT_FOLD_L] == 2 && m.place[FH_SPOT_FOLD_R] == 3, "the screen's run %d placed the folds (%d %d)", src,
              m.place[0], m.place[1]);
        CHECK(shots > 30, "%d of the run's phases drawn", shots);
        for (int i = 0; i < 30; i++) { t += 1.0 / 60; frame(&v, t); }
        memcpy(inc, H.cv.px, sizeof inc);
        fh_hud_invalidate(&H);
        frame(&v, t);
        int diff = 0;
        for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++) diff += inc[i] != H.cv.px[i];
        CHECK(diff == 0, "Map: incremental frames differ from a full redraw in %d pixels", diff);
        m.sel = 0;
        fh_amap_key(&m, TG_UI_RIGHT, now);
        map_view(&v, &m, L, 0, FH_PLOG_READY);
        check_shot(src ? "map-phase-summary-redo" : "map-log-summary-redo", &v);
    }
}

static void q_of(float yaw, float pitch, float roll, float q[4]) {
    const double cy = cos(yaw * M_PI / 360), sy = sin(yaw * M_PI / 360), cp = cos(pitch * M_PI / 360), sp = sin(pitch * M_PI / 360),
                 cr = cos(roll * M_PI / 360), sr = sin(roll * M_PI / 360);
    q[0] = (float)(cr * cp * cy + sr * sp * sy); q[1] = (float)(sr * cp * cy - cr * sp * sy);
    q[2] = (float)(cr * sp * cy + sr * cp * sy); q[3] = (float)(cr * cp * sy - sr * sp * cy);
}

/* Axes check drawn at every step and phase of a scripted run, the mark's arrow turning against the head, and
 * incremental frames equal a full redraw */
static void test_axes_screen(void) {
    static fh_axes x;
    uint64_t now = 1000;
    fh_axes_start(&x, now);
    float ty = 0, tp = 0, tr = 0, from = 0;
    uint64_t t_step = 0;
    double ts = 0, t = 80;
    int last = -1, shots = 0, ok_at = -1;
    static uint32_t inc[TG_UI_W * TG_UI_H];
    fh_hud_invalidate(&H);
    for (int i = 0; i < 20000 && !x.summary; i++) {
        now += 10; t += 0.01;
        const double s = i * 0.01;
        if (x.t_step != t_step) { t_step = x.t_step; ts = s; from = ty; ok_at = -1; }
        const double e = s - ts;
        float gp = 0, gr = 0, gy = ty;
        if (x.step == FH_AX_TILT_R || x.step == FH_AX_TILT_L) gr = e > 0.5 && e < 2 ? (x.step == FH_AX_TILT_R ? 30 : -30) : 0;
        if (x.step == FH_AX_UP || x.step == FH_AX_DOWN) gp = e > 0.5 && e < 2 ? (x.step == FH_AX_UP ? 30 : -30) : 0;
        if (x.step == FH_AX_TURN_R && e > 0.5) gy = 90;
        if (x.step == FH_AX_TURN_L && e > 0.5) gy = -90;
        if (x.step <= FH_AX_TURN_L) ty += (gy - ty) * 0.1f;
        if (x.step == FH_AX_ROUND_R || x.step == FH_AX_ROUND_L) {
            const float dir = x.step == FH_AX_ROUND_R ? 1 : -1;
            if ((ty - from) * dir < 360) ty += dir * 0.3f; else if (ok_at < 0) ok_at = i;
        }
        tp += (gp - tp) * 0.1f;
        tr += (gr - tr) * 0.1f;
        if (x.step == FH_AX_AIM && e > 0.5) { x.sel = 0; fh_axes_key(&x, TG_UI_OK, now); }
        else if ((x.step == FH_AX_ROUND_R || x.step == FH_AX_ROUND_L) && ok_at >= 0 && i - ok_at > 30) { x.sel = 0; fh_axes_key(&x, TG_UI_OK, now); }
        float yw = fmodf(ty + 540.0f, 360.0f) - 180;
        fh_axes_feed(&x, now, yw, tp, tr, 100);
        if (i % 2) continue;
        fh_plog_view v = base_view();
        v.state = FH_PLOG_READY; dbm(&v);
        v.yaw = yw; v.pitch = tp; v.roll = tr;
        fh_axes_view_of(&x, &v.axes);
        if (v.axes.mark) {
            float q[4];
            q_of(yw, tp, tr, q);
            const float wy = v.axes.mark_yaw * (float)M_PI / 180, u[3] = { cosf(wy), sinf(wy), 0 };
            fh_hud_rel(q, u, &v.mark_az, &v.mark_el);
        }
        const int ph = x.summary ? 100 : x.step * 10 + x.phase;
        if (ph != last) {
            char n[48];
            snprintf(n, sizeof n, "axes-%02d-%s-%s", x.step + 1, FH_AXES_STEP_KEY[x.step], FH_AXES_PHASE_KEY[x.phase]);
            check_shot(n, &v);
            shots++;
            last = ph;
        } else frame(&v, t);
    }
    CHECK(x.summary && shots >= 20, "the screen's axes run: %d shots, %s", shots, x.now);
    fh_plog_view v = base_view();
    v.state = FH_PLOG_READY; dbm(&v);
    fh_axes_view_of(&x, &v.axes);
    check_shot("axes-summary", &v);
    for (int i = 0; i < 30; i++) { t += 1.0 / 60; frame(&v, t); }
    memcpy(inc, H.cv.px, sizeof inc);
    fh_hud_invalidate(&H);
    frame(&v, t);
    int diff = 0;
    for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++) diff += inc[i] != H.cv.px[i];
    CHECK(diff == 0, "Axes: incremental frames differ from a full redraw in %d pixels", diff);

    /* the arrow fed with the mark: the head turns right, it turns left by as much; the head looks up, it points down */
    float q[4], az, el;
    const float u[3] = { 1, 0, 0 };
    q_of(30, 0, 0, q);
    fh_hud_rel(q, u, &az, &el);
    CHECK(fabsf(az + 30) < 0.01f && fabsf(el) < 0.01f, "head right 30: the mark at %.2f, %.2f", (double)az, (double)el);
    q_of(0, 20, 0, q);
    fh_hud_rel(q, u, &az, &el);
    CHECK(fabsf(az) < 0.01f && fabsf(el + 20) < 0.01f, "head up 20: the mark at %.2f, %.2f", (double)az, (double)el);
    /* rolling the head leaves a mark straight ahead where it is */
    q_of(0, 0, 25, q);
    fh_hud_rel(q, u, &az, &el);
    CHECK(fabsf(az) < 0.01f && fabsf(el) < 0.01f, "roll 25: the mark stays ahead (%.2f, %.2f)", (double)az, (double)el);
}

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
    v = base_view(); v.state = FH_PLOG_BLOCKED; v.why = FH_PLOG_WHY_HOLD; dbm(&v); v.yaw = -90;
    check_shot("10-blocked-analog", &v);
    v = base_view(); v.state = FH_PLOG_BLOCKED; v.why = FH_PLOG_WHY_SELINUX; dbm(&v);
    check_shot("11-blocked-laptop", &v);
    v = base_view(); v.state = FH_PLOG_FAILED; v.why = FH_PLOG_WHY_CARD; v.t_s = 388; v.size_mb = 85.0f; dbm(&v);
    check_shot("12-card-error", &v);
    for (int w = FH_PLOG_WHY_HOLD; w < FH_PLOG_WHY_COUNT; w++) {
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
    v.autorun = 1;
    v.arrow.sweep = 44.3f;
    check_shot("15-short", &v);
    int missing = 0;
    for (int i = 0; i < NTX; i++) missing |= !strcmp(TX[i].s, "1 deg left");
    CHECK(missing, "a short automatic log needs the missing degrees");
    v.arrow.sweep = 445;
    check_shot("15-no-fit", &v);
    for (int i = 0; i < NTX; i++) CHECK(strcmp(TX[i].s, "Sweep more"), "no sweep prompt after a turn");
    v.autorun = 0;
    v.arrow = (fh_phase_arrow){ 1, 72, 90, .91f, -40, .62f, 1, 0 };
    check_shot("16-bearing", &v);
    const uint32_t px = H.cv.px[362 * TG_UI_W + 1000];
    CHECK((px & 255) > 240 && ((px >> 8) & 255) > 200, "positive bearing points right");
    v.arrow = (fh_phase_arrow){ 1, 445.3f, 11, .3692f, -22, .3219f, -1, 1 };
    check_shot("17-ambiguous", &v);
    int low = 0;
    for (int i = 0; i < NTX; i++) low |= !strcmp(TX[i].s, "Low confidence");
    CHECK(low, "a full turn with two close peaks needs a confidence warning");

    fh_plog_live l;
    CHECK(!fh_plog_parse_live("seq=9\nsweep=445.3\nbearing=38.5,0.369,5.5,0.322\nsplit=10\nspread01=58\n", &l), "indoor snapshot");
    v.arrow = l.arrow;
    check_shot("18-rough", &v);
    int rough = 0, spread_high = 0, advice = 0;
    for (int i = 0; i < NTX; i++) {
        rough |= !strcmp(TX[i].s, "Rough");
        spread_high |= !strcmp(TX[i].s, "Spread");
        advice |= strstr(TX[i].s, "60") != NULL;
    }
    CHECK(rough && spread_high && advice, "repeatable close peaks need a rough sector and spread advice");
    v.arrow.best = 0;
    v.arrow.next = -90;
    check_shot("19-sector", &v);
    const uint32_t inside = H.cv.px[288 * TG_UI_W + 973];
    CHECK(inside != BG && H.cv.px[288 * TG_UI_W + 986] == BG, "rough sector spans about 15 degrees per side");
    CHECK(H.cv.px[362 * TG_UI_W + 900] != BG, "runner points left");
    const fh_hud_el *dial = &H.el[FH_EL_COUNT + FH_PL_MAP];
    int erased = 0;
    for (int i = 0; i < dial->nrect; i++) erased += dial->rect[i].w * dial->rect[i].h;
    CHECK(erased > 0 && erased < 155000, "bearing erases %d pixels including empty gutters", erased);
    test_map_screen();
    test_axes_screen();

    /* incremental frames equal a full redraw */
    static uint32_t inc[TG_UI_W * TG_UI_H];
    v = base_view(); v.state = FH_PLOG_REC;
    fh_hud_invalidate(&H);
    double t = 10;
    for (int i = 0; i < 240; i++, t += 1.0 / 60) {
        v.t_s = 100 + i / 60; v.yaw = (float)(40 * sin(t)); v.pitch = (float)(10 * sin(t * 0.7)); v.roll = (float)(8 * cos(t));
        v.arrow = (fh_phase_arrow){ i > 100, i * .5f, 35 - v.yaw, .91f, -40 - v.yaw, .62f, 1, 1 };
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
    t = 100;
    const int secs = 5;
    double ms = 1e9;
    /* the best of five runs: other tests running beside this one share the core's caches and clock */
    for (int run = 0; run < 5; run++) {
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &a0);
    for (int i = 0; i < 60 * secs; i++) {
        t += 1.0 / 60;
        v.t_s = 100 + i / 60;
        if (i % 6 == 0) v.arrow = (fh_phase_arrow){ 1, 70, 35 - v.yaw, .91f, -40 - v.yaw, .62f, 1, 1 };
        if (i % 6 == 0) { v.ant_db[i / 6 % 4] = -60.0f + (float)(i / 6 % 9); v.ph[i / 6 % 3] += 7; v.size_mb += 0.02f; }
        if (i % 3 == 0) { v.yaw = (float)(60 * sin(t)); v.pitch = (float)(2 * sin(t * 0.5)); v.roll = (float)(2 * cos(t * 0.4)); }   /* turning */
        frame(&v, t);
        for (int part = 0; part < FH_PL_PARTS; part++) if (H.el[FH_EL_COUNT + part].t_drawn == t) redraws[part]++;
    }
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &a1);
    ms = fmin(ms, ((a1.tv_sec - a0.tv_sec) * 1e3 + (a1.tv_nsec - a0.tv_nsec) * 1e-6) / secs);
    }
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
    printf("screen: %.2f ms of drawing per second of REC on this host (%.3f ms per 10 Hz frame)\n", ms, ms / 10);
    /* 0.35 alone on the laptop, 0.52 seen with the other tests running beside it */
    CHECK(ms / 10 < 0.8, "the Phase log costs %.2f ms a 10 Hz frame here; budget 0.8", ms / 10);
}

static int auto_tick(int seconds, int hunting, int quiet, int mhz, int bw) {
    const fh_auto_in in = { seconds, hunting, quiet, mhz, bw };
    T += 100;
    return fh_auto_due(&P.au, &in, T);
}

static int auto_wait(int seconds, int mhz, int bw) {
    for (int i = 0; i < 10 * TG_LIMIT_FOXHUNT_PHASE_AUTO_SETTLE_S + 5; i++)
        if (auto_tick(seconds, 1, 1, mhz, bw)) return 1;
    return 0;
}

static void auto_run(int mhz, int saved) {
    char path[400];
    CHECK(auto_wait(10, mhz, 20), "due on %d", mhz);
    const int starts = W.starts;
    const int why = fh_plog_auto(&P, T, 1, mhz, 20);
    fh_auto_began(&P.au, !why);
    CHECK(!why && P.state == FH_PLOG_STARTING && P.autorun && P.max_s == 10 && W.starts == starts + 1 && W.paused,
          "auto log starts (%d)", why);
    snprintf(path, sizeof path, "%s/options.txt", P.dir);
    const char *o = file(path, 0);
    CHECK(o && strstr(o, "phase_seconds=10\n") && strstr(o, "phase_auto=10\n") && strstr(o, "trigger=auto\n"),
          "options.txt of an auto log: %s", o ? o : "(none)");
    CHECK(!auto_tick(10, 1, 1, mhz, 20) && P.au.state == FH_AUTO_REC, "nothing due while it records");
    live("recording", "", 1000, "");
    ticks(1);
    CHECK(P.state == FH_PLOG_REC, "auto REC");
    fh_plog_view v;
    fh_plog_view_of(&P, &v);
    char now[96], hint[160];
    fh_screens_plog_lines(&v, now, sizeof now, hint, sizeof hint);
    CHECK(v.autorun && v.max_s == 600 && strstr(hint, "Automatic log"), "the screen says it is automatic: %s", hint);
    snprintf(path, sizeof path, "%s/STATUS", P.dir);
    if (saved) {
        live("ended", "", 10000, "");
        put(path, "done ok\n");
    } else {
        live("ended", "card", 400, "");
        put(path, "failed card\n");
    }
    ticks(2);
    CHECK(P.state == (saved ? FH_PLOG_SAVED : FH_PLOG_FAILED) && !W.paused, "auto log %s, the meter runs again",
          saved ? "saved" : "failed");
    fh_auto_ended(&P.au, P.state == FH_PLOG_SAVED);
    CHECK(P.au.state == (saved ? FH_AUTO_SAVED : FH_AUTO_FAILED), "auto state after the log");
}

static void test_auto(void) {
    begin_ready();
    CHECK(P.options.v[PH_AUTO] == 0 && fh_plog_auto(&P, T, 1, 5695, 20) == -1 && !W.starts, "off by default");
    CHECK(!auto_wait(0, 5695, 20) && P.au.state == FH_AUTO_NONE, "off: nothing due");
    CHECK(!auto_wait(10, 5695, 20) && P.au.state == FH_AUTO_NONE, "turned on while the channel is held: not this hold");
    P.options.v[PH_AUTO] = 10;

    CHECK(!auto_tick(10, 1, 1, 5740, 20) && P.au.state == FH_AUTO_WAIT, "a new channel waits first");
    for (int i = 0; i < 100; i++)
        CHECK(!auto_tick(10, 1, i % 20 != 19, 5740, 20),
              "a panel, a calibration or the Phase screen every 2 s holds it back");
    for (int i = 0; i < 100; i++)
        CHECK(!auto_tick(10, 0, 1, 5740, 20), "nothing while the radio is not held (the picker, a search)");
    CHECK(P.au.state == FH_AUTO_NONE, "not waiting without the radio");
    for (int i = 0; i < 10 * TG_LIMIT_FOXHUNT_PHASE_AUTO_SETTLE_S - 1; i++)
        CHECK(!auto_tick(10, 1, 1, 5740, 20), "settling");
    auto_run(5740, 1);
    const int starts = W.starts;
    CHECK(!auto_wait(10, 5740, 20), "saved: no second log on the channel");
    for (int i = 0; i < 5; i++) auto_tick(10, 0, 1, 5740, 20);
    CHECK(!auto_wait(10, 5740, 20) && W.starts == starts, "the same channel taken again: none");
    CHECK(!strcmp(fh_auto_key(P.au.state), "saved"), "the last result stays");

    auto_run(5740 + 40, 0);
    CHECK(!auto_wait(10, 5780, 20) && W.starts == starts + 1, "failed: no retry");
    for (int i = 0; i < 5; i++) auto_tick(10, 0, 1, 5780, 20);
    CHECK(!auto_wait(10, 5780, 20) && W.starts == starts + 1, "failed and taken again: no retry");

    CHECK(auto_wait(10, 5780, 10), "another width is another channel");
    CHECK(!fh_plog_auto(&P, T, 1, 5780, 10), "starts");
    fh_auto_began(&P.au, 1);
    live("recording", "", 1000, "");
    ticks(1);
    fh_plog_key(&P, TG_UI_RIGHT, T, 5780, 10);
    fh_plog_key(&P, TG_UI_OK, T, 5780, 10);
    CHECK(P.state == FH_PLOG_STOPPING && W.stops == 1, "Stop ends an auto log");
    char path[400];
    snprintf(path, sizeof path, "%s/STATUS", P.dir);
    live("ended", "", 1500, "");
    put(path, "done ok\n");
    ticks(2);
    fh_auto_ended(&P.au, P.state == FH_PLOG_SAVED);
    CHECK(P.state == FH_PLOG_SAVED && !auto_wait(10, 5780, 10) && W.starts == starts + 2,
          "stopped by hand: saved, no new log");

    CHECK(auto_wait(10, 5800, 20), "due on 5800");
    W.free_mb = TG_LIMIT_FOXHUNT_PHASE_MIN_FREE_MB - 1;
    int why = fh_plog_auto(&P, T, 1, 5800, 20);
    fh_auto_began(&P.au, !why);
    CHECK(why == FH_PLOG_WHY_FULL && P.au.state == FH_AUTO_SKIPPED && W.starts == starts + 2 && !W.paused,
          "a full card skips the log (%d)", why);
    W.free_mb = 5000;
    CHECK(!auto_wait(10, 5800, 20), "skipped: no retry when there is room again");

    CHECK(auto_wait(10, 5820, 20), "due on 5820");
    W.perm = 0;
    why = fh_plog_auto(&P, T, 1, 5820, 20);
    fh_auto_began(&P.au, !why);
    CHECK(why == FH_PLOG_WHY_SELINUX && P.au.state == FH_AUTO_SKIPPED && !W.paused, "enforcing SELinux skips the log");
    W.perm = 1;

    CHECK(auto_wait(10, 5840, 20) && !fh_plog_auto(&P, T, 1, 5840, 20), "5840 starts");
    fh_auto_began(&P.au, 1);
    fh_plog_abort(&P, T);
    fh_auto_ended(&P.au, P.state == FH_PLOG_SAVED);
    CHECK(P.state == FH_PLOG_FAILED && P.au.state == FH_AUTO_FAILED && !W.paused && !auto_wait(10, 5840, 20),
          "a lost radio: failed, no retry");

    CHECK(auto_wait(10, 5860, 20) && !fh_plog_auto(&P, T, 1, 5860, 20), "5860 starts");
    fh_auto_began(&P.au, 1);
    const int stops = W.stops;
    fh_plog_leave(&P, T);
    fh_auto_ended(&P.au, 0);
    CHECK(P.state == FH_PLOG_FAILED && P.au.state == FH_AUTO_FAILED && W.stops == stops && !W.paused &&
              !*file("/run/phase.run", 0),
          "leaving Fox Hunt ends the run and clears the run file; the supervisor closes the log when the lease goes");

    fh_plog_open(&P, T, 1);
    ticks(1);
    fh_plog_attitude(&P, T, -30, 0, 0, 100, -90);
    fh_plog_key(&P, TG_UI_OK, T, 5860, 20);
    snprintf(path, sizeof path, "%s/options.txt", P.dir);
    const char *o = file(path, 0);
    CHECK(P.state == FH_PLOG_STARTING && !P.autorun && P.max_s == 120 && o && strstr(o, "phase_seconds=120\n") &&
              strstr(o, "trigger=manual\n"),
          "a manual log keeps its own duration: %s", o ? o : "(none)");
    char text[24];
    fh_plog_abort(&P, T);
    fh_plog_panel_text(&P, text, sizeof text);
    CHECK(!strcmp(text, "Auto failed"), "the panel row: %s", text);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--fields")) {
        for (int i = 0; i < PH_COUNT; i++)
            printf("%s %d %d %d %d\n", phase_fields[i].key, phase_fields[i].initial, phase_fields[i].lo,
                   phase_fields[i].hi, phase_fields[i].step);
        return 0;
    }
    test_flow();
    test_auto();
    test_find();
    test_map();
    test_axes();
    tg_ui *ui = tg_ui_open("fh_plog_test");
    if (!ui) { printf("FAIL no tg_ui (TG_UI_FONTS)\n"); return 1; }
    test_screen(ui);
    tg_ui_close(ui);
    printf(fails ? "fh_plog_test: %d FAILED\n" : "fh_plog_test: all passed\n", fails);
    return fails != 0;
}
