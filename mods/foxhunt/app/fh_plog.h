// SPDX-License-Identifier: AGPL-3.0-or-later
/* The Phase log screen's state machine (README.md, "Phase log"): Ready or Blocked, Starting (the lease lent to
 * run-cov4.sh), REC (cov4's live file), Saving (our hook back, the lease taken again), Saved or Failed. No drawing and
 * no radio here: everything it does to the world goes through fh_plog_io, which the tests replace. */
#ifndef FH_PLOG_H
#define FH_PLOG_H
#include <stdint.h>
#include "fh_antmap.h"
#include "fh_axes.h"

enum { FH_PLOG_READY, FH_PLOG_BLOCKED, FH_PLOG_STARTING, FH_PLOG_REC, FH_PLOG_STOPPING, FH_PLOG_SAVED, FH_PLOG_FAILED };
enum { FH_PLOG_WHY_NONE, FH_PLOG_WHY_ANALOG, FH_PLOG_WHY_SELINUX, FH_PLOG_WHY_FULL, FH_PLOG_WHY_TOOL, FH_PLOG_WHY_STOCK,
       FH_PLOG_WHY_CARD, FH_PLOG_WHY_RADIO, FH_PLOG_WHY_RUNNER, FH_PLOG_WHY_COUNT };

/* A place on the goggles where an antenna may be (antennas.txt): x right, y up in cm from the middle of the front, the
 * chain found there (-1: none yet), and whether the place is measured or a guess */
typedef struct { char label[16]; float x_cm, y_cm; int chain, known; } fh_ant_spot;
#define FH_SPOTS 8

/* Find: the hand over one spot; the chain whose level drops most, once it drops FH_FIND_DB or more */
enum { FH_FIND_OFF, FH_FIND_BASE, FH_FIND_WATCH, FH_FIND_NOLEVELS };
#define FH_FIND_DB 6
#define FH_FIND_BASE_MS 2000

/* One test of the four chains' levels: a baseline window (FH_FIND_BASE_MS, nothing covered), then a test window (a
 * 0.3 s average); the chain that dropped most and its margin over the next. Find runs one; a guided mapping can run
 * one per step of its list. */
typedef struct { int phase, n; uint64_t t0, t; float base[4], cur[4]; } fh_find;
void fh_find_start(fh_find *f, uint64_t now_ms);
void fh_find_feed(fh_find *f, uint64_t now_ms, const float db[4], int ok);
int  fh_find_result(const fh_find *f, float drop[4], float *margin);     /* the chain FH_FIND_DB or more down, or -1 */

/* What the screen shows. The app fills the levels in dBm (src_dbm) outside a run, and the attitude. */
typedef struct {
    int state, why, step, sel;
    int t_s, max_s, seg, restarts, pauses, flips, marks, gain, imu_hz;
    long lost;
    float card_mbs, size_mb, free_gb;
    float ant_db[4];
    int src_dbm, no_levels, no_signal;
    float ph[3], co[3];
    float yaw, pitch, roll;
    char last[32];
    int find, find_chain;               /* FH_FIND_*; the chain that dropped (-1 none) */
    float drop[4];                      /* dB under the start of Find */
    int nspots;
    fh_ant_spot spot[FH_SPOTS];
    fh_amap_view map;                    /* Map antennas, when map.on: the spots are then its six with its chains */
    fh_axes_view axes;                  /* Axes check, when axes.on */
    float mark_az, mark_el;             /* Axes check: the mark against the head, as the hunt's arrow takes it (the app's) */
} fh_plog_view;

