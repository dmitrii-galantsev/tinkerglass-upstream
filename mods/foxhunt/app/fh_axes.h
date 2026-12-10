// SPDX-License-Identifier: AGPL-3.0-or-later
/* Axes check (README.md, "Axes check"; design: foxhunt-research reports/phaselog-ui-design.md): a guided run of tilts,
 * nods, turns and two full rounds back to a mark that says whether yaw, pitch and roll move the way the code assumes,
 * and how much the tracker drifts. No drawing and no files here: the attitude, keys and the clock go in; a view, log
 * lines and the text of axes.txt come out. Nothing is corrected: a reversed axis is reported, not stored. */
#ifndef FH_AXES_H
#define FH_AXES_H
#include <stdint.h>

#define FH_AXES_STILL_MS 5000           /* step 1: this long ... */
#define FH_AXES_STILL_RATE 0.05f        /* ... yaw moving at most this, deg/s */
#define FH_AXES_STILL_PP 1.0f           /* ... pitch and roll within this, peak to peak */
#define FH_AXES_MIN_HZ 90
#define FH_AXES_TILT_DEG 15.0f          /* tilts and nods: the asked angle */
#define FH_AXES_TILT_MAX 70.0f
#define FH_AXES_TURN_DEG 45.0f          /* the quarter turns */
#define FH_AXES_TURN_MAX 135.0f
#define FH_AXES_MIXED 0.5f              /* the other two angles over this share of the asked one: mixed */
#define FH_AXES_PEAK_MS 2000            /* after the threshold: the peak, until it falls back 5 degrees */
#define FH_AXES_PEAK_BACK 5.0f
#define FH_AXES_WAIT_MS 15000
#define FH_AXES_VERDICT_MS 1000
#define FH_AXES_ROUND_DEG 300.0f
#define FH_AXES_DRIFT 0.15f             /* the rounds: drift in deg/s and the yaw scale's error */
#define FH_AXES_SCALE 0.02f
#define FH_AXES_GONE_MS 1000            /* no sample this long: no tracker */

enum { FH_AX_STILL, FH_AX_TILT_R, FH_AX_TILT_L, FH_AX_UP, FH_AX_DOWN, FH_AX_TURN_R, FH_AX_TURN_L, FH_AX_AIM, FH_AX_ROUND_R,
       FH_AX_ROUND_L, FH_AX_COUNT, FH_AX_SUMMARY = FH_AX_COUNT };
enum { FH_AV_PENDING, FH_AV_NOW, FH_AV_OK, FH_AV_ROUGH, FH_AV_REVERSED, FH_AV_MIXED, FH_AV_SMALL, FH_AV_SKIP, FH_AV_DRIFT,
       FH_AV_SHAKY, FH_AV_NOTRACK, FH_AV_MORE, FH_AV_COUNT };
enum { FH_AP_WATCH, FH_AP_PEAK, FH_AP_STUCK, FH_AP_VERDICT, FH_AP_DONE };
enum { FH_AXIS_ROLL, FH_AXIS_PITCH, FH_AXIS_YAW };

static const char *const FH_AXES_STEP_KEY[FH_AX_COUNT + 1] = { "still", "tilt_r", "tilt_l", "up", "down", "turn_r", "turn_l", "aim",
                                                               "round_r", "round_l", "summary" };
static const char *const FH_AXES_STEP_LABEL[FH_AX_COUNT] = { "Still", "Tilt right", "Tilt left", "Look up", "Look down", "Turn right",
                                                             "Turn left", "Aim", "Round right", "Round left" };
static const char *const FH_AXES_VERDICT_KEY[FH_AV_COUNT] = { "pending", "now", "ok", "rough", "reversed", "mixed", "small", "skipped",
                                                              "drift", "shaky", "none", "more" };
static const char *const FH_AXES_PHASE_KEY[FH_AP_DONE + 1] = { "watch", "peak", "stuck", "verdict", "done" };

typedef struct {
    int on, cur, phase, summary, sel, nbtn, saved, passed, axis[3];    /* axis: FH_AV_OK, ROUGH, REVERSED, or PENDING */
    int st[FH_AX_COUNT];
    char res[FH_AX_COUNT][16];
    const char *btn[3];
    char now[64], hint[160];
    float bar, d[3];                    /* d: yaw, pitch, roll against step 1's */
    float rest_drift, drift, scale;
    int have_rest, have_rounds, mark;   /* mark: a mark is set (yaw mark_yaw in the caller's yaw) */
    float mark_yaw;
} fh_axes_view;

typedef struct {
    int on, step, phase, tries, sel, summary, saved, wrong;
    uint64_t t_step, t_phase, t_last, t_round;
    float yaw_u, yaw_prev, pitch, roll;     /* yaw unwrapped */
    int have;
    float ref[3], start[3], onset[3], peak, peak_d[3];
    int have_ref, armed;
    int st[FH_AX_COUNT];
    char res[FH_AX_COUNT][16];
    float got[FH_AX_COUNT];                 /* the asked angle's peak, signed against step 1's */
    /* step 1's window */
    int nw, hz;
    uint64_t wt[1024];
    float wy[1024], wp[1024], wr[1024];
    float rest_drift, rest_pp[3], level[2];
    int have_rest;
    /* the rounds */
    float aim_yaw, mark_yaw, round_from, c[2], T[2];
    int have_rounds;
    float drift, scale;
    char now[64], hint[160];
    char log[24][256];
    int nlog;
} fh_axes;

void fh_axes_start(fh_axes *a, uint64_t now_ms);
/* From step `step` on, with the first sample's attitude as step 1's (the host tests on recorded sessions) */
void fh_axes_start_at(fh_axes *a, int step, uint64_t now_ms);
/* One sample: degrees (yaw any branch, it is unwrapped here); hz the tracker's samples a second (0: none) */
void fh_axes_feed(fh_axes *a, uint64_t now_ms, float yaw, float pitch, float roll, int hz);
/* A key: 0 stays, 1 leaves (Back: nothing written), 2 Done or Wrong (the caller writes axes.txt, then fh_axes_saved) */
int  fh_axes_key(fh_axes *a, int key, uint64_t now_ms);
void fh_axes_saved(fh_axes *a, int ok);
void fh_axes_view_of(const fh_axes *a, fh_axes_view *v);
/* axes.txt: made (local time), boot_s (seconds since boot) */
int  fh_axes_file(const fh_axes *a, const char *made, long boot_s, char *out, int max);
/* the rounds' arithmetic: c the yaw gained in each round minus 360 (signed), T their seconds */
void fh_axes_rounds(float c_r, float t_r, float c_l, float t_l, float *drift, float *scale);
int  fh_axes_drain(fh_axes *a, char (*lines)[256], int max);

#endif
