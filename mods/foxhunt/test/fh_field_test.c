// SPDX-License-Identifier: AGPL-3.0-or-later
/* Learn antennas on what the goggles recorded outdoors on 2026-12-10: three runs with a 25 mW beacon a few metres
 * away, all of which the first thresholds (tuned on the simulator) failed. The sessions' LVL, CHAN and IMU records go
 * through the front end and the engine; the commands are given here at the recorded times. Captures stay out of the
 * repository: the sessions are read from FH_FIELD_DIR (or the directory given), and the test is skipped without them.
 * With fan-los-20261210-031233-b046 there as well (the goggles on an oscillating fan, the beacon 3.05 m away in line
 * of sight, the fan's base turned to six positions), a full circle stitched from those positions is learned too.
 * The drone switched off is in three recordings (the end of that session, ten minutes of fan-ed1f, and a fresh boot
 * next to this directory in goggles-20261210): Learn antennas must not start on any of them.
 * Usage: fh_field_test [dir with 20261210-020210-6cc5 and 20261210-020813-ed1f] */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../core/fh_math.h"
#include "../engine/fh_engine.h"
#include "../engine/fh_front.h"
#include "../log/fh_logread.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } else { printf("PASS "); printf(__VA_ARGS__); puts(""); } } while (0)

struct fh_log { int quiet; };
fh_log *fh_log_open(const fh_log_opt *o, const char *build, const char *fw) { (void)o; (void)build; (void)fw; return NULL; }
const char *fh_log_session_dir(const fh_log *l) { (void)l; return NULL; }
void fh_log_put_at(fh_log *l, int type, uint64_t t, const void *payload, int len) {
    (void)t;
    if (type == FH_REC_TXT && !l->quiet && len > 12 && !memcmp(payload, "calibration", 11)) printf("     %.*s\n", len, (const char *)payload);
}
void fh_log_put(fh_log *l, int type, const void *payload, int len) { fh_log_put_at(l, type, 0, payload, len); }
void fh_log_raw(fh_log *l, const void *bytes, int len) { (void)l; (void)bytes; (void)len; }
void fh_log_flush(fh_log *l) { (void)l; }
void fh_log_stats(const fh_log *l, uint64_t *bytes, uint32_t drops[FH_REC_DROP_N], int *level) { (void)l; (void)bytes; (void)drops; (void)level; }
void fh_log_close(fh_log *l) { (void)l; }

enum { AS_IS, DRONE_OFF, SCRAMBLED, STILL, AWAY, LOG_STOPS };
#define AWAY_US 9500000             /* run 2: the head is 200 degrees past the drone 9.5 s after the recorded start */
/* up_deg: how far below the horizon the head pointed at the recorded OK. Learn antennas now refuses an aim more than
 * 15 degrees off the horizon, so the runs are fed with the head's frame raised by that much (as if the goggles sat
 * that much higher on the face); as recorded they are refused. */
typedef struct { const char *name, *session; uint64_t start_us, aim_us, end_us; double up_deg; } run_t;

static const run_t RUNS[3] = {
    { "run 1", "20261210-020210-6cc5", 19861977052ull, 19873197065ull, 19927867136ull, 26 },
    { "run 2", "20261210-020210-6cc5", 19962167161ull, 19966377163ull, 20015977219ull, 27 },
    { "run 3", "20261210-020813-ed1f", 20342977530ull, 20347507535ull, 20388937573ull, 35 },
};
static int as_recorded;

static void raise(float q[4], double deg) {
    const double h = deg * FH_PI / 360, c = cos(h), sn = sin(h), w = q[0], x = q[1], y = q[2], z = q[3];
    q[0] = (float)(w * c - y * sn); q[1] = (float)(x * c - z * sn); q[2] = (float)(y * c + w * sn); q[3] = (float)(z * c + x * sn);
}

/* One Learn antennas run: opened at the recorded start, begun where the owner pressed OK, left to end by itself or
 * ended where the recorded run ended. how: the levels as recorded, replaced by noise (the drone off), with the four
 * antennas' readings shuffled every 300 ms (a signal that says nothing about direction), the head held where it
 * was at the start, the run begun late, with the drone behind, or the radio log ending as it did later that night
 * (DJI's log stopped at its file 99; the head tracker went on). */