typedef struct {
    void *ctx;
    int  (*read)(void *ctx, const char *path, char *buf, int n);        /* bytes, or -1 */
    int  (*list_locked)(void *ctx);                                     /* someone holds Analog FPV's list.lock */
    int  (*permissive)(void *ctx);                                      /* SELinux: 1, 0 enforcing, -1 unknown */
    long (*free_mb)(void *ctx);                                         /* on the card; 0 without one */
    int  (*tools)(void *ctx);                                           /* cov4, hold, the hook and the runner are there */
    int  (*start)(void *ctx, const char *dir, int mhz, int secs);       /* run-cov4.sh, detaching; 0 or -1 */
    int  (*started)(void *ctx, int *code);                              /* the runner's first half: 1 ended (code), 0 not yet */
    void (*lend)(void *ctx);                                            /* close the lease, keep the hunt's channel */
    void (*retake)(void *ctx);                                          /* the lease and its hold line again */
    int  (*ours)(void *ctx);                                            /* the hold is back and ours */
    int  (*is_cov4)(void *ctx, int pid);
    int  (*stop)(void *ctx, int pid);                                   /* SIGTERM, only to cov4; 0 or -1 */
    int  (*mkdir)(void *ctx, const char *path);
    int  (*append)(void *ctx, const char *path, const char *line);
    int  (*write)(void *ctx, const char *path, const char *text);
    void (*pause)(void *ctx, int on);                                   /* the engine and the radio log reader */
    void (*say)(void *ctx, const char *line);                           /* foxhunt.log and the session */
} fh_plog_io;

typedef struct {
    uint32_t seq;
    int state;                          /* FH_LIVE_* */
    int pid, gain, seg, restarts, pauses, flips, have_p, clip;
    char err[8];
    uint64_t t_ms, max_ms, lost, written, dropped;
    int p[4], ph[3], co[3];
} fh_plog_live;
enum { FH_LIVE_NONE, FH_LIVE_SEARCH, FH_LIVE_REC, FH_LIVE_ENDING, FH_LIVE_ENDED };

typedef struct {
    fh_plog_io io;
    char base[256], live_path[256], run_path[256], dir[320];
    int state, why, step, sel;
    int lent, stopped_by_us, marks, mhz, bw, max_s, hunting, over, attach;
    uint64_t t_state, t_seq, t_poll, t_written, t_status;
    int late;
    uint64_t written_prev;
    float card_mbs;
    fh_plog_live live;
    char status[256];
    int last_t_s;
    float last_mb;
    fh_find find;
    fh_amap map;
    fh_axes axes;
    int imu_hz, axes_saves;
    char data_dir[256], sess_dir[256];
    float acc[4], att[3], floor_db;
    int acc_n, acc_bad, map_table, map_saves, mark_n;
    uint64_t t_acc;
} fh_plog;

/* base: <card>/tinkerglass/foxhunt/phase; run_dir: the app's run dir (phase.live, phase.run) */
void fh_plog_init(fh_plog *p, const fh_plog_io *io, const char *base, const char *run_dir, int max_s);
/* The screen opens: on a log that runs (phase.run, a moving live file, its pid cov4) it attaches; else Ready. */
void fh_plog_open(fh_plog *p, uint64_t now_ms, int hunting, int over_picture);
/* A log that runs now, from the app's start (before the radio is asked for): 1 and its channel and width. Also a
 * log whose runner still holds list.lock without cov4 (it loads a hook): the app then waits for it as for its own. */
int  fh_plog_running(fh_plog *p, uint64_t now_ms, int *mhz, int *bw);
/* Every frame: hunting is the lease held and ours, over_picture Analog FPV's picture was there before it. */
void fh_plog_tick(fh_plog *p, uint64_t now_ms, int hunting, int over_picture, int mhz, int bw);
/* A key; 1 when the screen closes (back to the hunt). */
int  fh_plog_key(fh_plog *p, int key, uint64_t now_ms, int mhz, int bw);
/* The hunt lost the radio while a log ran (the flow gave up taking it back): Failed, the engine running again */
void fh_plog_abort(fh_plog *p, uint64_t now_ms);
/* The radio is not ours from Start to the end of Saving; the engine is paused then. */
int  fh_plog_busy(const fh_plog *p);
void fh_plog_view_of(const fh_plog *p, fh_plog_view *v);
/* The radio log's levels (dBm) every frame, for Find and Map; ok 0 while there are none */
void fh_plog_levels(fh_plog *p, uint64_t now_ms, const float db[4], int ok);
/* The head (degrees, yaw from the hunt's zero), the tracker's samples a second and the radio log's noise floor, every
 * frame, for Map and Axes check */
