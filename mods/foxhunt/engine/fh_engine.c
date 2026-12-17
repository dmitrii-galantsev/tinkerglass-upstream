// SPDX-License-Identifier: AGPL-3.0-or-later
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "fh_engine.h"
#include "tg_foxhunt_contract.h"
#include "fh_calfile.h"
#include "../core/fh_cal.h"
#include "../core/fh_est.h"
#include "../core/fh_range.h"
#include "../core/fh_ring.h"

#define EST_EVERY 10                /* blocks: EST at 10 Hz */
#define RING_EVERY 50
#define POST_EVERY 100
#define SIGNAL_DB 12                /* the strongest antenna this far over the noise for 2 s: a transmitter. With nobody
                                     * transmitting the strongest antenna's 10th percentile over 2 s was -95 to -90 dBm
                                     * on fresh boots, -84 after a drone at 3 m (the floor stays up), -76 at worst */
#define SUS_N 200
#define SUS_MIN 50
#define SUS_EVERY 10
#define LOST_US 2000000
#define FIX_IN_DEG 40
#define FIX_OUT_DEG 50
#define NEAR_IN_M 3
#define NEAR_OUT_M 4.5
#define SUSPECT_DB 3
#define SUSPECT_S 30
#define CAL_STEP 4                  /* blocks between looks: 40 ms, a third of a fade while turning */
#define CAL_CELL_LOOKS 0.5f         /* one pass over a 15 degree cell gives it about one look */
#define CAL_LEVEL_LOOKS 1.5f        /* Full: the level band wants more than one pass */
#define CAL_QUICK_PITCH 25          /* Quick learns one band: the head stays this near the pitch it started at */
#define CAL_RATE_MAX 60             /* deg/s: faster, and the lag between levels and attitude smears the cells */
#define CAL_QUICK_CELLS 24
#define CAL_FULL_CELLS 52           /* the level band, and 14 cells of each other band */
#define CAL_FULL_DONE 47
#define CAL_QUICK_US 90000000ull
#define CAL_FULL_US 240000000ull
#define CAL_SHOW_US 60000000ull
#define CAL_FAR_DB 20               /* the strongest antenna this far over the noise, or its fades reach the floor */
#define CAL_AIM_PITCH 15            /* degrees: a beacon further off the horizon than this (4 m away on the ground is 25
                                     * to 38 down) teaches a tilted cone that says nothing about a level head */
#define SWEEP_N 200                 /* the level against the head's yaw, 10 a second: the last 20 s */
#define SWEEP_S 20.0
#define SWEEP_MIN_N 80
#define SWEEP_MIN_BINS 6            /* of twelve 30 degree bins of yaw */
#define SWEEP_MIN_DB 1.5
#define SWEEP_HOLD_US 30000000      /* how long an answer stands in for a head that has stopped turning */
#define SWEEP_FRESH_US 10000000     /* how long it vouches for the calibrated arrow */
#define SWEEP_AGREE_DEG 55          /* the calibrated arrow within this of it is believed; */
#define SWEEP_DISAGREE_DEG 75       /* beyond this it is not, and the sweep's bearing is shown instead */
#define SWEEP_SIGMA_DEG 35
enum { FH_SHOWN_CAL, FH_SHOWN_SWEEP, FH_SHOWN_NONE };
#define CAL_FOLLOW_DB 1.5           /* each antenna against the mean of the four, averaged per 15 degree sector, rms over
                                     * the sectors: 2.5 to 4.6 dB with a beacon, 0.4 to 0.8 with none (a fan, 2026-12-10) */
#define CAL_FOLLOW_SECTORS 5
#define CAL_FOLLOW_LOOKS 40
#define CAL_NEAR_M 3
#define CAL_HINT_US 1000000
#define CAL_RADIO_US 1000000        /* no levels this long is the radio log's trouble, not a gap */
#define LAG_RATE_DPS 10
#define LAG_TIMEOUT_US 90000000

struct fh_engine {
    fh_cfg cfg, cfg_next;
    fh_log *log;
    char cal_path[512];
    fh_pattern pat;
    fh_est est;
    fh_cal cal;
    fh_calfile cf;
    int has_cal, cal_loaded;
    char cal_text[8192]; int cal_text_n;
    char cal_why[96];

    fh_ring ring; uint16_t ring_looks[FH_RING_N];
    fh_ring_fix ring_fix;
    /* sweep: the day-one bearing. agree: 1 the calibrated arrow matched it, 0 it did not, -1 nothing to hold it against */
    struct { double t[SWEEP_N]; float yaw[SWEEP_N], db[SWEEP_N]; uint32_t n; double acc; int nacc;
             int valid; double az_deg, amp_db, resid_db, quality; uint64_t us; } sw;
    int agree, shown;
    struct { fh_v3 dir; double sigma_deg, conf; } show;        /* what the arrow gets */
    fh_range_cfg rc;

    fh_fblock last; int have_last;
    fh_r3 R; int have_R; uint64_t att_us;
    double yaw_prev, yaw_rate; int have_yaw;
    uint64_t lvl_us, sig_us;
    struct { float v[SUS_N]; uint32_t n; float db; } sus;      /* the strongest antenna's last 2 s and their 10th percentile */
    uint8_t src_state;
    int mhz, held_mhz;
    int state, had_fix;
    uint8_t last_mask; int have_mask;
    uint32_t blocks;

    float ant_db[4], level_db, peak_db, z[4]; uint64_t peak_us;
    float hist[200]; uint32_t hist_n;
    int8_t trend;
    float dist_m, dist_f; uint8_t band;

    fh_fix fix; int have_fix;
    float alt_u[3], heat_az[FH_RING_N], innov[4], innov_avg[4];
    uint8_t suspect[4];

    fh_rec_blk_s blk[EST_EVERY]; int nblk;

    uint16_t mark_no; uint64_t mark_us; int marked;
    int lag_ms;

    struct {
        int active, shown, phase, mode, verdict, why, hint, want, kept, nb, n_front, n_back, done, flat;
        uint32_t n_ok, n_nosig, n_fast;
        uint64_t t0, t_done, hint_us;
        fh_r3 aim;
        double aim_el;
        float looks[72], beacon_az, beacon_el, rate_dps, resid, split, discr, fb, cover, xerr, lvl, near_m, follow;
        float rel[24][FH_ANT]; uint16_t rel_n[24];             /* every block of the turn, by sector: antenna minus the mean of four */
        double front_db, back_db, looks_sum;
        double lobe[9];                                        /* sums for level = a + c cos(az) + d sin(az), az the beacon's in the head frame */
        fh_r3 R_prev;
    } cr;
    struct { int active; uint64_t t0; fh_ring ring[2]; double w[2]; int n[2]; } lc;
};

static void put(fh_engine *e, int type, const void *p, int len) {
    if (e->log) fh_log_put_at(e->log, type, e->have_last ? e->last.t_us : 0, p, len);
}