static int learn(const char *dir, const run_t *r, int mode, int how, const char *cal_path, fh_hud_in *out, double *took_s) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, r->session);
    fh_logread *lr = fh_logread_open(path);
    if (!lr) return -1;
    static fh_front f;
    static fh_log log;
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_engine *e = fh_engine_new();
    fh_front_init(&f, cfg.align_ms);
    fh_engine_init(e, &cfg, cal_path);
    log.quiet = how != AS_IS;
    fh_engine_set_log(e, &log);
    int step = 0;
    uint64_t done_us = 0;
    float q_still[4] = { 1, 0, 0, 0 };
    fh_rec rec;
    static fh_s2w_level v[FH_REC_LVL_MAX];
    while (step < 3 && fh_logread_next(lr, &rec)) {
        const uint8_t *pl = rec.payload;
        if (rec.type == FH_REC_LVL) {
            fh_rec_lvl h; memcpy(&h, pl, sizeof h);
            if (how == LOG_STOPS && rec.t_us > r->start_us) continue;
            for (int i = 0; i < h.n; i++) {
                fh_rec_lvl_s s; memcpy(&s, pl + sizeof h + (size_t)i * sizeof s, sizeof s);
                v[i].tick = s.tick; memcpy(v[i].dbm, s.dbm, 4);
                if (how == DRONE_OFF && rec.t_us > r->start_us) for (int k = 0; k < 4; k++) v[i].dbm[k] = (int8_t)(-92 + (int)((s.tick * 7u + (unsigned)k * 3u) % 4u));
                if (how == SCRAMBLED) {
                    const unsigned rot = (unsigned)(rec.t_us / 300000) * 2654435761u >> 30;
                    for (int k = 0; k < 4; k++) v[i].dbm[k] = s.dbm[(k + rot) % 4];
                }
            }
            fh_front_levels(&f, v, h.n, h.t_read1_us);
        } else if (rec.type == FH_REC_CHAN) {
            fh_rec_chan c; memcpy(&c, pl, sizeof c);
            fh_front_channel(&f, c.mhz, rec.t_us);
        } else if (rec.type == FH_REC_IMU) {
            for (int i = 0; i < pl[0]; i++) {
                fh_rec_imu_s s; memcpy(&s, pl + 1 + (size_t)i * sizeof s, sizeof s);
                float q[4];
                memcpy(q, s.q, sizeof q);
                if (!as_recorded) raise(q, r->up_deg);
                if (how == STILL && rec.t_us > r->start_us) memcpy(q, q_still, sizeof q); else memcpy(q_still, q, sizeof q);
                fh_front_imu(&f, s.seq, s.hub_t_us, s.mcu_us, q);
            }
        } else continue;
        fh_fblock b;
        while (fh_front_next(&f, &b)) fh_engine_block(e, &b);
        fh_engine_snapshot(e, out);
        if (step == 0 && rec.t_us >= r->start_us) { fh_engine_cmd(e, mode == FH_CAL_FULL ? FH_CMD_CAL_FULL : FH_CMD_CAL_START, 0); step = 1; }
        else if (step == 1 && rec.t_us >= r->aim_us + (how == AWAY ? AWAY_US : 0)) { fh_engine_cmd(e, FH_CMD_CAL_AIM, 0); step = 2; }
        else if (step == 2 && out->cal.phase == FH_CAL_TURN && rec.t_us >= r->end_us) fh_engine_cmd(e, FH_CMD_CAL_END, 0);
        if (step == 2 && (!out->cal.active || rec.t_us > r->end_us + 1000000)) { done_us = rec.t_us; step = 3; }
    }
    fh_engine_snapshot(e, out);
    if (took_s) *took_s = done_us ? (done_us - r->aim_us) * 1e-6 : -1;
    fh_logread_close(lr);
    fh_engine_free(e);
    return 0;
}

static const char *const GRADE[] = { "failed", "rough", "usable", "good" };
static double blocks_up_deg;
static fh_fblock *blocks_of(const char *dir, const char *session, double t0, double t1, double creep_dps, int *count);

