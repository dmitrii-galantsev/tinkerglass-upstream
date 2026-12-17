// SPDX-License-Identifier: AGPL-3.0-or-later
/* The engine: ring, estimator, calibration run, range and the state machine over the front end's blocks. The only
 * unit that includes fh_est.h and fh_cal.h; fh_engine is opaque because it holds the estimator (about 100 KB). */
#ifndef FH_ENGINE_H
#define FH_ENGINE_H
#include <stdint.h>
#include "fh_cfg.h"
#include "fh_front.h"
#include "../log/fh_log.h"

enum { FH_LOG_OFF = UINT8_MAX };

enum { FH_LEVELS, FH_PHASE_FIX, FH_PHASE_ROUGH, FH_PHASE_SPREAD, FH_CP_FALLBACK };
static inline const char *fh_bearing_source(int source) {
    return source == FH_PHASE_FIX ? "Phase" : source == FH_PHASE_ROUGH ? "Rough" :
           source == FH_PHASE_SPREAD ? "Spread" : source == FH_CP_FALLBACK ? "CP" : "Levels";
}

enum { FH_ST_SEARCH, FH_ST_TURN, FH_ST_FIX, FH_ST_BEHIND, FH_ST_NEAR, FH_ST_LOST, FH_ST_NOCAL, FH_ST_STALE,
       FH_ST_PICK, FH_ST_CAL, FH_ST_COUNT };
/* fh_hud_in.src_state. FULL: DJI's radio log reached the last file of the boot; STOPPED: it stands still though the
 * radio is held. Both are the app's (the tail and the lease); the engine only sees the blocks come late. */
enum { FH_SRC_ST_OK, FH_SRC_ST_NOFILE, FH_SRC_ST_DENIED, FH_SRC_ST_LATE, FH_SRC_ST_NOCHAN, FH_SRC_ST_FULL, FH_SRC_ST_STOPPED };

/* what the HUD reads (a superset of a TRACE.md frame) */
typedef struct {
    uint64_t t_us; float q[4];                         /* attitude of the estimate's block */
    uint8_t state, has_cal, ambiguous, best, hub_ok, src_state, log_level, mark_flash;
    uint8_t bearing_source, level_swept, level_veto;
    float fix_u[3], sigma_deg, conf, alt_u[3];
    float ant_db[4], level_db, peak_db; uint8_t suspect[4];
    float ring_db[72]; uint8_t ring_seen[72]; float ring_az_deg, ring_quality;
    float heat_az[72];                                 /* azimuth marginal of the posterior, 0..1 */
    float dist_m, dist_f; int8_t trend; uint8_t band;
    int mhz; uint16_t mark_no; uint32_t log_mb, free_mb; int lag_ms;   /* levels late by this much (lower align_ms by it), INT_MIN = none */
    uint8_t cal_mode, cal_grade;                       /* the calibration in use: FH_CAL_QUICK or FULL, FH_CAL_ROUGH.. (0 none) */
    uint8_t shown;                                     /* with a calibration: 0 its arrow, 1 the sweep's bearing instead, 2 neither (turn the head) */
    /* Learn antennas. active: waiting for the start or turning; shown: the result stays up until it is closed.
     * fill: each cell's looks against what the mode asks, 0..1, [band * 24 + sector], bands up, level, down (Quick
     * uses the level band only). want: how to hold the head for the cells still missing. verdict: 0 running, FH_CAL_ROUGH.. when it gave a pattern, -1 failed (why says why);
     * kept: FH_CAL_KEEP or FH_CAL_WRITE_FAILED. xerr: the arrow's hold-out error, degrees. */
    struct { uint8_t active, shown, phase, mode, hint, want, why, kept; int8_t verdict;
             float fill[72], progress, beacon_az, beacon_el, rate_dps;
             float resid, split, discr, fb, cover, xerr; } cal;
} fh_hud_in;

enum { FH_CAL_QUICK, FH_CAL_FULL };
enum { FH_CAL_KEEP = 1, FH_CAL_WRITE_FAILED };
enum { FH_CAL_READY, FH_CAL_TURN, FH_CAL_DONE };
enum { FH_CAL_ROUGH = 1, FH_CAL_USABLE, FH_CAL_GOOD };
enum { FH_CAL_WANT_LEVEL, FH_CAL_WANT_DOWN, FH_CAL_WANT_UP };

#define FH_CAL_SECTORS 24
#define FH_CAL_BAND_EL 12
static inline int fh_cal_target(int band, int sector) {
    if (band == 1) return FH_CAL_WANT_LEVEL;
    if (sector <= 3 || sector >= 21) return band == 0 ? FH_CAL_WANT_DOWN : FH_CAL_WANT_UP;
    if (sector >= 9 && sector <= 15) return band == 0 ? FH_CAL_WANT_UP : FH_CAL_WANT_DOWN;
    return -1;
}
/* what stops the looks right now, most urgent first. RADIO: the radio log gives no levels (not the drone's doing);
 * SIGNAL: it does, and they are noise */
enum { FH_CAL_HINT_NONE, FH_CAL_HINT_RADIO, FH_CAL_HINT_SIGNAL, FH_CAL_HINT_FAR, FH_CAL_HINT_FAST, FH_CAL_HINT_LEVEL,
       FH_CAL_HINT_CLOSE, FH_CAL_HINT_STEEP };    /* STEEP: before the start, the head points too far off the horizon */
enum { FH_CAL_WHY_NONE, FH_CAL_WHY_RADIO, FH_CAL_WHY_SIGNAL, FH_CAL_WHY_FAR, FH_CAL_WHY_FAST, FH_CAL_WHY_TURN, FH_CAL_WHY_FACE,
       FH_CAL_WHY_CLOSE, FH_CAL_WHY_UNSTEADY };

/* Recorded in sessions as KEY records: append only. CAL_START opens Learn antennas in Quick, CAL_FULL in Full; CAL_AIM
 * takes where the head points as the beacon and starts the turn; CAL_END ends it early; CAL_CLOSE puts the result away. */
enum { FH_CMD_MARK, FH_CMD_REZERO, FH_CMD_CAL_START, FH_CMD_CAL_AIM, FH_CMD_CAL_END, FH_CMD_CAL_CANCEL,
       FH_CMD_WIGGLE, FH_CMD_LAGCHECK, FH_CMD_CONFIG, FH_CMD_CAL_FULL, FH_CMD_CAL_CLOSE };

/* fh_rec_mark.kind */
enum { FH_MARK_USER, FH_MARK_WIGGLE_START, FH_MARK_WIGGLE_END, FH_MARK_LAG_START, FH_MARK_LAG_END, FH_MARK_CAL_START,
       FH_MARK_CAL_AIM, FH_MARK_CAL_END };

typedef struct fh_engine fh_engine;

fh_engine *fh_engine_new(void);                                 /* NULL on no memory */
void fh_engine_free(fh_engine *e);
void fh_engine_init(fh_engine *e, const fh_cfg *c, const char *cal_path);
void fh_engine_set_log(fh_engine *e, fh_log *l);                /* NULL: no records */
void fh_engine_config(fh_engine *e, const fh_cfg *c);           /* live settings; FH_CMD_CONFIG applies them */
void fh_engine_held(fh_engine *e, int mhz);
void fh_engine_block(fh_engine *e, const fh_fblock *b);         /* ring, estimator, calibration; emits BLK/EST/POST/RING */
void fh_engine_cmd(fh_engine *e, int cmd, int arg);
void fh_engine_snapshot(const fh_engine *e, fh_hud_in *out);

#endif