void fh_plog_attitude(fh_plog *p, uint64_t now_ms, float yaw, float pitch, float roll, int imu_hz, float floor_dbm);
/* Where Map writes: antennas.txt and antennas-phase.txt (data_dir), its table antmap-HHMMSS.txt (the session's dir).
 * map_saves counts the saves, so the app knows to read the spots again. */
void fh_plog_map_paths(fh_plog *p, const char *data_dir, const char *sess_dir);
/* antennas.txt: `spot <label> <x_cm> <y_cm> <chain|-> <known|guess>` per line, `_` in a label drawn as a space. Without
 * the file (or a spot in it), the six O4 antennas of a public teardown (foxhunt-research hw/antennas-g3): the two
 * folding ones, two in the brow piece, and two crossed in an X behind the nose-bridge cover (one place, "Nose"), none
 * with a chain: which four of the six the hook's chains are is not known */
int  fh_plog_spots(const char *text, fh_ant_spot *s, int max);
/* The same file from spots, for a mapping to save; bytes, or -1 when out is too small */
int  fh_plog_spots_format(const fh_ant_spot *s, int n, char *out, int max);
/* The panel row's value: "Off", "REC 02:13", or the state's word */
void fh_plog_panel_text(const fh_plog *p, char *out, int n);
int  fh_plog_parse_live(const char *text, fh_plog_live *l);

/* the words: the screen's, and tg ui's keys (plog.state, plog.why) */
static const char *const FH_PLOG_STATE_WORD[] = { "Ready", "Blocked", "Starting", "REC", "Saving", "Saved", "Failed" };
static const char *const FH_PLOG_STATE_KEY[] = { "ready", "blocked", "starting", "rec", "saving", "saved", "failed" };
static const char *const FH_PLOG_WHY_KEY[] = { "none", "analog", "selinux", "full", "tool", "stock", "card", "radio", "runner" };
static const char *const FH_PLOG_WHY_WORD[] = { "", "Needs ANALOG", "Needs laptop", "Card full", "No tool", "Radio reset", "Card error",
                                        "No radio", "Stopped" };
static const char *const FH_PLOG_WHY_FIX[] = { "", "Turn ANALOG on with a picture, then open Fox Hunt", "Plug into the laptop once after power-on",
                                       "Free 300 MB on the card", "Install Fox Hunt again",
                                       "Our hook did not load back. The radio reloads by itself: wait 30 s",
                                       "The card stopped taking data. The log is kept up to there",
                                       "The radio did not answer. Leave Fox Hunt and open it again",
                                       "The recorder stopped early. OK tries again" };

static inline const char *fh_plog_state_word(int s) { return s >= 0 && s <= FH_PLOG_FAILED ? FH_PLOG_STATE_WORD[s] : FH_PLOG_STATE_WORD[0]; }
static inline const char *fh_plog_state_key(int s) { return s >= 0 && s <= FH_PLOG_FAILED ? FH_PLOG_STATE_KEY[s] : FH_PLOG_STATE_KEY[0]; }
static inline const char *fh_plog_why_key(int w) { return w >= 0 && w < FH_PLOG_WHY_COUNT ? FH_PLOG_WHY_KEY[w] : FH_PLOG_WHY_KEY[0]; }
static inline const char *fh_plog_why_word(int w) { return w >= 0 && w < FH_PLOG_WHY_COUNT ? FH_PLOG_WHY_WORD[w] : FH_PLOG_WHY_WORD[0]; }
static inline const char *fh_plog_why_fix(int w) { return w >= 0 && w < FH_PLOG_WHY_COUNT ? FH_PLOG_WHY_FIX[w] : FH_PLOG_WHY_FIX[0]; }

#define FH_PLOG_CAPSUM "b1aadff1a92b632182d59820a59a61e69137c0c184de5dfb646e103e757d868f"
#endif