/* The first hunt outdoors (session 20261210-042439-3306 next to this directory in outdoor-20261210): two Quick runs 4 m
 * from a drone lying on the ground, aimed 36 and 38 degrees down, then a walk away, a look round and a straight walk
 * back at the drone. The arrow of that build stood 95 degrees off the nose for the 45 s of the walk back with a sigma
 * of 8. Truth: the aim at the spot (azimuth 116), the heading of the walk back afterwards (170). up_deg raises the
 * head's frame so that the runs are let through. Counts, once a second while hunting: the seconds the arrow was
 * shown, of those the ones over 60 degrees off, and the sweep's answers and how many were within 45. */
typedef struct { int refused, saved, shown, wrong, turn, sweep, sweep_ok, secs; } hunt_t;
static int outdoor(const char *dir, double up_deg, hunt_t *h) {
    static const struct { double t; int cmd; } KEYS[] = { { 87.34, FH_CMD_CAL_START }, { 95.40, FH_CMD_CAL_AIM }, { 116.27, FH_CMD_CAL_CLOSE },
        { 120.10, FH_CMD_CAL_START }, { 125.53, FH_CMD_CAL_AIM }, { 142.04, FH_CMD_CAL_CLOSE } };
    int n, k = 0;
    blocks_up_deg = up_deg;
    fh_fblock *b = blocks_of(dir, "../outdoor-20261210/20261210-042439-3306", 0, 312, 0, &n);
    blocks_up_deg = 0;
    memset(h, 0, sizeof *h);
    if (n < 20000) { free(b); return -1; }
    static fh_log log;
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_engine *e = fh_engine_new();
    fh_engine_init(e, &cfg, NULL);
    log.quiet = up_deg == 0;
    fh_engine_set_log(e, &log);
    fh_hud_in in;
    for (int i = 0; i < n; i++) {
        fh_engine_block(e, &b[i]);
        const double t = b[i].t_us * 1e-6;
        while (k < 6 && t >= KEYS[k].t) {
            if (KEYS[k].cmd == FH_CMD_CAL_CLOSE) {
                fh_engine_snapshot(e, &in);
                if (in.cal.phase == FH_CAL_TURN) fh_engine_cmd(e, FH_CMD_CAL_END, 0);
            }
            fh_engine_cmd(e, KEYS[k].cmd, 0);
            fh_engine_snapshot(e, &in);
            if (KEYS[k].cmd == FH_CMD_CAL_AIM) h->refused += in.cal.phase == FH_CAL_READY && in.cal.hint == FH_CAL_HINT_STEEP;
            if (KEYS[k].cmd == FH_CMD_CAL_CLOSE) h->saved += in.has_cal && in.cal.verdict > 0 && !in.cal.kept;
            k++;
        }
        if (t < 170 || i % 100) continue;
        fh_engine_snapshot(e, &in);
        double off = atan2(in.fix_u[1], in.fix_u[0]) * 180 / FH_PI - 170, soff = in.ring_az_deg - 170;
        while (off > 180) off -= 360;
        while (off < -180) off += 360;
        while (soff > 180) soff -= 360;
        while (soff < -180) soff += 360;
        const int arrow = in.state == FH_ST_FIX || in.state == FH_ST_STALE || in.state == FH_ST_NEAR;
        h->secs++;
        h->shown += arrow; h->wrong += arrow && fabs(off) > 60; h->turn += in.state == FH_ST_TURN;
        h->sweep += in.ring_quality > 0.05f; h->sweep_ok += in.ring_quality > 0.05f && fabs(soff) <= 45;
    }
    fh_engine_free(e);
    free(b);
    return 0;
}

/* The fan session. On that boot the head tracker's yaw crept 0.434 deg/s (the sweeps' centre, steady over 28 minutes;
 * 0.007 on the boot before, on the same fan). The creep is taken out here. Each span is one sweep there and back
 * (13 s, 82 degrees) at one position of the fan's base; the first starts where the head faces the beacon. */
#define LOS "fan-los-20261210-031233-b046"
#define LOS_CREEP_DPS 0.434
#define LOS_T0_S 225.0
#define LOS_REF_DEG 37.0
typedef struct { double t0, t1; } span;
static fh_fblock *los_b;
static int los_n;

