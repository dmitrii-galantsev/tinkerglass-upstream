// SPDX-License-Identifier: AGPL-3.0-or-later
/* Map antennas (README.md, "Map antennas"; design: foxhunt-research reports/phaselog-ui-design.md): a guided run of
 * steps (cover a spot, fold, tilt) that finds which chain is which of the six antenna places and writes antennas.txt.
 * No drawing and no files here: levels, attitude, keys and the clock go in; a view, log lines and file texts come out. */
#ifndef FH_ANTMAP_H
#define FH_ANTMAP_H
#include <stdint.h>

/* First values, to be set from the first runs on the goggles (none of them measured yet) */
#define FH_AMAP_RATE_MS 100              /* one level sample per chain */
#define FH_AMAP_STEADY_DB 3.0f           /* a base: every chain within this for FH_AMAP_BASE_N samples */
#define FH_AMAP_BASE_N 20
#define FH_AMAP_STILL_N 30               /* step 1's base */
#define FH_AMAP_FLOOR_DB 12.0f           /* step 1: every chain this far over the floor */
#define FH_AMAP_TRIG_DB 4.0f             /* a drop: any chain this far under its base ... */
#define FH_AMAP_TRIG_N 5                 /* ... for this many samples */
#define FH_AMAP_ACT_MS 10000
#define FH_AMAP_HOLD_N 20
#define FH_AMAP_BACK_DB 3.0f             /* release: every chain back within this of its base ... */
#define FH_AMAP_BACK_N 10                /* ... for this many samples */
#define FH_AMAP_RELEASE_MS 6000
#define FH_AMAP_VERDICT_MS 1000
#define FH_AMAP_HEAD_DEG 4.0f            /* the head, base to the end of the hold */
#define FH_AMAP_HEAD_TILT_DEG 8.0f       /* yaw and pitch in a tilt */
#define FH_AMAP_SURE_DB 8.0f             /* one spot: D_a, and its lead over D_b */
#define FH_AMAP_SURE_GAP 5.0f
#define FH_AMAP_LIKELY_DB 5.0f
#define FH_AMAP_LIKELY_GAP 3.0f
#define FH_AMAP_NONE_DB 3.0f             /* no trigger and nothing fell this far: none */
#define FH_AMAP_NOSE_SURE 6.0f           /* the nose: D_a and D_b, with D_c under FH_AMAP_NOSE_REST */
#define FH_AMAP_NOSE_REST 3.0f
#define FH_AMAP_NOSE_LIKELY 4.0f
#define FH_AMAP_NOSE_ONE 5.0f
#define FH_AMAP_FOLD_WAIT_MS 1000        /* after Done: hands away */
#define FH_AMAP_FOLD_DB 4.0f             /* a folding chain */
#define FH_AMAP_FOLD_SURE 6.0f
#define FH_AMAP_FOLD_REST 2.0f
#define FH_AMAP_FOLD_BACK 2.0f           /* Unfold: every chain within this of Fold down's base */
#define FH_AMAP_TILT_DEG 20.0f
#define FH_AMAP_TILT_HOLD_DEG 6.0f
#define FH_AMAP_TILT_SURE 12.0f          /* the crossed pair: |Q_left - Q_right| */
#define FH_AMAP_TILT_LIKELY 8.0f
#define FH_AMAP_TILT_REST 6.0f           /* the other two chains' pair stays under this */
#define FH_AMAP_SWEEP_MS 10000
#define FH_AMAP_PLACE_SURE 4             /* points on the best spot, and its lead over the next */
#define FH_AMAP_PLACE_SURE_LEAD 2
#define FH_AMAP_PLACE_LIKELY 2
#define FH_AMAP_PLACE_LIKELY_LEAD 1

enum { FH_MS_STILL, FH_MS_FOLD_L, FH_MS_FOLD_R, FH_MS_BROW_L, FH_MS_BROW_R, FH_MS_NOSE, FH_MS_FOLD_DOWN, FH_MS_UNFOLD,
       FH_MS_TILT_L, FH_MS_TILT_R, FH_MS_SWEEP, FH_MS_COUNT, FH_MS_SUMMARY = FH_MS_COUNT };
enum { FH_MP_BASE, FH_MP_ACT, FH_MP_WAIT, FH_MP_HOLD, FH_MP_RELEASE, FH_MP_VERDICT, FH_MP_DONE };
enum { FH_MV_PENDING, FH_MV_NOW, FH_MV_SURE, FH_MV_LIKELY, FH_MV_OK, FH_MV_UNCLEAR, FH_MV_NONE, FH_MV_SKIP };
enum { FH_AMAP_SRC_LOG, FH_AMAP_SRC_PHASE };
/* the six places, in antennas.txt's default order; the nose is one place with room for two */
enum { FH_SPOT_FOLD_L, FH_SPOT_FOLD_R, FH_SPOT_BROW_L, FH_SPOT_BROW_R, FH_SPOT_NOSE, FH_SPOT_NOSE2, FH_SPOT_N };

