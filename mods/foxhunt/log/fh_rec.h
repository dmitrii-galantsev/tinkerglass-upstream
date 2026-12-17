// SPDX-License-Identifier: AGPL-3.0-or-later
/* The session log's record layouts, the one definition for the app, fhlog and the tests (app-plan 3.3; meaning in
 * data-review section 4). A record is F0 48 | type u8 | flags u8 | len u16 | t_mono_us u64 | payload[len] | crc16,
 * packed little endian; the crc (CRC-16/CCITT-FALSE) covers everything before it from the magic on. */
#ifndef FH_REC_H
#define FH_REC_H
#include <stddef.h>
#include <stdint.h>

#define FH_REC_MAGIC0 0xf0
#define FH_REC_MAGIC1 0x48
#define FH_REC_HEAD 14
#define FH_REC_TAIL 2
#define FH_REC_FMT 1
#define FH_REC_PAYLOAD_MAX 8192
#define FH_REC_DROP_N 20                    /* drop counters, indexed by type */
#define FH_REC_LVL_MAX 1024                 /* samples in one LVL record */
#define FH_REC_IMU_MAX 10
#define FH_REC_BLK_MAX 16
#define FH_REC_POST_N 1024
#define FH_REC_RING_N 72

enum fh_rec_type {
    FH_REC_HDR = 1, FH_REC_LVL, FH_REC_CHAN, FH_REC_IMU, FH_REC_BLK, FH_REC_EST, FH_REC_POST, FH_REC_RING,
    FH_REC_HUD, FH_REC_KEY, FH_REC_MARK, FH_REC_SYNC, FH_REC_CFG, FH_REC_CAL, FH_REC_SRC, FH_REC_SVC,
    FH_REC_STAT, FH_REC_TXT, FH_REC_PH, FH_REC_TYPES
};

#define FH_PACKED __attribute__((packed))

typedef struct FH_PACKED {
    uint8_t magic[2], type, flags;
    uint16_t len;
    uint64_t t_mono_us;
} fh_rec_head;

typedef struct FH_PACKED {
    uint16_t fmt, chunk;
    char session[24];
    uint64_t realtime_ns, mono_ns, boot_ns;
    char build[32], mod[16], fw[16];
} fh_rec_hdr;

typedef struct FH_PACKED {
    uint64_t sample_us;
    uint32_t p[4];
    uint16_t mhz;
    uint8_t bw, flags, min_coh;
    int8_t gain;
    uint8_t packet[7];
} fh_rec_ph;

typedef struct FH_PACKED { uint16_t tick; int8_t dbm[4]; } fh_rec_lvl_s;
typedef struct FH_PACKED {
    uint64_t t_read0_us, t_read1_us;
    uint32_t file_id;
    uint64_t file_off;
    uint16_t n;                             /* then n x fh_rec_lvl_s */
} fh_rec_lvl;

typedef struct FH_PACKED { uint16_t mhz, msg; uint64_t tick_unwrapped; } fh_rec_chan;

typedef struct FH_PACKED { uint32_t seq; uint64_t hub_t_us; uint32_t mcu_us; float q[4]; uint64_t recv_us; } fh_rec_imu_s;
typedef struct FH_PACKED { uint8_t n; } fh_rec_imu;     /* then n x fh_rec_imu_s, n <= FH_REC_IMU_MAX */

typedef struct FH_PACKED { int16_t mean_cdb; int8_t min, max; uint8_t sd_ddb; } fh_rec_blk_ant;
typedef struct FH_PACKED {
    uint64_t tick_c;
    uint32_t imu_seq;
    fh_rec_blk_ant ant[4];
    uint8_t valid, eta_255;       /* valid: FH_FB_* low bits, headband mask in bits 5-6, mixed bit 7 */
    int8_t r_100;
    uint8_t s_ddb;
} fh_rec_blk_s;
typedef struct FH_PACKED { uint8_t n; } fh_rec_blk;     /* then n x fh_rec_blk_s */

typedef struct FH_PACKED {
    float u[3], sigma_deg, conf, level, range_m, range_f, trend;
    uint8_t state, ambiguous, best;
    float ev[3], p, chi2, qs, innov[4];
} fh_rec_est;

typedef struct FH_PACKED { uint8_t member; float mu_min, mu_max; uint8_t post[FH_REC_POST_N]; } fh_rec_post;

typedef struct FH_PACKED { int16_t cdb[FH_REC_RING_N]; uint8_t looks[FH_REC_RING_N]; float az_deg, quality; } fh_rec_ring;

typedef struct FH_PACKED {
    uint32_t frame;
    uint16_t draw_us_d10, conv_us_d10, present_us_d10;
    uint32_t px;
    uint8_t boxes, dropped;
} fh_rec_hud;

typedef struct FH_PACKED { uint8_t key, state_before, state_after; } fh_rec_key;

typedef struct FH_PACKED { uint16_t number; uint8_t kind; float q[4]; int16_t block_cdb[4]; } fh_rec_mark;

typedef struct FH_PACKED {
    uint64_t realtime_ns, mono_ns, boot_ns, tick_unwrapped, tick_read_us;
    uint16_t tick_raw;
    uint32_t imu_seq, mcu_us;
    uint64_t imu_t_us;
    uint32_t file_id;
    uint64_t file_size, behind;
} fh_rec_sync;

enum { FH_SRC_OPEN = 1, FH_SRC_SWITCH, FH_SRC_TRUNC, FH_SRC_NOFILE, FH_SRC_DENIED, FH_SRC_IO, FH_SRC_FULL, FH_SRC_STOPPED,
       FH_SRC_METER };
typedef struct FH_PACKED { uint8_t event; int32_t err; uint32_t file_id; char name[64]; } fh_rec_src;

typedef struct FH_PACKED { uint8_t hub_state, analog_state; uint32_t free_mb; } fh_rec_svc;

typedef struct FH_PACKED {
    uint16_t q_lvl, q_imu;
    uint32_t drop[FH_REC_DROP_N];
    uint32_t cpu_ms[5];
    uint16_t est_us_d10;
    uint32_t s2w_skipped;
} fh_rec_stat;

/* CFG, CAL and TXT carry text without a terminating NUL. */

static inline uint16_t fh_crc16(const void *data, size_t n, uint16_t crc) {   /* start with 0xffff */
    const uint8_t *p = (const uint8_t *)data;
    while (n--) {
        crc ^= (uint16_t)(*p++ << 8);
        for (int i = 0; i < 8; i++) crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
    }
    return crc;
}

#endif
