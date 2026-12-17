// SPDX-License-Identifier: AGPL-3.0-or-later
/* The simulator writes a session (LVL, CHAN, IMU records, plus the engine's own BLK, EST, RING, POST and the commands
 * as KEY records) while the front end and the engine run live on it: Learn antennas with a beacon, then a hunt. A
 * second front end and engine replay the session's inputs and must reproduce its BLK and EST records bit for bit,
 * and the live estimate must find the transmitter. The recorder here is an in-memory stand-in for log/fh_log.c.
 * Usage: fh_replay_test [worlds] [hunt seconds] */
#include <glob.h>
#include <stdio.h>
#include "../engine/fh_calfile.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../engine/fh_engine.h"
#include "../engine/fh_front.h"
#include "../sim/fh_sim.h"

static int fails, warnings;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } else { printf("PASS "); printf(__VA_ARGS__); puts(""); } } while (0)

typedef struct { uint8_t *p; size_t n, cap; } vec;

static void vec_put(vec *v, int type, uint64_t t, const void *payload, int len) {
    if (type == FH_REC_TXT && len >= 16 && !memcmp(payload, "calibration made", 16)) warnings++;
    const size_t need = 11 + (size_t)len;
    if (v->n + need > v->cap) { v->cap = (v->cap + need) * 2; v->p = realloc(v->p, v->cap); }
    uint8_t *d = v->p + v->n;
    d[0] = (uint8_t)type; memcpy(d + 1, &t, 8); d[9] = (uint8_t)len; d[10] = (uint8_t)(len >> 8);
    memcpy(d + 11, payload, (size_t)len);
    v->n += need;
}

struct fh_log { vec *v; int flushes; };
fh_log *fh_log_open(const fh_log_opt *o, const char *build, const char *fw) { (void)o; (void)build; (void)fw; return NULL; }
const char *fh_log_session_dir(const fh_log *l) { (void)l; return NULL; }
void fh_log_put_at(fh_log *l, int type, uint64_t t, const void *payload, int len) { vec_put(l->v, type, t, payload, len); }
void fh_log_put(fh_log *l, int type, const void *payload, int len) { fh_log_put_at(l, type, 0, payload, len); }
void fh_log_raw(fh_log *l, const void *bytes, int len) { (void)l; (void)bytes; (void)len; }
void fh_log_flush(fh_log *l) { l->flushes++; }
void fh_log_stats(const fh_log *l, uint64_t *bytes, uint32_t drops[FH_REC_DROP_N], int *level) { (void)l; (void)bytes; (void)drops; (void)level; }
void fh_log_close(fh_log *l) { (void)l; }

typedef struct { fh_front f; fh_engine *e; fh_log log; uint32_t blocks; } pipe_t;

static void pipe_init(pipe_t *p, const fh_cfg *c, const char *cal_path, vec *out) {
    fh_front_init(&p->f, c->align_ms);
    p->e = fh_engine_new();
    fh_engine_init(p->e, c, cal_path);
    p->log.v = out; p->log.flushes = 0;
    fh_engine_set_log(p->e, &p->log);
    p->blocks = 0;
}

static void feed(pipe_t *p, int type, uint64_t t, const uint8_t *pl, int len) {
    (void)len;
    if (type == FH_REC_LVL) {
        fh_rec_lvl h; memcpy(&h, pl, sizeof h);
        static fh_s2w_level v[FH_REC_LVL_MAX];
        for (int i = 0; i < h.n; i++) { fh_rec_lvl_s s; memcpy(&s, pl + sizeof h + (size_t)i * sizeof s, sizeof s); v[i].tick = s.tick; memcpy(v[i].dbm, s.dbm, 4); }
        fh_front_levels(&p->f, v, h.n, h.t_read1_us);
    } else if (type == FH_REC_CHAN) {
        fh_rec_chan c; memcpy(&c, pl, sizeof c);
        fh_front_channel(&p->f, c.mhz, t);
    } else if (type == FH_REC_IMU) {
        for (int i = 0; i < pl[0]; i++) {
            fh_rec_imu_s s; memcpy(&s, pl + 1 + (size_t)i * sizeof s, sizeof s);
            const float q[4] = { s.q[0], s.q[1], s.q[2], s.q[3] };
            fh_front_imu(&p->f, s.seq, s.hub_t_us, s.mcu_us, q);
        }
    } else if (type == FH_REC_KEY) fh_engine_cmd(p->e, pl[0], 0);
    else return;
    fh_fblock b;
    while (fh_front_next(&p->f, &b)) { fh_engine_block(p->e, &b); p->blocks++; }
}