/* what Map shows: the steps, the line now and the one under it, the buttons, the hold bar, the places */
typedef struct {
    int on, nsteps, cur, phase, summary, sel, nbtn, placed, saved, src;
    int st[FH_MS_COUNT];
    char res[FH_MS_COUNT][16];
    float bar;
    const char *btn[3];
    char now[64], hint[160];
    int place[FH_SPOT_N], conf[FH_SPOT_N];     /* chain or -1; FH_MV_SURE or FH_MV_LIKELY */
    float base[4], delta[4];                   /* during a step: each chain's base, and how far it is under it */
    int hit;                                   /* bit per chain: the triggering ones, or the ones a verdict names */
    int last;                                  /* the step decided last (-1 none) and its four drops, dB */
    float last_drop[4];
} fh_amap_view;

/* floor_db: the radio log's noise; strong: in a log, gain and coherence good enough; ph01: in a log, pair 01's phase */
typedef struct { float L[4]; int ok; float yaw, pitch, roll; float floor_db; int strong, clip; float ph01; int have_ph; } fh_amap_in;

typedef struct {
    int st, chains, have_ph;
    float base[4], hold[4], rel[4], drop[4], yaw, pitch, roll, q[6], ph01[2];
    char res[16];
} fh_amap_rec;

#define FH_AMAP_BUF 128
#define FH_AMAP_LOG 32
typedef struct {
    int on, src, nsteps, step, phase, tries, sel, summary, saved, decided;
    uint64_t t_phase, t_gone;
    int nbuf, trig_n, back_n, bad;
    float buf[4][FH_AMAP_BUF];
    float base[4], att0[3], trig_roll, tilt_side, maxfall, fold_base[4];
    int have_fold_base;
    float qleft[6], qright[6];
    int have_ql, have_qr;
    int score[4][FH_SPOT_NOSE + 1];
    fh_amap_rec rec[FH_MS_COUNT];
    int place[FH_SPOT_N], conf[FH_SPOT_N];
    char now[64], hint[160];
    float last[4];
    int last_ok;
    char log[FH_AMAP_LOG][320];
    int nlog, mark[FH_AMAP_LOG];                /* mark: the line is a phase change (marks.txt in a log) */
} fh_amap;


/* the words: tg ui's keys and the screen's labels */
static const char *const FH_AMAP_STEP_KEY[FH_MS_COUNT + 1] = { "still", "fold_l", "fold_r", "brow_l", "brow_r", "nose", "fold_down",
    "unfold", "tilt_l", "tilt_r", "sweep", "summary" };
static const char *const FH_AMAP_STEP_LABEL[FH_MS_COUNT] = { "Still", "Fold L", "Fold R", "Brow L", "Brow R", "Nose", "Fold down",
    "Unfold", "Tilt left", "Tilt right", "Sweep" };
static const char *const FH_AMAP_PHASE_KEY[FH_MP_DONE + 1] = { "base", "act", "wait", "hold", "release", "verdict", "done" };
static const char *const FH_AMAP_VERDICT_KEY[FH_MV_SKIP + 1] = { "pending", "now", "sure", "likely", "ok", "unclear", "none", "skipped" };

/* src: the levels are the radio log's (dBm) or cov4's (dB); sweep is only offered with a log running */
void fh_amap_start(fh_amap *m, int src, uint64_t now_ms);
/* One sample of the four levels and the attitude, every FH_AMAP_RATE_MS */
void fh_amap_feed(fh_amap *m, uint64_t now_ms, const fh_amap_in *in);
/* A key: 0 stays, 1 leaves (Back), 2 Save was chosen (the caller writes the file, then calls fh_amap_saved) */
int  fh_amap_key(fh_amap *m, int key, uint64_t now_ms);
void fh_amap_saved(fh_amap *m, int ok);
void fh_amap_view_of(const fh_amap *m, fh_amap_view *v);
/* antennas.txt for the map as it is (spots: the six places' labels and coordinates) */
int  fh_amap_file(const fh_amap *m, const char *made, int mhz, int bw, char *out, int max);
/* the whole table of a run, for antmap-<HHMMSS>.txt */
int  fh_amap_table(const fh_amap *m, char *out, int max);
/* drains the log lines: returns how many were copied to lines[] (each 320 bytes), and whether each is a phase change */
int  fh_amap_drain(fh_amap *m, char (*lines)[320], int *mark, int max);

#endif