/* a session's blocks from t0 to t1 (seconds of uptime), the tracker's creep taken out */
static fh_fblock *blocks_of(const char *dir, const char *session, double t0, double t1, double creep_dps, int *count) {
    char path[1024];
    snprintf(path, sizeof path, "%.900s/%s", dir, session);
    *count = 0;
    fh_logread *lr = fh_logread_open(path);
    if (!lr) return NULL;
    fh_fblock *out = NULL;
    int n = 0;
    static fh_front f;
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_front_init(&f, cfg.align_ms);
    int cap = 0;
    fh_rec rec;
    static fh_s2w_level v[FH_REC_LVL_MAX];
    while (fh_logread_next(lr, &rec)) {
        const uint8_t *pl = rec.payload;
        if (rec.type == FH_REC_LVL) {
            fh_rec_lvl h; memcpy(&h, pl, sizeof h);
            for (int i = 0; i < h.n; i++) { fh_rec_lvl_s s; memcpy(&s, pl + sizeof h + (size_t)i * sizeof s, sizeof s); v[i].tick = s.tick; memcpy(v[i].dbm, s.dbm, 4); }
            fh_front_levels(&f, v, h.n, h.t_read1_us);
        } else if (rec.type == FH_REC_CHAN) {
            fh_rec_chan c; memcpy(&c, pl, sizeof c);
            fh_front_channel(&f, c.mhz, rec.t_us);
        } else if (rec.type == FH_REC_IMU) {
            for (int i = 0; i < pl[0]; i++) {
                fh_rec_imu_s s; memcpy(&s, pl + 1 + (size_t)i * sizeof s, sizeof s);
                float q[4];
                memcpy(q, s.q, sizeof q);
                fh_front_imu(&f, s.seq, s.hub_t_us, s.mcu_us, q);
            }
        } else continue;
        fh_fblock b;
        while (fh_front_next(&f, &b)) {
            if (b.t_us < (uint64_t)(t0 * 1e6) || b.t_us > (uint64_t)(t1 * 1e6)) continue;
            if (n == cap) { cap = cap ? cap * 2 : 65536; out = realloc(out, (size_t)cap * sizeof b); }
            const double th = -creep_dps * FH_PI / 180 * (b.t_us * 1e-6 - LOS_T0_S) / 2, cw = cos(th), sz = sin(th);
            const double w = b.q[0], x = b.q[1], y = b.q[2], z = b.q[3];
            b.q[0] = (float)(cw * w - sz * z); b.q[1] = (float)(cw * x - sz * y); b.q[2] = (float)(cw * y + sz * x); b.q[3] = (float)(cw * z + sz * w);
            if (blocks_up_deg != 0) raise(b.q, blocks_up_deg);
            out[n++] = b;
        }
    }
    fh_logread_close(lr);
    *count = n;
    return out;
}

static int los_load(const char *dir) {
    los_b = blocks_of(dir, LOS, 0, 1e9, LOS_CREEP_DPS, &los_n);
    return los_n > 70000 ? 0 : -1;
}

/* Learn antennas opened on a stretch and OK pressed every 5 s. gain_db is added to the levels (floor_dbm: nothing
 * reads lower, the receiver's noise). Counts the runs that began, and how the wait for OK was labelled. */