static void txt(fh_engine *e, const char *fmt, ...) {
    char s[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    put(e, FH_REC_TXT, s, n < (int)sizeof s ? n : (int)sizeof s - 1);
}

static void mark(fh_engine *e, int kind) {
    fh_rec_mark m = { ++e->mark_no, (uint8_t)kind, { 1, 0, 0, 0 }, { 0 } };
    if (e->have_last) {
        memcpy(m.q, e->last.q, sizeof m.q);
        for (int i = 0; i < 4; i++) m.block_cdb[i] = (int16_t)lroundf(e->last.mean_db[i] * 100);
    }
    put(e, FH_REC_MARK, &m, sizeof m);
    if (e->log) fh_log_flush(e->log);
    e->mark_us = e->have_last ? e->last.t_us : 0;
    e->marked = 1;
}

static fh_r3 q2r(const float q[4]) {
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    fh_r3 r = { { 1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y),
                  2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
                  2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y) } };
    return r;
}

static double wrap180(double d) { while (d > 180) d -= 360; while (d < -180) d += 360; return d; }

static void est_setup(fh_engine *e) {
    float noise[FH_ANT];
    for (int i = 0; i < FH_ANT; i++) noise[i] = (float)e->cfg.noise_dbm;
    fh_est_init(&e->est, &e->pat, noise);
    e->est.front = 1;
    e->est.quant_var_db2 = (float)FH_QUANT_VAR_DB2;
    e->est.moving = e->cfg.target == FH_TARGET_MOVING;
    if (e->cfg.expert) { e->est.rho[0] = 0.02f; e->est.rho[1] = 0.05f; e->est.rho[2] = 0.2f; }
    e->have_fix = 0;
    e->agree = -1;
    memset(e->innov_avg, 0, sizeof e->innov_avg);
    memset(e->suspect, 0, sizeof e->suspect);
}

static void range_setup(fh_engine *e) {
    e->rc = fh_range_default();
    if (e->cfg.tx_power_mw > 0) { e->rc.ptx_dbm = 10 * fh_m_log10(e->cfg.tx_power_mw) + 2; e->rc.sigma_ptx_db = 2; }
    e->rc.n = e->cfg.environment == FH_ENV_INDOOR ? 3.3 : e->cfg.environment == FH_ENV_TREES ? 2.7 : 2.0;
}

static void ring_clear(fh_engine *e) {
    fh_ring_init(&e->ring);
    memset(e->ring_looks, 0, sizeof e->ring_looks);
    memset(&e->ring_fix, 0, sizeof e->ring_fix);
}

static void load_cal(fh_engine *e) {
    e->cal_loaded = 0;
    if (!e->cal_path[0]) return;
    FILE *f = fopen(e->cal_path, "rb");
    if (!f) { snprintf(e->cal_why, sizeof e->cal_why, "none"); return; }
    e->cal_text_n = (int)fread(e->cal_text, 1, sizeof e->cal_text, f);
    fclose(f);
    if (fh_calfile_parse(e->cal_text, e->cal_text_n, &e->cf, e->cal_why, sizeof e->cal_why)) return;
    fh_cal_from_coef((const double (*)[FH_SH_N])e->cf.coef, (const uint8_t (*)[FH_PAT_AZ])e->cf.mask, &e->pat);
    e->cal_loaded = 1;
}

fh_engine *fh_engine_new(void) { return calloc(1, sizeof(fh_engine)); }
void fh_engine_free(fh_engine *e) { free(e); }

void fh_engine_init(fh_engine *e, const fh_cfg *c, const char *cal_path) {
    memset(e, 0, sizeof *e);
    e->cfg = e->cfg_next = *c;
    snprintf(e->cal_path, sizeof e->cal_path, "%s", cal_path ? cal_path : "");
    load_cal(e);
    e->has_cal = e->cal_loaded;
    est_setup(e);
    range_setup(e);
    ring_clear(e);
    e->state = FH_ST_SEARCH;
    e->peak_db = e->level_db = -127;
    e->lag_ms = INT_MIN;
    e->cr.verdict = -1;
}

void fh_engine_set_log(fh_engine *e, fh_log *l) {
    e->log = l;
    if (e->cal_loaded) put(e, FH_REC_CAL, e->cal_text, e->cal_text_n);
    else if (e->cal_path[0]) txt(e, "calibration %s not used: %s", e->cal_path, e->cal_why);
}

void fh_engine_config(fh_engine *e, const fh_cfg *c) { e->cfg_next = *c; }

static void apply_config(fh_engine *e) {
    const int re_est = e->cfg_next.target != e->cfg.target || e->cfg_next.noise_dbm != e->cfg.noise_dbm ||
                       e->cfg_next.expert != e->cfg.expert;
    e->cfg = e->cfg_next;
    if (re_est) est_setup(e);
    range_setup(e);
}

void fh_engine_held(fh_engine *e, int mhz) {
    if (mhz == e->held_mhz) return;
    e->held_mhz = mhz;
    if (mhz && e->cal_loaded && abs(mhz - e->cf.freq_mhz) > 150)
        txt(e, "calibration made at %d MHz, channel %d MHz: not used", e->cf.freq_mhz, mhz);
}

static void check_freq(fh_engine *e) {
    const int ok = e->cal_loaded && (!e->mhz || abs(e->mhz - e->cf.freq_mhz) <= 150);
    if (ok && !e->has_cal) est_setup(e);
    e->has_cal = ok;
}

static double z_of(const fh_engine *e, double dbm) {
    const double nl = fh_m_exp10(e->cfg.noise_dbm / 10.0), pl = fh_m_exp10(dbm / 10);
    return pl > 2 * nl ? 10 * fh_m_log10(pl - nl) : e->cfg.noise_dbm;
}

static int backup_cal(fh_engine *e) {
    FILE *f = fopen(e->cal_path, "rb");
    if (!f) return errno == ENOENT ? 0 : -1;
    char old[sizeof e->cal_text + 1];
    const size_t n = fread(old, 1, sizeof old, f);
    const int bad = ferror(f) || n == sizeof old;
    fclose(f);
    if (bad || (int)n != e->cal_text_n || memcmp(old, e->cal_text, n)) return -1;
    const time_t now = time(NULL);
    struct tm tm;
    char stamp[32], path[sizeof e->cal_path + 64];
    if (!gmtime_r(&now, &tm) || !strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm)) return -1;
    for (int i = 0; i < 1000; i++) {
        snprintf(path, sizeof path, "%s.%s-%d.bak", e->cal_path, stamp, i);
        const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0 && errno == EEXIST) continue;
        if (fd < 0) return -1;
        const int ok = write(fd, old, n) == (ssize_t)n && fsync(fd) == 0;
        if (close(fd) || !ok) { unlink(path); return -1; }
        return 0;
    }
    return -1;
}

