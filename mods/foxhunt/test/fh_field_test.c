// SPDX-License-Identifier: AGPL-3.0-or-later
/* Learn antennas on what the goggles recorded outdoors on 2026-12-10: three runs with a 25 mW beacon a few metres
 * away, all of which the first thresholds (tuned on the simulator) failed. The sessions' LVL, CHAN and IMU records go
 * through the front end and the engine; the commands are given here at the recorded times. Captures stay out of the
 * repository: the sessions are read from FH_FIELD_DIR (or the directory given), and the test is skipped without them.
 * Usage: fh_field_test [dir with 20261210-020210-6cc5 and 20261210-020813-ed1f] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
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
typedef struct { const char *name, *session; uint64_t start_us, aim_us, end_us; } run_t;

static const run_t RUNS[3] = {
    { "run 1", "20261210-020210-6cc5", 19861977052ull, 19873197065ull, 19927867136ull },
    { "run 2", "20261210-020210-6cc5", 19962167161ull, 19966377163ull, 20015977219ull },
    { "run 3", "20261210-020813-ed1f", 20342977530ull, 20347507535ull, 20388937573ull },
};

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
    CHECK(in.cal.verdict == -1 && in.cal.why == FH_CAL_WHY_TURN && !in.has_cal, "no turn: failed with Turn more (why %d, cover %.0f%%)", in.cal.why, in.cal.cover);

    snprintf(cal, sizeof cal, "%s/cal-away.txt", tdir);
    learn(dir, &RUNS[1], FH_CAL_QUICK, AWAY, cal, &in, NULL);
    CHECK(in.cal.verdict == -1 && in.cal.why == FH_CAL_WHY_FACE && !in.has_cal,
          "OK pressed with the drone behind: failed with Wrong way (why %d, fb %.1f dB, cover %.0f%%)", in.cal.why, in.cal.fb, in.cal.cover);

    /* a Quick never replaces a better Full; a Full replaces a Quick */
    snprintf(cal, sizeof cal, "%s/cal-0-0.txt", tdir);
    learn(dir, &RUNS[1], FH_CAL_FULL, AS_IS, cal, &in, NULL);
    if (in.cal.verdict >= in.cal_grade && in.cal.verdict > 0)
        CHECK(!in.cal.kept && in.cal_mode == FH_CAL_FULL, "a Full as good as the saved Quick replaces it");
    else CHECK(in.cal.verdict < 0 || in.cal.kept, "a Full worse than the saved Quick leaves it (verdict %d, saved grade %d)", in.cal.verdict, in.cal_grade);

    puts(fails ? "fh_field: FAILED" : "fh_field: ok");
    return fails != 0;
}