typedef struct { int starts, ready, signal, far, heard, blocks, saved, no_signal, too_far; fh_hud_in in; } quiet_t;
static quiet_t press_ok(const fh_fblock *b, int n, float gain_db, float floor_dbm) {
    static fh_log log;
    quiet_t q;
    memset(&q, 0, sizeof q);
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_engine *e = fh_engine_new();
    fh_engine_init(e, &cfg, NULL);
    log.quiet = 1;
    fh_engine_set_log(e, &log);
    int turning = 0;
    for (int i = 0; i < n; i++) {
        fh_fblock x = b[i];
        if (gain_db != 0 && (x.valid & FH_FB_LVL)) for (int k = 0; k < 4; k++) x.mean_db[k] = fmaxf(x.mean_db[k] + gain_db, floor_dbm);
        fh_engine_block(e, &x);
        if (i == 300) fh_engine_cmd(e, FH_CMD_CAL_START, 0);
        if (i < 600) continue;
        fh_engine_snapshot(e, &q.in);
        if (!q.in.cal.active) {
            q.saved += q.in.cal.shown && q.in.cal.verdict > 0;
            q.no_signal += q.in.cal.shown && q.in.cal.verdict < 0 && q.in.cal.why == FH_CAL_WHY_SIGNAL;
            q.too_far += q.in.cal.shown && q.in.cal.verdict < 0 && q.in.cal.why == FH_CAL_WHY_FAR;
            fh_engine_cmd(e, FH_CMD_CAL_START, 0);
        } else if (q.in.cal.phase == FH_CAL_READY) {
            q.ready++;
            q.signal += q.in.cal.hint == FH_CAL_HINT_SIGNAL;
            q.far += q.in.cal.hint == FH_CAL_HINT_FAR;
            if (i % 500 == 0) fh_engine_cmd(e, FH_CMD_CAL_AIM, 0);
        }
        const int t = q.in.cal.active && q.in.cal.phase == FH_CAL_TURN;
        q.starts += t && !turning;
        turning = t;
        q.heard += q.in.state != FH_ST_SEARCH && q.in.state != FH_ST_LOST && q.in.state != FH_ST_CAL;
        q.blocks++;
    }
    fh_engine_free(e);
    return q;
}

static int los_at(double t_s) { int i = 0; while (i < los_n - 1 && los_b[i].t_us < (uint64_t)(t_s * 1e6)) i++; return i; }
static double los_yaw(int i) {
    const float *q = los_b[i].q;
    return atan2(2 * (q[1] * q[2] + q[0] * q[3]), 1 - 2 * (q[2] * q[2] + q[3] * q[3])) * 180 / FH_PI;
}

/* Learn antennas on the spans one after another as one turn, then the hunt on three later minutes at the first
 * position: off_deg is the arrow's median distance from where the head was aimed. */
static void los_learn(int mode, const char *cal_path, fh_hud_in *out, double *off_deg) {
    static fh_log log;
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    fh_engine *e = fh_engine_new();
    fh_engine_init(e, &cfg, cal_path);
    log.quiet = 0;
    fh_engine_set_log(e, &log);
    int ia = los_at(330);
    while (ia < los_n - 1 && fabs(los_yaw(ia) - LOS_REF_DEG) > 0.4) ia++;
    const double p1 = los_b[ia].t_us * 1e-6;
    const span sp[6] = { { p1, p1 + 13 }, { 916, 929 }, { 884, 897 }, { 853, 866 }, { 821, 834 }, { 760, 773 } };
    uint64_t t = 1000000000ull;
    for (int i = ia - 600; i < ia; i++) {
        fh_fblock b = los_b[i];
        b.t_us = t; t += 10000;
        fh_engine_block(e, &b);
        if (i == ia - 300) fh_engine_cmd(e, mode == FH_CAL_FULL ? FH_CMD_CAL_FULL : FH_CMD_CAL_START, 0);
    }
    int done = 0;
    for (int k = 0; k < 6 && !done; k++)
        for (int i = los_at(sp[k].t0), i1 = los_at(sp[k].t1); i <= i1 && !done; i++) {
            fh_fblock b = los_b[i];
            b.t_us = t; t += 10000;
            fh_engine_block(e, &b);
            if (!k && i == ia) fh_engine_cmd(e, FH_CMD_CAL_AIM, 0);
            fh_engine_snapshot(e, out);
            done = !out->cal.active;
        }
    if (!done) fh_engine_cmd(e, FH_CMD_CAL_END, 0);
    fh_engine_snapshot(e, out);
    *off_deg = 999;
    if (out->cal.verdict > 0) {
        static double off[256];
        int n = 0;
        fh_hud_in in;
        fh_engine_cmd(e, FH_CMD_CAL_CLOSE, 0);
        for (int i = los_at(420), i1 = los_at(600), k = 0; i <= i1; i++, k++) {
            fh_fblock b = los_b[i];
            b.t_us = t; t += 10000;
            fh_engine_block(e, &b);
            if (k < 600 || k % 100 || n >= 256) continue;
            fh_engine_snapshot(e, &in);
            double d = atan2(in.fix_u[1], in.fix_u[0]) * 180 / FH_PI - LOS_REF_DEG;
            while (d > 180) d -= 360;
            while (d < -180) d += 360;
            int j = n++;
            for (; j > 0 && off[j - 1] > d; j--) off[j] = off[j - 1];
            off[j] = d;
        }
        if (n) *off_deg = off[n / 2];
    }
    fh_engine_free(e);
}