typedef struct { vec *ses; pipe_t *live; } ctx_t;
static void live_put(void *c, int type, uint64_t t, const void *payload, int len) {
    ctx_t *x = c;
    vec_put(x->ses, type, t, payload, len);
    feed(x->live, type, t, payload, len);
}
static void key(ctx_t *x, sim_session *ss, int cmd) {
    const fh_rec_key k = { (uint8_t)cmd, 0, 0 };
    live_put(x, FH_REC_KEY, ss->t0_us + (uint64_t)ss->ms * 1000, &k, sizeof k);
}

static int same_records(const vec *a, const vec *b, int type, int *count) {
    size_t i = 0, j = 0;
    *count = 0;
    for (;;) {
        while (i < a->n && a->p[i] != type) i += 11 + (a->p[i + 9] | a->p[i + 10] << 8);
        while (j < b->n && b->p[j] != type) j += 11 + (b->p[j + 9] | b->p[j + 10] << 8);
        if (i >= a->n || j >= b->n) return i >= a->n && j >= b->n;
        const size_t la = 11 + (a->p[i + 9] | a->p[i + 10] << 8), lb = 11 + (b->p[j + 9] | b->p[j + 10] << 8);
        if (la != lb || memcmp(a->p + i, b->p + j, la)) return 0;
        (*count)++;
        i += la; j += lb;
    }
}

