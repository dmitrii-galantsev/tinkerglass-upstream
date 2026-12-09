// SPDX-License-Identifier: AGPL-3.0-or-later
/* The engine: ring, estimator, calibration run, range and the state machine over the front end's blocks. The only
 * unit that includes fh_est.h and fh_cal.h; fh_engine is opaque because it holds the estimator (about 100 KB). */
#ifndef FH_ENGINE_H
#define FH_ENGINE_H
#include <stdint.h>
#include "fh_cfg.h"
#include "fh_front.h"
#include "../log/fh_log.h"

/* States as the prototype names them; BEHIND and NEAR are the HUD's, derived from FIX. */
enum { FH_ST_SEARCH, FH_ST_TURN, FH_ST_FIX, FH_ST_BEHIND, FH_ST_NEAR, FH_ST_LOST, FH_ST_NOCAL, FH_ST_STALE,
       FH_ST_PICK, FH_ST_CAL, FH_ST_COUNT };
/* fh_hud_in.src_state */
enum { FH_SRC_ST_OK, FH_SRC_ST_NOFILE, FH_SRC_ST_DENIED, FH_SRC_ST_LATE, FH_SRC_ST_NOCHAN };

/* what the HUD reads (a superset of a TRACE.md frame) */
typedef struct {
    uint64_t t_us; float q[4];                         /* attitude of the estimate's block */
    uint8_t state, has_cal, ambiguous, best, hub_ok, src_state, log_level, mark_flash;
    float fix_u[3], sigma_deg, conf, alt_u[3];
    float ant_db[4], level_db, peak_db; uint8_t suspect[4];
    float ring_db[72]; uint8_t ring_seen[72]; float ring_az_deg, ring_quality;
    float heat_az[72];                                 /* azimuth marginal of the posterior, 0..1 */
    float dist_m, dist_f; int8_t trend; uint8_t band;
    int mhz; uint16_t mark_no; uint32_t log_mb, free_mb; int lag_ms;   /* levels late by this much (lower align_ms by it), INT_MIN = none */
    struct { uint8_t active, turn; float looks[72]; float beacon_az, beacon_el, rate_dps;
             float resid, split, discr, fb, cover; int8_t verdict; } cal;
} fh_hud_in;

enum { FH_CMD_MARK, FH_CMD_REZERO, FH_CMD_CAL_START, FH_CMD_CAL_AIM, FH_CMD_CAL_END, FH_CMD_CAL_CANCEL,
       FH_CMD_WIGGLE, FH_CMD_LAGCHECK, FH_CMD_CONFIG };

/* fh_rec_mark.kind */
enum { FH_MARK_USER, FH_MARK_WIGGLE_START, FH_MARK_WIGGLE_END, FH_MARK_LAG_START, FH_MARK_LAG_END, FH_MARK_CAL_START,
       FH_MARK_CAL_AIM, FH_MARK_CAL_END };

typedef struct fh_engine fh_engine;

fh_engine *fh_engine_new(void);                                 /* NULL on no memory */
void fh_engine_free(fh_engine *e);
void fh_engine_init(fh_engine *e, const fh_cfg *c, const char *cal_path);
void fh_engine_set_log(fh_engine *e, fh_log *l);                /* NULL: no records */
void fh_engine_config(fh_engine *e, const fh_cfg *c);           /* live settings; FH_CMD_CONFIG applies them */
void fh_engine_block(fh_engine *e, const fh_fblock *b);         /* ring, estimator, calibration; emits BLK/EST/POST/RING */
void fh_engine_cmd(fh_engine *e, int cmd, int arg);
void fh_engine_snapshot(const fh_engine *e, fh_hud_in *out);

#endif