int main(int argc, char **argv) {
    char dflt[1024];
    const char *home = getenv("HOME"), *dir = argc > 1 ? argv[1] : getenv("FH_FIELD_DIR");
    if (!dir || !*dir) { snprintf(dflt, sizeof dflt, "%s/git/ai/foxhunt-research/hw/sessions/field-20261210", home ? home : "."); dir = dflt; }
    char probe[1100];
    snprintf(probe, sizeof probe, "%s/%s/fh-000.fhl", dir, RUNS[0].session);
    if (access(probe, R_OK)) { printf("SKIP: no field sessions under %s\nfh_field: skipped\n", dir); return 0; }

    const char *tmp = getenv("TMPDIR");
    char tdir[512];
    snprintf(tdir, sizeof tdir, "%s/fh_field_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(tdir)) { perror(tdir); return 1; }
    char cal[600];
    static fh_hud_in in;
    double took;
    as_recorded = 1;
    for (int i = 0; i < 3; i++) {
        snprintf(cal, sizeof cal, "%s/cal-steep-%d.txt", tdir, i);
        if (learn(dir, &RUNS[i], FH_CAL_QUICK, AS_IS, cal, &in, &took)) continue;
        CHECK(in.cal.active && in.cal.phase == FH_CAL_READY && !in.has_cal && access(cal, R_OK) != 0,
              "%s as recorded, aimed %.0f degrees down: OK does not start it (hint %d)", RUNS[i].name, RUNS[i].up_deg, in.cal.hint);
    }
    as_recorded = 0;
    for (int i = 0; i < 3; i++)
        for (int mode = FH_CAL_QUICK; mode <= FH_CAL_FULL; mode++) {
            snprintf(cal, sizeof cal, "%s/cal-%d-%d.txt", tdir, i, mode);
            if (learn(dir, &RUNS[i], mode, AS_IS, cal, &in, &took)) { CHECK(0, "%s: session %s read", RUNS[i].name, RUNS[i].session); continue; }
            const int g = in.cal.verdict > 0 ? in.cal.verdict : 0;
            printf("     %s %s: %s after %.0f s (why %d): xerr %.0f deg split %.2f discr %.2f fb %.1f resid %.2f dB cover %.0f%%\n", RUNS[i].name,
                   mode ? "Full" : "Quick", GRADE[g], took, in.cal.why, in.cal.xerr, in.cal.split, in.cal.discr, in.cal.fb, in.cal.resid, in.cal.cover);
            if (mode == FH_CAL_QUICK && i < 2) {
                CHECK(g == FH_CAL_ROUGH && in.has_cal && in.cal_grade == g && in.cal.shown && access(cal, R_OK) == 0 && took > 8 && took < 60,
                      "%s: a Quick ends by itself after %.0f s and saves a calibration (%s)", RUNS[i].name, took, GRADE[g]);
                CHECK(in.cal.xerr <= 15 && in.cal.resid > 4, "%s: the hold-out error is %.0f degrees though one look scatters %.1f dB", RUNS[i].name, in.cal.xerr, in.cal.resid);
            }
            if (mode == FH_CAL_QUICK && i == 2)
                CHECK(g || in.cal.why == FH_CAL_WHY_TURN, "%s (the head stood for 15 s, then spun): a calibration or Turn more (%s, why %d)", RUNS[i].name, GRADE[g], in.cal.why);
            if (mode == FH_CAL_FULL)
                CHECK(g || in.cal.why == FH_CAL_WHY_TURN, "%s: a Full on about two turns in one band: a calibration or Turn more (%s, why %d)", RUNS[i].name, GRADE[g], in.cal.why);
        }

    snprintf(cal, sizeof cal, "%s/cal-off.txt", tdir);
    learn(dir, &RUNS[0], FH_CAL_QUICK, DRONE_OFF, cal, &in, NULL);
    CHECK(in.cal.active && in.cal.phase == FH_CAL_READY && in.cal.hint == FH_CAL_HINT_SIGNAL && !in.has_cal,
          "the drone off: the run does not start and says so (phase %d, hint %d)", in.cal.phase, in.cal.hint);
    learn(dir, &RUNS[0], FH_CAL_QUICK, LOG_STOPS, cal, &in, NULL);
    CHECK(in.cal.active && in.cal.phase == FH_CAL_READY && in.cal.hint == FH_CAL_HINT_RADIO && !in.has_cal,
          "the radio log stops: the run does not start and blames the radio, not the drone (phase %d, hint %d)", in.cal.phase, in.cal.hint);
    snprintf(cal, sizeof cal, "%s/cal-scr.txt", tdir);
    learn(dir, &RUNS[1], FH_CAL_QUICK, SCRAMBLED, cal, &in, NULL);
    CHECK(in.cal.verdict == -1 && !in.has_cal && access(cal, R_OK) != 0,
          "levels that say nothing about direction: failed (why %d, xerr %.0f split %.2f discr %.2f)", in.cal.why, in.cal.xerr, in.cal.split, in.cal.discr);
    snprintf(cal, sizeof cal, "%s/cal-still.txt", tdir);
    learn(dir, &RUNS[1], FH_CAL_QUICK, STILL, cal, &in, NULL);
    CHECK(in.cal.verdict == -1 && in.cal.why == FH_CAL_WHY_TURN && !in.has_cal && in.cal.progress == 0,
          "no turn: failed with Turn more, and the progress never left 0 (why %d, cover %.0f%%, progress %.0f%%)", in.cal.why, in.cal.cover, in.cal.progress * 100);

    snprintf(cal, sizeof cal, "%s/cal-away.txt", tdir);
    learn(dir, &RUNS[1], FH_CAL_QUICK, AWAY, cal, &in, NULL);
    CHECK(in.cal.verdict == -1 && (in.cal.why == FH_CAL_WHY_FACE || in.cal.why == FH_CAL_WHY_TURN) && !in.has_cal && in.cal.fb < 0,
          "OK pressed with the drone behind: nothing saved, Wrong way or Turn more (why %d, fb %.1f dB, cover %.0f%%)", in.cal.why, in.cal.fb, in.cal.cover);

    /* a Quick never replaces a better Full; a Full replaces a Quick */
    snprintf(cal, sizeof cal, "%s/cal-0-0.txt", tdir);
    learn(dir, &RUNS[1], FH_CAL_FULL, AS_IS, cal, &in, NULL);
    if (in.cal.verdict >= in.cal_grade && in.cal.verdict > 0)
        CHECK(!in.cal.kept && in.cal_mode == FH_CAL_FULL, "a Full as good as the saved Quick replaces it");
    else CHECK(in.cal.verdict < 0 || in.cal.kept, "a Full worse than the saved Quick leaves it (verdict %d, saved grade %d)", in.cal.verdict, in.cal_grade);

    static const struct { const char *what, *session; double t0, t1; } OFF[3] = {
        { "after a drone at 3 m, on the fan and then a desk", "../goggles-20261210/FOXHUNT/20261210-031233-b046", 1400, 2290 },
        { "ten minutes on a desk", "fan-ed1f", 20450, 21040 },
        { "a fresh boot", "../goggles-20261210/still-boot-20261210-035228-8c34-to293s", 125, 293 },
    };
    for (int i = 0; i < 3; i++) {
        int n;
        fh_fblock *b = blocks_of(dir, OFF[i].session, OFF[i].t0, OFF[i].t1, 0, &n);
        if (n < 10000) { printf("SKIP: no %s under %s\n", OFF[i].session, dir); free(b); continue; }
        quiet_t q = press_ok(b, n, 0, 0);
        /* some other radio held -76 dBm for 2 s once in the first recording: Too far for 0.4 s of 15 minutes */
        CHECK(q.starts == 0 && q.far * 1000 <= q.ready && q.signal + q.far == q.ready && q.heard == 0,
              "the drone off, %s (%d s): OK pressed %d times starts %d runs; Turn the drone on %.2f%% of the wait, Too far %.2f%%; the hunt hears a signal in %d blocks",
              OFF[i].what, n / 100, q.ready / 500, q.starts, 100.0 * q.signal / q.ready, 100.0 * q.far / q.ready, q.heard);
        if (!i) {
            int m = 0;
            while (m < n && b[m].t_us < 1890000000ull) m++;
            q = press_ok(b, m, 20, -127);
            CHECK(q.starts > 0 && q.saved == 0 && q.no_signal == q.starts - (q.in.cal.active && q.in.cal.phase == FH_CAL_TURN),
                  "the same noise 20 dB up, as a receiver with its gain stuck would read it, on the fan: %d runs start, none saves, %d end with No signal",
                  q.starts, q.no_signal);
        }
        free(b);
    }

    hunt_t h;
    if (outdoor(dir, 0, &h)) printf("SKIP: no outdoor-20261210 next to %s\n", dir);
    else {
        CHECK(h.refused == 2 && h.saved == 0, "the outdoor run as recorded, aimed 38 and 36 degrees down at a drone 4 m away: both starts refused with Too steep (%d), nothing saved", h.refused);
        CHECK(h.sweep * 10 >= h.secs * 7 && h.sweep_ok * 10 >= h.sweep * 8,
              "and without a calibration the level against the head's yaw answers in %d of %d s of the walk, within 45 degrees of the drone in %d", h.sweep, h.secs, h.sweep_ok);
        outdoor(dir, 37, &h);
        CHECK(h.saved == 2 && h.shown * 2 >= h.secs && h.wrong * 10 <= h.shown,
              "the same with the head's frame raised 37 degrees: both Quick runs save, and in the walk the arrow is shown %d of %d s and is over 60 degrees off in %d (Turn head for %d s)",
              h.shown, h.secs, h.wrong, h.turn);
    }

    if (los_load(dir)) printf("SKIP: no %s under %s\n", LOS, dir);
    else {
        double off;
        snprintf(cal, sizeof cal, "%s/cal-los.txt", tdir);
        los_learn(FH_CAL_QUICK, cal, &in, &off);
        CHECK(in.cal.verdict == FH_CAL_ROUGH && in.has_cal && in.cal.xerr <= 15 && access(cal, R_OK) == 0,
              "the fan in line of sight, six positions as one turn: a Quick saves (%s, xerr %.0f deg split %.2f discr %.2f fb %.1f resid %.2f dB cover %.0f%%)",
              GRADE[in.cal.verdict > 0 ? in.cal.verdict : 0], in.cal.xerr, in.cal.split, in.cal.discr, in.cal.fb, in.cal.resid, in.cal.cover);
        CHECK(fabs(off) <= 20, "and three other minutes at the first position point %+.0f degrees from the aim", off);
        snprintf(cal, sizeof cal, "%s/cal-los-full.txt", tdir);
        los_learn(FH_CAL_FULL, cal, &in, &off);
        CHECK(in.cal.verdict == -1 && in.cal.why == FH_CAL_WHY_TURN && access(cal, R_OK) != 0,
              "a fan does not look up or down: a Full on the same turn says Turn more (why %d, cover %.0f%%)", in.cal.why, in.cal.cover);
        /* the same beacon as from further away: 32 dB down it is weak, 50 dB down it is under the noise */
        const int i0 = los_at(420), n = los_at(600) - i0;
        quiet_t q = press_ok(los_b + i0, n, -32, -92);
        CHECK(q.far > q.ready * 9 / 10 && q.signal < q.ready / 20 && q.saved == 0 && q.too_far > 0 && q.no_signal == 0,
              "the beacon 32 dB weaker: Too far %.0f%% of the wait (Turn the drone on %.0f%%), %d runs, %d end Too far, none saves", 100.0 * q.far / q.ready,
              100.0 * q.signal / q.ready, q.starts, q.too_far);
        q = press_ok(los_b + i0, n, -50, -92);
        CHECK(q.starts == 0 && q.signal == q.ready, "the beacon 50 dB weaker: Turn the drone on, no run (%d starts)", q.starts);
    }

    puts(fails ? "fh_field: FAILED" : "fh_field: ok");
    return fails != 0;
}