static int cmpd(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

static void tilted_turn(int mode, int direction, int boost) {
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_engine *e = fh_engine_new();
    fh_engine_init(e, &cfg, NULL);
    fh_fblock b = { .valid = FH_FB_LVL, .mhz = 5695 };
    fh_hud_in in;
    const int ticks = !mode ? 1200 : boost ? 4800 : 2400;
    for (int i = -200; i <= ticks; i++) {
        const double pitch = (-14 + (i <= 2400 ? 0 : i <= 3600 ? -28 : 28)) * FH_PI / 360;
        const double yaw = direction * fmax(0, i) * 0.3 * FH_PI / 180;
        b.t_us = (uint64_t)(i + 300) * 10000;
        b.q[0] = cos(yaw / 2) * cos(pitch); b.q[1] = -sin(yaw / 2) * sin(pitch);
        b.q[2] = cos(yaw / 2) * sin(pitch); b.q[3] = sin(yaw / 2) * cos(pitch);
        b.mean_db[0] = -67 + 8 * cos(yaw) - 3 * sin(yaw) + boost;
        b.mean_db[1] = -60 + 12 * cos(yaw) + 3 * sin(yaw) + boost;
        b.mean_db[2] = -57 + 6 * cos(yaw) + 6 * sin(yaw) + boost;
        b.mean_db[3] = -62 - 5 * sin(yaw) + boost;
        fh_engine_block(e, &b);
        if (i == -50) fh_engine_cmd(e, mode ? FH_CMD_CAL_FULL : FH_CMD_CAL_START, 0);
        if (i == 0) fh_engine_cmd(e, FH_CMD_CAL_AIM, 0);
        if (i == 1100) {
            fh_engine_snapshot(e, &in);
            CHECK(in.cal.phase == FH_CAL_TURN && in.cal.progress < 1, "at 330 degrees Learn still takes looks (mode %d, +%d dB)", mode, boost);
        }
        if (mode && i == 2400) {
            fh_engine_snapshot(e, &in);
            CHECK(in.cal.want == FH_CAL_WANT_DOWN && in.cal.active, "after two turns at the aim pitch ask to look down (+%d dB)", boost);
        }
        if (i == 3600) {
            fh_engine_snapshot(e, &in);
            CHECK(in.cal.want == FH_CAL_WANT_UP && in.cal.active, "after the down turn ask to look up");
        }
    }
    fh_engine_snapshot(e, &in);
    int filled = 0;
    for (int i = 24; i < 48; i++) filled += in.cal.fill[i] == 1;
    CHECK(filled == 24, "all middle sectors filled (%d, mode %d, +%d dB)", filled, mode, boost);
    if (mode && boost) {
        CHECK(in.cal.verdict >= FH_CAL_USABLE && in.cal.progress == 1, "Full finishes after the up turn (grade %d)", in.cal.verdict);
    } else if (mode) {
        fh_engine_cmd(e, FH_CMD_CAL_END, 0);
        fh_engine_snapshot(e, &in);
        CHECK(in.cal.verdict < 0 && in.cal.why == FH_CAL_WHY_TURN, "one tilt is not a Full");
    } else {
        CHECK(in.cal.cover == 100 && in.cal.progress == 1 && in.cal.verdict == FH_CAL_ROUGH,
              "one turn finishes Quick with all sectors (%d), grade %d (+%d dB)", filled, in.cal.verdict, boost);
    }
    fh_engine_free(e);
}

static void steep_aim(void) {
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_engine *e = fh_engine_new();
    fh_engine_init(e, &cfg, NULL);
    fh_fblock b = { .valid = FH_FB_LVL, .mhz = 5695, .mean_db = { -37, -36, -40, -39 }, .q = { 1 } };
    fh_hud_in in;
    for (int i = 1; i <= 400; i++) {
        b.t_us = i * 10000;
        if (i == 300) fh_engine_cmd(e, FH_CMD_CAL_START, 0);
        if (i == 350) {
            fh_engine_snapshot(e, &in);
            CHECK(in.cal.hint == FH_CAL_HINT_CLOSE, "strong signal before aiming");
            b.q[0] = cos(8 * FH_PI / 180); b.q[2] = -sin(8 * FH_PI / 180);
        }
        if (i == 360) {
            fh_engine_snapshot(e, &in);
            CHECK(in.cal.hint == FH_CAL_HINT_STEEP, "warn before OK even with strong signal");
            fh_engine_cmd(e, FH_CMD_CAL_AIM, 0);
        }
        fh_engine_block(e, &b);
    }
    fh_engine_snapshot(e, &in);
    CHECK(in.cal.phase == FH_CAL_READY && in.cal.hint == FH_CAL_HINT_STEEP, "keep warning after refused OK");
    b.q[0] = 1; b.q[2] = 0; b.t_us += 10000;
    fh_engine_block(e, &b);
    fh_engine_snapshot(e, &in);
    CHECK(in.cal.hint == FH_CAL_HINT_CLOSE, "clear steep warning when level");
    fh_engine_free(e);
}

int main(int argc, char **argv) {
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_engine *e = fh_engine_new();
    fh_engine_init(e, &cfg, NULL);
    fh_fblock b = { .valid = FH_FB_LVL, .mhz = 5695, .mean_db = { -55, -56, -54, -50 } };
    for (int i = 1; i <= 1100; i++) {
        double yaw = i <= 20 ? 179 : i <= 40 ? -179 : -130;
        b.t_us = i * 10000;
        b.q[0] = cos(yaw * FH_PI / 360);
        b.q[3] = sin(yaw * FH_PI / 360);
        fh_engine_block(e, &b);
        if (i == 40 || i == 60 || i == 1100) {
            fh_hud_in in;
            fh_engine_snapshot(e, &in);
            CHECK(in.level_swept == (i == 60), "level yaw wraps and expires, block %d", i);
        }
    }
    fh_engine_free(e);
    steep_aim();
    for (int mode = 0; mode < 2; mode++) {
        tilted_turn(mode, 1, 0);
        tilted_turn(mode, -1, 15);
    }
    const int worlds = argc > 1 ? atoi(argv[1]) : 3;
    const double hunt_s = argc > 2 ? atof(argv[2]) : 20;
    const char *tmp = getenv("TMPDIR");
    char tdir[512];
    snprintf(tdir, sizeof tdir, "%s/fh_replay_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    char *d = mkdtemp(tdir);
    if (!d) { perror(tdir); return 1; }
    double errs[16], ring_errs[16];
    int nerr = 0;
    for (int wi = 0; wi < worlds && wi < 16; wi++) {
        const uint64_t seed = 500 + (uint64_t)wi;
        char cal_path[600];
        snprintf(cal_path, sizeof cal_path, "%s/cal-%d.txt", d, wi);
        fh_cfg cfg;
        fh_cfg_defaults(&cfg);
        cfg.noise_dbm = -96;
        cfg.align_ms = 0;
        vec ses = { 0 }, rep = { 0 };
        static pipe_t live, replay;
        pipe_init(&live, &cfg, cal_path, &ses);
        static sim_t head, w;
        static sim_session ss;
        sim_make_head(&head, seed, 1);
        sim_session_init(&ss, seed, 5695);
        ctx_t x = { &ses, &live };
        sim_truth tr;

        w = head;
        sim_scene(&w, seed * 31 + 5, SIM_STATIC, SIM_HEAD_STILL);
        for (int t = 0; t < 2000; t++) sim_session_step(&ss, &w, live_put, &x, &tr);
        key(&x, &ss, FH_CMD_CAL_FULL);
        w = head;
        sim_scene(&w, seed * 31 + 5, SIM_STATIC, SIM_HEAD_CAL);
        const uint64_t cal_t0 = ss.t0_us + (uint64_t)ss.ms * 1000;
        int aimed = 0;
        fh_hud_in hi;
        for (int t = 0; t < 52000; t++) {
            sim_session_step(&ss, &w, live_put, &x, &tr);
            if (!aimed) {
                fh_engine_snapshot(live.e, &hi);
                if (hi.t_us >= cal_t0) { key(&x, &ss, FH_CMD_CAL_AIM); aimed = 1; }
            }
        }
        fh_engine_snapshot(live.e, &hi);
        CHECK(!hi.cal.active && hi.cal.shown && hi.state == FH_ST_CAL && hi.cal.verdict >= FH_CAL_USABLE && hi.has_cal && access(cal_path, R_OK) == 0,
              "world %d: Learn antennas (Full): xerr %.0f deg split %.2f discr %.2f fb %.2f resid %.2f dB cover %.0f%% verdict %d, saved, shown", wi,
              hi.cal.xerr, hi.cal.split, hi.cal.discr, hi.cal.fb, hi.cal.resid, hi.cal.cover, hi.cal.verdict);
        key(&x, &ss, FH_CMD_CAL_CLOSE);

        w = head;
        sim_scene(&w, seed * 17 + 3, SIM_STATIC, SIM_HEAD_SCAN);
        key(&x, &ss, FH_CMD_MARK);
        const int total = (int)(hunt_s * 1000);
        for (int t = 0; t < total; t++) sim_session_step(&ss, &w, live_put, &x, &tr);
        fh_engine_snapshot(live.e, &hi);
        const double cd = cos(w.drift), sd = sin(w.drift);
        const fh_v3 want = fh_unit(fh_v(cd * tr.dir.x - sd * tr.dir.y, sd * tr.dir.x + cd * tr.dir.y, tr.dir.z));
        const double err = fh_angle(fh_v(hi.fix_u[0], hi.fix_u[1], hi.fix_u[2]), want) * 180 / FH_PI;
        double rerr = hi.ring_az_deg - fh_az(want) * 180 / FH_PI;
        while (rerr > 180) rerr -= 360;
        while (rerr < -180) rerr += 360;
        errs[nerr] = err; ring_errs[nerr] = fabs(rerr); nerr++;
        printf("     world %d: after %.0f s of hunting: error %.1f deg (sigma %.1f, conf %.0f, state %d), ring %.1f deg, %u blocks\n",
               wi, hunt_s, err, hi.sigma_deg, hi.conf, hi.state, fabs(rerr), live.blocks);
        CHECK(hi.mark_no >= 4 && live.log.flushes == hi.mark_no, "world %d: marks written and flushed (%u)", wi, hi.mark_no);

        pipe_init(&replay, &cfg, NULL, &rep);
        for (size_t i = 0; i < ses.n;) {
            const int type = ses.p[i], len = ses.p[i + 9] | ses.p[i + 10] << 8;
            uint64_t t; memcpy(&t, ses.p + i + 1, 8);
            feed(&replay, type, t, ses.p + i + 11, len);
            i += 11 + (size_t)len;
        }
        int nb = 0, ne = 0;
        const int sb = same_records(&ses, &rep, FH_REC_BLK, &nb), se = same_records(&ses, &rep, FH_REC_EST, &ne);
        CHECK(sb && se && nb > 500 && ne > 500 && replay.blocks == live.blocks,
              "world %d: replay reproduces %d BLK and %d EST records bit for bit (%u blocks)", wi, nb, ne, replay.blocks);
        fh_engine_free(live.e); fh_engine_free(replay.e);
        if (!wi) {
            pipe_init(&replay, &cfg, cal_path, &rep);
            warnings = 0;
            for (int i = 0; i < 4; i++) {
                fh_fblock block = { .mhz = i % 2 ? 5746 : 5320, .valid = FH_FB_NOIMU, .t_us = 500000 * (i + 1) };
                fh_engine_block(replay.e, &block);
            }
            CHECK(!warnings, "no calibration warning during stock search");
            fh_engine_held(replay.e, 5695);
            CHECK(!warnings, "no warning on the learned channel");
            fh_engine_held(replay.e, 5900);
            fh_engine_held(replay.e, 5900);
            CHECK(warnings == 1, "one warning on a mismatched hold");
            fh_engine_free(replay.e);
        }
        if (!wi) for (int open_air = 1; open_air >= 0; open_air--) {
            fh_calfile old = { .version = FH_CALFILE_VERSION, .order = 4, .freq_mhz = 5900, .grade = 2, .mode = 1,
                               .score = {3.95f, .68f, 5.49f, 10.72f, 62, 5} };
            if (!open_air) old.score = (fh_calscore){4.72f, .93f, 3.71f, 5.30f, 90, 5};
            char text[8192], got[8192], pattern[700];
            int n = fh_calfile_format(&old, text, sizeof text);
            FILE *f = fopen(cal_path, "wb");
            if (!f || n <= 0 || fwrite(text, 1, n, f) != (size_t)n || fclose(f)) return 1;
            rep.n = 0;
            cfg.environment = FH_ENV_INDOOR;
            pipe_init(&replay, &cfg, cal_path, &rep);
            for (size_t i = 0; i < ses.n;) {
                int len = ses.p[i + 9] | ses.p[i + 10] << 8;
                uint64_t t; memcpy(&t, ses.p + i + 1, 8);
                feed(&replay, ses.p[i], t, ses.p + i + 11, len);
                i += 11 + (size_t)len;
            }
            fh_engine_free(replay.e);
            snprintf(pattern, sizeof pattern, "%s.*-*.bak", cal_path);
            glob_t files = {0};
            glob(pattern, 0, NULL, &files);
            CHECK(files.gl_pathc == (size_t)!open_air, "only a replaced room file gets a dated backup (%zu)", files.gl_pathc);
            f = fopen(files.gl_pathc ? files.gl_pathv[0] : cal_path, "rb");
            CHECK(f && fread(got, 1, sizeof got, f) == (size_t)n && !memcmp(text, got, n), "original survives, open=%d", open_air);
            if (f) fclose(f);
            for (size_t j = 0; j < files.gl_pathc; j++) unlink(files.gl_pathv[j]);
            globfree(&files);
        }
        free(ses.p); free(rep.p);
        unlink(cal_path);
    }
    rmdir(d);
    qsort(errs, (size_t)nerr, sizeof *errs, cmpd);
    qsort(ring_errs, (size_t)nerr, sizeof *ring_errs, cmpd);
    CHECK(errs[nerr / 2] <= 18.5, "median error %.1f deg over %d worlds (README, static target, head sweeps: 9.2, p90 18.5)", errs[nerr / 2], nerr);
    CHECK(ring_errs[nerr / 2] <= 30, "median day-one ring error %.1f deg", ring_errs[nerr / 2]);
    puts(fails ? "fh_replay: FAILED" : "fh_replay: ok");
    return fails != 0;
}