static int save_cal(fh_engine *e, const fh_calfile *cf) {
    static char text[sizeof e->cal_text];
    const int n = fh_calfile_format(cf, text, sizeof text);
    if (n < 0) return -1;
    if (!e->cal_path[0]) { put(e, FH_REC_CAL, text, n); return 0; }
    char tmp[sizeof e->cal_path + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", e->cal_path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const int ok = write(fd, text, (size_t)n) == n && fsync(fd) == 0;
    close(fd);
    if (!ok || backup_cal(e) || rename(tmp, e->cal_path)) { unlink(tmp); return -1; }
    memcpy(e->cal_text, text, (size_t)n); e->cal_text_n = n;
    put(e, FH_REC_CAL, text, n);
    return 0;
}

static int cal_cells(const fh_engine *e) { return e->cr.mode == FH_CAL_FULL ? CAL_FULL_CELLS : CAL_QUICK_CELLS; }
static int cal_goal(const fh_engine *e) { return e->cr.mode == FH_CAL_FULL ? CAL_FULL_DONE : CAL_QUICK_CELLS; }
static float cal_want(const fh_engine *e, int cell) { return e->cr.mode == FH_CAL_FULL && cell / 24 == 1 ? CAL_LEVEL_LOOKS : CAL_CELL_LOOKS; }

static int cal_count(const fh_engine *e, int n[3]) {
    n[0] = n[1] = n[2] = 0;
    for (int k = 0; k < 72; k++) {
        const int target = fh_cal_target(k / FH_CAL_SECTORS, k % FH_CAL_SECTORS);
        if (target >= 0 && e->cr.looks[k] >= cal_want(e, k)) n[target]++;
    }
    return n[0] + n[1] + n[2];
}

/* Why a run gave nothing: what the looks were lost to, else that the turn was not finished. */
static int cal_why_short(const fh_engine *e) {
    const int heard = e->sig_us && e->last.t_us <= e->sig_us + FH_FRONT_GAP_US;
    if (e->last.t_us > e->lvl_us + CAL_RADIO_US) return FH_CAL_WHY_RADIO;
    if (e->cr.flat) return FH_CAL_WHY_SIGNAL;
    if (e->cr.n_nosig > e->cr.n_ok) return heard ? FH_CAL_WHY_FAR : FH_CAL_WHY_SIGNAL;
    return e->cr.n_fast > e->cr.n_ok ? FH_CAL_WHY_FAST : FH_CAL_WHY_TURN;
}

static void cal_done(fh_engine *e, int verdict, int why) {
    e->cr.active = 0; e->cr.shown = 1; e->cr.phase = FH_CAL_DONE;
    e->cr.verdict = verdict; e->cr.why = why; e->cr.hint = FH_CAL_HINT_NONE;
    e->cr.t_done = e->last.t_us;
    mark(e, FH_MARK_CAL_END);
}

static float cal_follow(const fh_engine *e);

static void cal_finish(fh_engine *e) {
    static const char *const MODE[] = { "quick", "full" };
    static fh_pattern np;
    if (e->cr.phase != FH_CAL_TURN) { e->cr.active = 0; e->cr.verdict = -1; mark(e, FH_MARK_CAL_END); return; }
    e->cr.follow = cal_follow(e);
    e->cr.flat = e->cr.follow >= 0 && e->cr.follow < CAL_FOLLOW_DB;
    if (e->cal.n < 50 || e->cr.flat || fh_cal_solve(&e->cal, &np)) {
        txt(e, "calibration (%s): too few looks (%d; %u without signal, %u too fast; antennas follow the head by %.1f dB)", MODE[e->cr.mode],
            e->cal.n, e->cr.n_nosig, e->cr.n_fast, e->cr.follow);
        cal_done(e, -1, cal_why_short(e));
        return;
    }
    e->cr.resid = e->cal.resid_db; e->cr.split = e->cal.split_db; e->cr.discr = e->cal.discr_db; e->cr.xerr = e->cal.xerr_deg;
    e->cr.cover = 100.f * e->cr.done / cal_cells(e);
    e->cr.fb = e->cr.n_front && e->cr.n_back ? (float)(e->cr.front_db / e->cr.n_front - e->cr.back_db / e->cr.n_back) : 0;
    const fh_calscore sc = { e->cr.resid, e->cr.split, e->cr.discr, e->cr.fb, e->cr.cover, e->cr.xerr };
    const int room = e->cfg.environment == FH_ENV_INDOOR || fh_calfile_room(&sc);
    int grade = fh_calfile_grade(&sc, e->cr.mode);
    if (room && grade == FH_CAL_GOOD) grade = FH_CAL_USABLE;
    int why = FH_CAL_WHY_NONE;
    if (!grade)
        why = sc.cover < fh_calfile_cover_min(e->cr.mode) ? cal_why_short(e)
            : sc.fb < FH_CALFILE_FB_MIN ? FH_CAL_WHY_FACE
            : e->cr.near_m < CAL_NEAR_M ? FH_CAL_WHY_CLOSE : FH_CAL_WHY_UNSTEADY;
    txt(e, "calibration (%s): %d looks, xerr %.0f deg, split %.2f discr %.2f fb %.2f resid %.2f follow %.1f dB, cover %.0f%%, nearest %.1f m, grade %d why %d",
        MODE[e->cr.mode], e->cal.n, e->cr.xerr, e->cr.split, e->cr.discr, e->cr.fb, e->cr.resid, e->cr.follow, e->cr.cover, e->cr.near_m, grade, why);
    cal_done(e, grade ? grade : -1, why);
    if (!grade) return;
    if ((e->cal_loaded && !e->cf.room && room) ||
        (e->has_cal && (e->cf.grade > grade || (e->cf.grade == grade && e->cf.mode > e->cr.mode)))) {
        e->cr.kept = FH_CAL_KEEP;
        txt(e, "calibration: the saved one is better (%s, grade %d): kept", MODE[e->cf.mode], e->cf.grade);
        return;
    }
    fh_calfile cf;
    memset(&cf, 0, sizeof cf);
    cf.version = FH_CALFILE_VERSION; cf.order = FH_SH_L; cf.freq_mhz = e->mhz; cf.looks = (int)lround(e->cr.looks_sum);
    cf.made = (long)time(NULL);
    snprintf(cf.pol, sizeof cf.pol, "?");
    cf.mode = e->cr.mode; cf.grade = grade; cf.room = room;
    {
        const double *l = e->cr.lobe;
        double a[9] = { l[0], l[1], l[3], l[1], l[2], l[4], l[3], l[4], l[5] }, b[3] = { l[6], l[7], l[8] };
        if (fh_chol_solve(a, b, 3) == 0) { cf.lobe_deg = (float)(fh_m_atan2(b[2], b[1]) * 180 / FH_PI); cf.lobe_db = (float)sqrt(b[1] * b[1] + b[2] * b[2]); }
        txt(e, "calibration: the sum of the four is strongest %+.0f degrees off the nose, by %.1f dB", cf.lobe_deg, cf.lobe_db);
    }
    cf.score = sc;
    cf.rho = e->est.rho[0];
    memcpy(cf.coef, e->cal.coef, sizeof cf.coef);
    memcpy(cf.mask, np.mask, sizeof cf.mask);
    if (save_cal(e, &cf)) {
        txt(e, "calibration: could not write %s", e->cal_path);
        e->cr.kept = FH_CAL_WRITE_FAILED;
        return;
    }
    e->cf = cf;
    e->pat = np;
    e->cal_loaded = e->has_cal = 1;
    est_setup(e);
}

static void cal_hint(fh_engine *e, int h) {
    const uint64_t t = e->last.t_us;
    if (h != FH_CAL_HINT_NONE && (h <= e->cr.hint || e->cr.hint == FH_CAL_HINT_NONE || t > e->cr.hint_us + CAL_HINT_US)) { e->cr.hint = h; e->cr.hint_us = t; }
    else if (h == FH_CAL_HINT_NONE && t > e->cr.hint_us + CAL_HINT_US) e->cr.hint = FH_CAL_HINT_NONE;
}

static int cal_signal(fh_engine *e, const fh_fblock *b, int lvl) {
    if (b->t_us > e->lvl_us + CAL_RADIO_US) return FH_CAL_HINT_RADIO;
    if (!lvl) return e->cr.hint;
    if (!e->sig_us || b->t_us > e->sig_us + FH_FRONT_GAP_US) return FH_CAL_HINT_SIGNAL;
    e->cr.lvl = e->cr.lvl ? e->cr.lvl + 0.01f * (e->level_db - e->cr.lvl) : e->level_db;
    const float d = (float)fh_range_of(&e->rc, e->cr.lvl - 6, 0).d_m;
    if (!e->cr.near_m || d < e->cr.near_m) e->cr.near_m = d;
    if (e->sus.db < e->cfg.noise_dbm + CAL_FAR_DB) return FH_CAL_HINT_FAR;
    return d < CAL_NEAR_M ? FH_CAL_HINT_CLOSE : FH_CAL_HINT_NONE;
}

/* How far the antennas' differences follow the head, dB rms over the sectors seen so far; -1 before a quarter turn. */
static float cal_follow(const fh_engine *e) {
    double mean[FH_ANT] = { 0 }, d2 = 0;
    int ns = 0;
    for (int s = 0; s < 24; s++) {
        if (e->cr.rel_n[s] < CAL_FOLLOW_LOOKS) continue;
        for (int i = 0; i < FH_ANT; i++) mean[i] += e->cr.rel[s][i] / e->cr.rel_n[s];
        ns++;
    }
    if (ns < CAL_FOLLOW_SECTORS) return -1;
    for (int s = 0; s < 24; s++) {
        if (e->cr.rel_n[s] < CAL_FOLLOW_LOOKS) continue;
        for (int i = 0; i < FH_ANT; i++) { const double d = e->cr.rel[s][i] / e->cr.rel_n[s] - mean[i] / ns; d2 += d * d; }
    }
    return (float)sqrt(d2 / (ns * FH_ANT));
}

static int cal_head_level(const fh_engine *e) {
    const double pitch = fh_el(fh_rot(&e->R, fh_v(1, 0, 0)));
    return fabs(pitch - e->cr.aim_el) * 180 / FH_PI <= CAL_QUICK_PITCH;
}

static void cal_block(fh_engine *e, const fh_fblock *b, int lvl) {
    const fh_r3 *R = &e->R;
    const int sig = cal_signal(e, b, lvl);
    if (e->cr.phase != FH_CAL_TURN) {
        const int steep = fabs(fh_el(fh_rot(R, fh_v(1, 0, 0)))) * 180 / FH_PI > CAL_AIM_PITCH;
        if (steep && sig != FH_CAL_HINT_SIGNAL && sig != FH_CAL_HINT_RADIO) { e->cr.hint = FH_CAL_HINT_STEEP; e->cr.hint_us = b->t_us; }
        else if (e->cr.hint == FH_CAL_HINT_STEEP) e->cr.hint = sig;
        else cal_hint(e, sig);
        return;
    }
    e->cr.rate_dps = (float)(0.9 * e->cr.rate_dps + 0.1 * fabs(e->yaw_rate));
    const fh_v3 v = fh_unrot(R, e->cal.u0);
    e->cr.beacon_az = (float)(fh_az(v) * 180 / FH_PI);
    e->cr.beacon_el = (float)((fh_el(fh_rot(&e->cr.aim, v)) - e->cr.aim_el) * 180 / FH_PI);
    const int sec = (int)lround(e->cr.beacon_az / 15 + 24) % 24;
    if (lvl && e->cr.rel_n[sec] < 60000) {
        const float m4 = (b->mean_db[0] + b->mean_db[1] + b->mean_db[2] + b->mean_db[3]) / FH_ANT;
        for (int i = 0; i < FH_ANT; i++) e->cr.rel[sec][i] += b->mean_db[i] - m4;
        e->cr.rel_n[sec]++;
    }
    if (lvl) {
        double sn, cs;
        fh_m_sincos(e->cr.beacon_az * FH_PI / 180, &sn, &cs);
        const double x[3] = { 1, cs, sn };
        for (int i = 0, k = 0; i < 3; i++) { for (int j = 0; j <= i; j++) e->cr.lobe[k++] += x[i] * x[j]; e->cr.lobe[6 + i] += x[i] * e->level_db; }
    }
    int hint = sig;
    if (lvl && fabs(e->cr.beacon_az) < 30) { e->cr.front_db += e->level_db; e->cr.n_front++; }
    else if (lvl && fabs(e->cr.beacon_az) > 150) { e->cr.back_db += e->level_db; e->cr.n_back++; }
    if (e->cr.nb++ % CAL_STEP == 0) {
        double tr = 0;
        for (int k = 0; k < 9; k++) tr += e->cr.R_prev.m[k] * R->m[k];
        const double eta = fh_clamp(fh_m_acos(fh_clamp((tr - 1) / 2, -1, 1)) / (15 * FH_PI / 180) + b->eta_t, 0, 1);
        double z[FH_ANT];
        int ok = lvl && sig != FH_CAL_HINT_SIGNAL && sig != FH_CAL_HINT_RADIO;
        const double nl = fh_m_exp10(e->cfg.noise_dbm / 10.0);
        for (int i = 0; ok && i < FH_ANT; i++) {
            const double pl = fh_m_exp10(b->mean_db[i] / 10.0);
            if (pl < 4 * nl) ok = 0; else z[i] = 10 * fh_m_log10(pl - nl);
        }
        const int fast = e->cr.rate_dps > CAL_RATE_MAX;
        if (!ok) e->cr.n_nosig++;
        else if (fast) e->cr.n_fast++;
        else {
            e->cr.n_ok++;
            fh_cal_add(&e->cal, R, (b->t_us - e->cr.t0) * 1e-6, eta, z);
            const int s = sec, full = e->cr.mode == FH_CAL_FULL;
            const int band = !full ? (cal_head_level(e) ? 1 : -1)
                           : e->cr.beacon_el > FH_CAL_BAND_EL ? 0 : e->cr.beacon_el < -FH_CAL_BAND_EL ? 2 : 1;
            if (band >= 0) {
                float *l = &e->cr.looks[band * 24 + s];
                int n[3];
                *l = (float)fmin(4, *l + eta);
                e->cr.done = cal_count(e, n);
                e->cr.want = !full || n[0] < 21 ? FH_CAL_WANT_LEVEL
                           : n[1] < 12 || n[1] < n[2] ? FH_CAL_WANT_DOWN : FH_CAL_WANT_UP;
            }
            e->cr.looks_sum += eta;
        }
        if (ok && fast) hint = FH_CAL_HINT_FAST;
        else if (ok && sig != FH_CAL_HINT_FAR && e->cr.mode == FH_CAL_QUICK && !cal_head_level(e)) hint = FH_CAL_HINT_LEVEL;
        e->cr.R_prev = *R;
    }
    cal_hint(e, hint);
    if (e->cr.done >= cal_goal(e) || e->cal.n >= FH_CAL_MAX ||
        b->t_us > e->cr.t0 + (e->cr.mode == FH_CAL_FULL ? CAL_FULL_US : CAL_QUICK_US)) cal_finish(e);
}

static void lag_block(fh_engine *e, double total_db) {
    if (e->last.t_us > e->lc.t0 + LAG_TIMEOUT_US) { e->lc.active = 0; txt(e, "lag check: timed out"); return; }
    const int d = e->yaw_rate > LAG_RATE_DPS ? 0 : e->yaw_rate < -LAG_RATE_DPS ? 1 : -1;
    if (d < 0) return;
    fh_ring_push(&e->lc.ring[d], total_db, &e->R);
    e->lc.w[d] += fabs(e->yaw_rate); e->lc.n[d]++;
    const fh_ring_fix a = fh_ring_estimate(&e->lc.ring[0]), b = fh_ring_estimate(&e->lc.ring[1]);
    if (a.bins_seen < FH_RING_N * 3 / 4 || b.bins_seen < FH_RING_N * 3 / 4) return;
    e->lc.active = 0;
    const double w = e->lc.w[0] / e->lc.n[0] + e->lc.w[1] / e->lc.n[1], dz = wrap180(a.az_deg - b.az_deg);
    e->lag_ms = (int)lround(dz / w * 1000);
    mark(e, FH_MARK_LAG_END);
    txt(e, "lag check: levels late by %d ms (bearings %.1f and %.1f at %.0f deg/s)", e->lag_ms, a.az_deg, b.az_deg, w / 2);
}

/* The level against the head's yaw over the last 20 s, with the walk's trend taken out: level = a + b t + c cos(yaw -
 * az). The head and the nose antennas shadow a transmitter behind by 5 to 9 dB whatever its polarisation, which the
 * antennas' differences do not survive. On the outdoor run of 2026-12-10 it was within 45 degrees of the drone in 83 to
 * 100 % of its answers, the calibrated arrow 33 to 95 degrees off. Needs half a turn of the head. */
static void sweep_fit(fh_engine *e) {
    const int n = e->sw.n < SWEEP_N ? (int)e->sw.n : SWEEP_N;
    const double now = e->last.t_us * 1e-6;
    double a[16] = { 0 }, b[4] = { 0 }, zz = 0;
    int used = 0, bins = 0;
    uint32_t seen = 0;
    for (int k = 0; k < n; k++) {
        const double tau = e->sw.t[k] - now;
        if (tau < -SWEEP_S) continue;
        double s, c;
        fh_m_sincos(e->sw.yaw[k], &s, &c);
        const double x[4] = { 1, tau, c, s }, z = e->sw.db[k];
        for (int i = 0; i < 4; i++) { for (int j = 0; j < 4; j++) a[i * 4 + j] += x[i] * x[j]; b[i] += x[i] * z; }
        zz += z * z;
        seen |= 1u << ((int)((e->sw.yaw[k] + FH_PI) / (FH_PI / 6)) % 12);
        used++;
    }
    for (int i = 0; i < 12; i++) bins += seen >> i & 1;
    e->sw.valid = 0;
    if (used < SWEEP_MIN_N || bins < SWEEP_MIN_BINS) return;
    double rhs[4];
    memcpy(rhs, b, sizeof rhs);
    for (int i = 0; i < 4; i++) a[i * 4 + i] += 1e-9;
    if (fh_chol_solve(a, b, 4) < 0) return;
    double fit = 0;
    for (int i = 0; i < 4; i++) fit += b[i] * rhs[i];
    const double amp = sqrt(b[2] * b[2] + b[3] * b[3]), resid = sqrt(fmax(0, zz - fit) / used);
    if (amp < SWEEP_MIN_DB || amp < 0.8 * resid) return;
    e->sw.valid = 1; e->sw.us = e->last.t_us;
    /* the level peaks where the head puts the transmitter in the sum's lobe, which a calibration knows */
    e->sw.az_deg = wrap180(fh_m_atan2(b[3], b[2]) * 180 / FH_PI + (e->has_cal ? e->cf.lobe_deg : 0)); e->sw.amp_db = amp; e->sw.resid_db = resid;
    e->sw.quality = amp / (resid + 0.5) * fmin(1.0, bins / 9.0);
}

static void sweep_clear(fh_engine *e) { memset(&e->sw, 0, sizeof e->sw); e->agree = -1; }

static void update_fix(fh_engine *e) {
    if (!e->has_cal || !e->est.started || e->cr.active) { e->have_fix = 0; return; }
    e->fix = fh_est_fix(&e->est);
    e->have_fix = 1;
    /* The calibrated arrow is shown while a sweep of the last 10 s bears it out: a calibration made in another place or
     * at another tilt points somewhere else with a small sigma. Without that the sweep's own bearing stands for 30 s,
     * and after it there is no arrow until the head has turned again. */
    const uint64_t t = e->last.t_us;
    const int recent = e->sw.us && t <= e->sw.us + SWEEP_HOLD_US, fresh = e->sw.us && t <= e->sw.us + SWEEP_FRESH_US;
    if (e->sw.valid) {
        const double d = fabs(wrap180(e->fix.az - e->sw.az_deg));
        e->agree = d <= SWEEP_AGREE_DEG ? 1 : d >= SWEEP_DISAGREE_DEG ? 0 : e->agree < 0 ? 1 : e->agree;
    } else if (!recent) e->agree = -1;
    e->show.dir = e->fix.dir; e->show.sigma_deg = e->fix.sigma_deg; e->show.conf = e->fix.conf;
    e->shown = FH_SHOWN_CAL;
    /* a Full that graded Usable or better answers for itself; a Rough one has pointed 95 degrees off with a sigma of 8 */
    if (e->cf.grade > FH_CAL_ROUGH) e->agree = -1;
    else if (!recent) { e->show.sigma_deg = 180; e->show.conf = 0; e->shown = FH_SHOWN_NONE; }
    else if (e->agree != 1 || !fresh) {
        e->show.dir = fh_dir(e->sw.az_deg * FH_PI / 180, 0);
        e->show.sigma_deg = SWEEP_SIGMA_DEG;
        e->show.conf = fmin(e->fix.conf, 15);
        e->shown = FH_SHOWN_SWEEP;
    }
    static float post[FH_N];
    fh_est_posterior(&e->est.f[e->fix.best], post);
    float mx = 0;
    memset(e->heat_az, 0, sizeof e->heat_az);
    fh_v3 alt = fh_v(0, 0, 0);
    double alt_w = 0, best_dot = -2;
    int nbest = 0;
    const double far = fmax(30, 2 * e->fix.sigma_deg) * FH_PI / 180;
    for (int n = 0; n < FH_N; n++) {
        double az = fh_az(e->est.U[n]) * 180 / FH_PI;
        if (az < 0) az += 360;
        const int b = (int)lround(az / 5) % FH_RING_N;
        e->heat_az[b] += post[n];
        const double dt = fh_dot(e->est.U[n], e->fix.dir);
        if (dt > best_dot) { best_dot = dt; nbest = n; }
        if (fh_m_acos(fh_clamp(dt, -1, 1)) > far) { alt = fh_add(alt, fh_scale(e->est.U[n], post[n])); alt_w += post[n]; }
    }
    for (int b = 0; b < FH_RING_N; b++) if (e->heat_az[b] > mx) mx = e->heat_az[b];
    for (int b = 0; b < FH_RING_N; b++) e->heat_az[b] = mx > 0 ? e->heat_az[b] / mx : 0;
    const fh_v3 a = alt_w > 0.05 ? fh_unit(alt) : fh_dir(fh_az(e->fix.dir) + FH_PI, fh_el(e->fix.dir));
    e->alt_u[0] = (float)a.x; e->alt_u[1] = (float)a.y; e->alt_u[2] = (float)a.z;
    const fh_filter *f = &e->est.f[e->fix.best];
    const fh_v3 v = fh_unrot(&e->R, e->est.U[nbest]);
    const double rho = e->est.rho[e->fix.best];
    for (int i = 0; i < FH_ANT; i++) {
        const double pred = 10 * fh_m_log10(fh_pat_lookup(e->pat.gl[i], v) + rho * e->pat.gbar[i]);
        e->innov[i] = (float)(e->z[i] - pred - f->mu[nbest]);
        if (e->fix.conf > 60) e->innov_avg[i] += (float)(EST_EVERY * 0.01 / SUSPECT_S) * (e->innov[i] - e->innov_avg[i]);
        e->suspect[i] = fabsf(e->innov_avg[i]) > SUSPECT_DB;
    }
}

static void update_state(fh_engine *e) {
    const uint64_t t = e->last.t_us;
    int s;
    if (e->cr.shown && t > e->cr.t_done + CAL_SHOW_US) e->cr.shown = 0;
    if (e->cr.active || e->cr.shown) s = FH_ST_CAL;
    else if (e->src_state == FH_SRC_ST_LATE || e->src_state == FH_SRC_ST_NOCHAN) s = FH_ST_SEARCH;
    else if (!e->lvl_us || t > e->lvl_us + FH_FRONT_GAP_US) s = e->had_fix ? FH_ST_LOST : FH_ST_SEARCH;
    else if (!e->sig_us || t > e->sig_us + LOST_US) s = e->had_fix ? FH_ST_LOST : FH_ST_SEARCH;
    else if (t > e->sig_us) s = e->state == FH_ST_CAL ? FH_ST_SEARCH : e->state;
    else if (!e->has_cal) s = FH_ST_NOCAL;
    else if (e->dist_f <= 3 && (e->dist_m < NEAR_IN_M || (e->state == FH_ST_NEAR && e->dist_m < NEAR_OUT_M))) s = FH_ST_NEAR;
    else if (!e->have_fix) s = FH_ST_TURN;
    else {
        const int was = e->state == FH_ST_FIX || e->state == FH_ST_STALE || e->state == FH_ST_NEAR;
        const int fix = e->show.sigma_deg < (was ? FIX_OUT_DEG : FIX_IN_DEG);
        s = !fix ? FH_ST_TURN : (e->suspect[0] | e->suspect[1] | e->suspect[2] | e->suspect[3]) ? FH_ST_STALE : FH_ST_FIX;
    }
    if (s == FH_ST_FIX || s == FH_ST_STALE || s == FH_ST_NEAR) e->had_fix = 1;
    if (s == FH_ST_NOCAL || s == FH_ST_CAL) e->had_fix = 0;
    e->state = s;
}

static void emit_est(fh_engine *e) {
    fh_rec_est r;
    memset(&r, 0, sizeof r);
    if (e->have_fix) {
        r.u[0] = (float)e->show.dir.x; r.u[1] = (float)e->show.dir.y; r.u[2] = (float)e->show.dir.z;
        r.sigma_deg = (float)e->show.sigma_deg; r.conf = (float)e->show.conf; r.level = (float)e->fix.level_z;
        /* best: the bank member, and in its upper half what the arrow shows (FH_SHOWN_...) */
        r.ambiguous = (uint8_t)e->fix.ambiguous; r.best = (uint8_t)(e->fix.best | e->shown << 4);
        for (int b = 0; b < FH_BANK; b++) r.ev[b] = e->est.f[b].ev;
        r.p = e->est.f[e->fix.best].p; r.chi2 = e->est.chi2;
        memcpy(r.innov, e->innov, sizeof r.innov);
    } else r.level = e->level_db;
    r.range_m = e->dist_m; r.range_f = e->dist_f; r.trend = e->trend; r.state = (uint8_t)e->state;
    r.qs = e->last.qs;
    put(e, FH_REC_EST, &r, sizeof r);
}

static void emit_post(fh_engine *e) {
    static fh_rec_post r;
    static float post[FH_N];
    const fh_filter *f = &e->est.f[e->fix.best];
    fh_est_posterior(f, post);
    float mx = 0;
    r.member = (uint8_t)e->fix.best; r.mu_min = f->mu[0]; r.mu_max = f->mu[0];
    for (int n = 0; n < FH_N; n++) {
        if (post[n] > mx) mx = post[n];
        if (f->mu[n] < r.mu_min) r.mu_min = f->mu[n];
        if (f->mu[n] > r.mu_max) r.mu_max = f->mu[n];
    }
    for (int n = 0; n < FH_N; n++) {
        const double v = post[n] > 0 ? 255 + 10 * fh_m_log10(post[n] / mx) * 255 / 40 : 0;
        r.post[n] = (uint8_t)fh_clamp(lround(v), 0, 255);
    }
    put(e, FH_REC_POST, &r, sizeof r);
}

static void emit_ring(fh_engine *e) {
    fh_rec_ring r;
    for (int b = 0; b < FH_RING_N; b++) {
        r.cdb[b] = e->ring.seen[b] ? (int16_t)fh_clamp(lround(e->ring.db[b] * 100), -32767, 32767) : INT16_MIN;
        r.looks[b] = (uint8_t)(e->ring_looks[b] > 255 ? 255 : e->ring_looks[b]);
    }
    r.az_deg = (float)e->ring_fix.az_deg; r.quality = (float)e->ring_fix.quality;
    put(e, FH_REC_RING, &r, sizeof r);
}

static void flush_blk(fh_engine *e) {
    if (!e->nblk) return;
    uint8_t buf[sizeof(fh_rec_blk) + EST_EVERY * sizeof(fh_rec_blk_s)];
    buf[0] = (uint8_t)e->nblk;
    memcpy(buf + 1, e->blk, (size_t)e->nblk * sizeof(fh_rec_blk_s));
    put(e, FH_REC_BLK, buf, 1 + e->nblk * (int)sizeof(fh_rec_blk_s));
    e->nblk = 0;
}

static void add_blk(fh_engine *e, const fh_fblock *b) {
    fh_rec_blk_s *s = &e->blk[e->nblk++];
    s->tick_c = b->tick_c; s->imu_seq = b->imu_seq;
    for (int i = 0; i < 4; i++) {
        s->ant[i].mean_cdb = (int16_t)lroundf(b->mean_db[i] * 100);
        s->ant[i].min = b->mn[i]; s->ant[i].max = b->mx[i];
        s->ant[i].sd_ddb = (uint8_t)fminf(255, lroundf(b->sd_db[i] * 10));
    }
    s->valid = (uint8_t)(b->valid | (b->mask >= 4 ? FH_FB_MIXED : (uint8_t)((b->mask & 3u) << FH_FB_MASK_SHIFT)));
    s->eta_255 = (uint8_t)fminf(255, lroundf(b->eta_t * 255));
    s->r_100 = (int8_t)lroundf(b->r * 100);
    s->s_ddb = (uint8_t)fminf(255, lroundf(b->s * 10));
    if (e->nblk == EST_EVERY) flush_blk(e);
}

void fh_engine_block(fh_engine *e, const fh_fblock *b) {
    const double dt = e->have_last ? fh_clamp(((double)b->t_us - (double)e->last.t_us) * 1e-6, 0.001, 0.05) : 0.01;
    e->last = *b; e->have_last = 1;
    const int mixed = b->mask >= 4, hb_share = e->cfg.headband >= 4;
    const int lvl = (b->valid & FH_FB_LVL) && !mixed, att = !(b->valid & FH_FB_NOIMU);
    if (mixed || (e->have_mask && b->mask != e->last_mask)) {
        ring_clear(e);
        fh_est_reset(&e->est);
        sweep_clear(e);
        e->had_fix = 0;
    }
    e->last_mask = b->mask; e->have_mask = 1;
    if (att) {
        e->R = q2r(b->q); e->have_R = 1; e->att_us = b->t_us;
        const double yaw = fh_yaw_of(&e->R) * 180 / FH_PI;
        if (e->have_yaw) e->yaw_rate = 0.8 * e->yaw_rate + 0.2 * wrap180(yaw - e->yaw_prev) / dt;
        e->yaw_prev = yaw; e->have_yaw = 1;
    }
    const uint8_t src = b->valid & FH_FB_LATE ? FH_SRC_ST_LATE : b->valid & FH_FB_NOCHAN ? FH_SRC_ST_NOCHAN : lvl ? FH_SRC_ST_OK : e->src_state;
    if (src != e->src_state) txt(e, "%s", src == FH_SRC_ST_LATE ? "Radio log late" : src == FH_SRC_ST_NOCHAN ? "No channel" : "Radio levels back");
    e->src_state = src;
    if (b->mhz && b->mhz != e->mhz) {
        e->sus.n = 0;
        sweep_clear(e);
        if (e->mhz) {
            txt(e, "channel %d MHz", b->mhz);
            ring_clear(e);
            fh_est_reset(&e->est);
            e->had_fix = 0;
        }
        e->mhz = b->mhz;
        check_freq(e);
    }
    add_blk(e, b);
    if (lvl) {
        double lin = 0, mxdb = -200;
        for (int i = 0; i < 4; i++) {
            e->ant_db[i] = b->mean_db[i];
            e->z[i] = (float)z_of(e, b->mean_db[i]);
            lin += fh_m_exp10(b->mean_db[i] / 10.0);
            if (b->mean_db[i] > mxdb) mxdb = b->mean_db[i];
        }
        e->level_db = (float)(10 * fh_m_log10(lin));
        if (b->t_us > e->lvl_us + FH_FRONT_GAP_US) { e->sus.n = 0; e->sw.n = 0; e->sw.nacc = 0; e->sw.acc = 0; }
        e->lvl_us = b->t_us;
        e->sus.v[e->sus.n++ % SUS_N] = (float)mxdb;
        if (e->sus.n < SUS_MIN) e->sus.db = -200;
        else if (e->sus.n % SUS_EVERY == 0) {
            float v[SUS_N];
            const int n = e->sus.n < SUS_N ? (int)e->sus.n : SUS_N, k = n / 10;
            memcpy(v, e->sus.v, (size_t)n * sizeof *v);
            for (int a = 0; a <= k; a++) {
                int m = a;
                for (int c = a + 1; c < n; c++) if (v[c] < v[m]) m = c;
                const float t = v[a]; v[a] = v[m]; v[m] = t;
            }
            e->sus.db = v[k];
        }
        if (e->sus.db > e->cfg.noise_dbm + SIGNAL_DB) e->sig_us = b->t_us;
        const uint64_t hold = (uint64_t)e->cfg.peak_hold_s * 1000000;
        if (!hold || e->level_db >= e->peak_db) { e->peak_db = e->level_db; e->peak_us = b->t_us; }
        else if (b->t_us > e->peak_us + hold) e->peak_db = fmaxf(e->level_db, e->peak_db - (float)(2 * dt));
        e->hist[e->hist_n++ % 200] = e->level_db;
        const double lz = e->have_fix ? e->fix.level_z : 10 * fh_m_log10(lin / 4);
        const fh_range rg = fh_range_of(&e->rc, lz, 0);
        e->dist_m = (float)rg.d_m; e->dist_f = (float)rg.factor; e->band = (uint8_t)rg.band;
        if (att) {
            e->sw.acc += e->level_db;
            if (++e->sw.nacc == EST_EVERY) {
                const int k = (int)(e->sw.n++ % SWEEP_N);
                e->sw.t[k] = b->t_us * 1e-6; e->sw.yaw[k] = (float)fh_yaw_of(&e->R); e->sw.db[k] = (float)(e->sw.acc / EST_EVERY);
                e->sw.acc = 0; e->sw.nacc = 0;
            }
            fh_ring_push(&e->ring, e->level_db, &e->R);
            double y = fh_yaw_of(&e->R);
            if (y < 0) y += 2 * FH_PI;
            e->ring_looks[(int)(y / (2 * FH_PI) * FH_RING_N) % FH_RING_N]++;
            if (e->lc.active) lag_block(e, e->level_db);
            if (e->has_cal && !e->cr.active && !hb_share) {
                fh_block eb;
                memset(&eb, 0, sizeof eb);
                memcpy(eb.m_db, b->mean_db, sizeof eb.m_db);
                eb.dt = (float)dt; eb.eta_t = b->eta_t; eb.qs = b->qs;
                fh_est_push(&e->est, &eb, &e->R);
            }
        }
    }
    if (e->cr.active && att && !hb_share && !mixed) cal_block(e, b, lvl);
    e->blocks++;
    if (e->blocks % EST_EVERY == 0) {
        if (e->hist_n >= 200) {
            double a = 0, c = 0;
            for (int k = 0; k < 50; k++) { a += e->hist[(e->hist_n - 1 - k) % 200]; c += e->hist[(e->hist_n - 200 + k) % 200]; }
            const double d = (a - c) / 50;
            e->trend = (int8_t)(d >= 3 ? -2 : d >= 1 ? -1 : d <= -3 ? 2 : d <= -1 ? 1 : 0);
        }
        update_fix(e);
        update_state(e);
        emit_est(e);
    }
    if (e->blocks % RING_EVERY == 0) {
        e->ring_fix = fh_ring_estimate(&e->ring);
        sweep_fit(e);
        const double age = e->sw.us ? (e->last.t_us - e->sw.us) / (double)SWEEP_HOLD_US : 1;
        e->ring_fix.az_deg = e->sw.az_deg;
        e->ring_fix.quality = e->sw.us && age < 1 ? e->sw.quality * (1 - age) : 0;
        emit_ring(e);
    }
    if (e->blocks % POST_EVERY == 0 && e->have_fix) emit_post(e);
}

void fh_engine_cmd(fh_engine *e, int cmd, int arg) {
    (void)arg;
    switch (cmd) {
    case FH_CMD_MARK: mark(e, FH_MARK_USER); break;
    case FH_CMD_REZERO:
        ring_clear(e);
        sweep_clear(e);
        e->peak_db = e->level_db;
        break;
    case FH_CMD_CAL_START:
    case FH_CMD_CAL_FULL:
        memset(&e->cr, 0, sizeof e->cr);
        e->cr.active = 1; e->cr.verdict = 0;
        e->cr.mode = cmd == FH_CMD_CAL_FULL ? FH_CAL_FULL : FH_CAL_QUICK;
        e->state = FH_ST_CAL;
        mark(e, FH_MARK_CAL_START);
        break;
    case FH_CMD_CAL_AIM:
        if (!e->cr.active || e->cr.phase != FH_CAL_READY || !e->have_R) break;
        if (e->cr.hint == FH_CAL_HINT_RADIO || e->last.t_us > e->lvl_us + CAL_RADIO_US) { e->cr.hint = FH_CAL_HINT_RADIO; e->cr.hint_us = e->last.t_us; break; }
        if (e->cr.hint == FH_CAL_HINT_SIGNAL || !e->sig_us) { e->cr.hint = FH_CAL_HINT_SIGNAL; e->cr.hint_us = e->last.t_us; break; }
        if (fabs(fh_el(fh_rot(&e->R, fh_v(1, 0, 0)))) * 180 / FH_PI > CAL_AIM_PITCH) { e->cr.hint = FH_CAL_HINT_STEEP; e->cr.hint_us = e->last.t_us; break; }
        fh_cal_begin(&e->cal, &e->R);
        e->cr.aim = e->R;
        e->cr.aim_el = fh_el(e->cal.u0);
        e->cr.phase = FH_CAL_TURN; e->cr.t0 = e->last.t_us; e->cr.R_prev = e->R;
        e->cr.near_m = 0;
        mark(e, FH_MARK_CAL_AIM);
        break;
    case FH_CMD_CAL_END: if (e->cr.active) cal_finish(e); break;
    case FH_CMD_CAL_CANCEL:
        if (e->cr.active) { e->cr.active = 0; e->cr.verdict = -1; txt(e, "calibration cancelled"); mark(e, FH_MARK_CAL_END); }
        e->cr.shown = 0;
        break;
    case FH_CMD_CAL_CLOSE: e->cr.shown = 0; break;
    case FH_CMD_WIGGLE: break;                          /* sessions of builds that had Sync wiggle still carry it */
    case FH_CMD_LAGCHECK:
        memset(&e->lc, 0, sizeof e->lc);
        fh_ring_init(&e->lc.ring[0]); fh_ring_init(&e->lc.ring[1]);
        e->lc.active = 1; e->lc.t0 = e->last.t_us;
        mark(e, FH_MARK_LAG_START);
        break;
    case FH_CMD_CONFIG: apply_config(e); break;
    }
    if (cmd != FH_CMD_CONFIG && cmd != FH_CMD_MARK) update_state(e);
}

static int level_swept(const fh_engine *e) {
    const double cutoff = e->last.t_us * 1e-6 - TG_PHASE_HUNT_LEVEL_WINDOW_S;
    double lo = 0, hi = 0, anchor = 0;
    for (unsigned i = 0; i < e->sw.n && i < SWEEP_N; i++) {
        const unsigned k = (e->sw.n - i - 1) % SWEEP_N;
        if (e->sw.t[k] < cutoff) break;
        if (!i) anchor = e->sw.yaw[k];
        const double d = wrap180((e->sw.yaw[k] - anchor) * 180 / FH_PI);
        if (d < lo) lo = d;
        if (d > hi) hi = d;
        if (hi - lo >= TG_PHASE_HUNT_LEVEL_SWEEP_DEG) return 1;
    }
    return 0;
}

void fh_engine_snapshot(const fh_engine *e, fh_hud_in *o) {
    memset(o, 0, sizeof *o);
    o->t_us = e->last.t_us;
    memcpy(o->q, e->have_last ? e->last.q : (const float[4]){ 1, 0, 0, 0 }, sizeof o->q);
    o->state = (uint8_t)e->state; o->has_cal = (uint8_t)e->has_cal;
    o->hub_ok = e->have_R && e->last.t_us < e->att_us + FH_FRONT_NOIMU_US;
    o->src_state = e->src_state;
    o->level_swept = level_swept(e);
    if (e->have_fix) {
        o->fix_u[0] = (float)e->show.dir.x; o->fix_u[1] = (float)e->show.dir.y; o->fix_u[2] = (float)e->show.dir.z;
        o->sigma_deg = (float)e->show.sigma_deg; o->conf = (float)e->show.conf;
        o->ambiguous = (uint8_t)(e->fix.ambiguous && e->shown == FH_SHOWN_CAL); o->best = (uint8_t)e->fix.best;
        o->shown = (uint8_t)e->shown;
        memcpy(o->alt_u, e->alt_u, sizeof o->alt_u);
        memcpy(o->heat_az, e->heat_az, sizeof o->heat_az);
    } else {
        o->sigma_deg = 180;
        if (e->ring_fix.bins_seen) {
            const fh_v3 u = fh_dir(e->ring_fix.az_deg * FH_PI / 180, 0);
            o->fix_u[0] = (float)u.x; o->fix_u[1] = (float)u.y; o->fix_u[2] = (float)u.z;
        }
    }
    memcpy(o->ant_db, e->ant_db, sizeof o->ant_db);
    o->level_db = e->level_db; o->peak_db = e->peak_db;
    memcpy(o->suspect, e->suspect, sizeof o->suspect);
    for (int b = 0; b < FH_RING_N; b++) { o->ring_db[b] = e->ring.db[b]; o->ring_seen[b] = e->ring.seen[b]; }
    o->ring_az_deg = (float)e->ring_fix.az_deg; o->ring_quality = (float)e->ring_fix.quality;
    o->dist_m = e->dist_m; o->dist_f = e->dist_f; o->trend = e->trend; o->band = e->band;
    o->mhz = e->mhz; o->mark_no = e->mark_no;
    o->mark_flash = e->marked && e->last.t_us < e->mark_us + 1000000;
    o->lag_ms = e->lag_ms;
    o->cal_mode = (uint8_t)e->cf.mode; o->cal_grade = (uint8_t)(e->has_cal ? e->cf.grade : 0);
    o->cal.active = (uint8_t)e->cr.active; o->cal.shown = (uint8_t)e->cr.shown; o->cal.phase = (uint8_t)e->cr.phase;
    o->cal.mode = (uint8_t)e->cr.mode; o->cal.hint = (uint8_t)e->cr.hint; o->cal.why = (uint8_t)e->cr.why;
    o->cal.kept = (uint8_t)e->cr.kept; o->cal.verdict = (int8_t)e->cr.verdict;
    o->cal.want = (uint8_t)e->cr.want;
    for (int k = 0; k < 72; k++) o->cal.fill[k] = fminf(1, e->cr.looks[k] / cal_want(e, k));
    o->cal.progress = fh_clamp((e->cr.done - 1.f) / (cal_goal(e) - 1), 0, 1);
    o->cal.beacon_az = e->cr.beacon_az; o->cal.beacon_el = e->cr.beacon_el; o->cal.rate_dps = e->cr.rate_dps;
    o->cal.resid = e->cr.resid; o->cal.split = e->cr.split; o->cal.discr = e->cr.discr; o->cal.fb = e->cr.fb;
    o->cal.cover = e->cr.cover; o->cal.xerr = e->cr.xerr;
}
