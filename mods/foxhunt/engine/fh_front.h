// SPDX-License-Identifier: AGPL-3.0-or-later
/* The front end: unwraps the radio tick, maps it onto CLOCK_MONOTONIC (lower envelope of read time minus tick over
 * 30 s, plus align_ms), smooths the IMU time the same way against mcu_us, and cuts 10 ms blocks of levels centred on
 * IMU sample times, with their statistics (eta_t, r, s, qs). Times in µs. */
#ifndef FH_FRONT_H
#define FH_FRONT_H
#include <stdint.h>
#include "../radio/fh_s2w.h"

#define FH_FRONT_LVL_N 8192                 /* level history, one per tick (ms) */
#define FH_FRONT_IMU_N 512                  /* IMU history: 4 s at 100 Hz plus slack */
#define FH_FRONT_ENV_N 30                   /* lower-envelope buckets of 1 s */
#define FH_FRONT_BLOCK_MS 10
#define FH_FRONT_LATE_US 3000000            /* levels this far behind: "Radio log late" */
#define FH_FRONT_GAP_US 500000              /* no samples this long: LOST or SEARCH */

typedef struct { uint64_t tick_c; uint64_t t_us; uint32_t imu_seq; float q[4];
                 float mean_db[4], sd_db[4]; int8_t mn[4], mx[4]; uint8_t valid; float eta_t, r, s, qs; int mhz; } fh_fblock;

typedef struct { uint64_t tick; int8_t dbm[4]; } fh_front_lvl_s;
typedef struct { uint32_t seq; uint64_t hub_t_us, t_us; uint64_t mcu_us; float q[4]; } fh_front_imu_s;
typedef struct { int64_t min_us; uint32_t sec; uint8_t used; } fh_front_env_s;

typedef struct {
    int align_ms;

    /* radio tick: unwrapped 16 bit ms counter and its map to monotonic time */
    uint16_t tick_last; uint64_t tick_hi; uint8_t tick_started;
    fh_front_env_s tick_env[FH_FRONT_ENV_N];
    int64_t tick_off_us;                    /* t_us = tick * 1000 + tick_off_us (align_ms included) */
    uint8_t tick_off_ok;
    uint64_t last_read_us;                  /* read time of the newest levels */

    /* IMU time: mcu_us unwrapped (32 bit), smoothed against hub_t_us */
    uint32_t mcu_last; uint64_t mcu_hi; uint8_t mcu_started;
    fh_front_env_s imu_env[FH_FRONT_ENV_N];
    int64_t imu_off_us;
    uint8_t imu_off_ok;

    /* histories, ring buffers indexed by count modulo size */
    fh_front_lvl_s lvl[FH_FRONT_LVL_N]; uint64_t lvl_n;
    fh_front_imu_s imu[FH_FRONT_IMU_N]; uint64_t imu_n;
    uint64_t imu_next;                      /* index of the next IMU sample to make a block for */

    /* channel: a change more than once in 2 s or any -127 in more than half a block invalidates */
    int mhz;
    uint64_t mhz_change_us[2];

    /* statistics behind eta_t, r, s and qs, per antenna */
    float st_prev_db[4], st_mean_db[4], st_var_db2[4], st_cov1_db2[4];
    float st_level_prev_db, st_qs_var;
    uint8_t st_started;
} fh_front;

void fh_front_init(fh_front *f, int align_ms);
void fh_front_levels(fh_front *f, const fh_s2w_level *v, int n, uint64_t t_read_end_us);
void fh_front_channel(fh_front *f, int mhz, uint64_t t_us);
void fh_front_imu(fh_front *f, uint32_t seq, uint64_t hub_t_us, uint32_t mcu_us, const float q[4]);
int  fh_front_next(fh_front *f, fh_fblock *out);       /* 1 while a complete block is ready */

#endif
