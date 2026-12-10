// SPDX-License-Identifier: AGPL-3.0-or-later
/* cov4's files (README.md, "cov4: minutes of four-antenna covariances"). Little-endian, every record a multiple of
 * 8 bytes and starts with cov4_rec. Pairs in the order 01 02 03 12 13 23; C_ij = sum x_i conj(x_j). */
#ifndef COV4_FMT_H
#define COV4_FMT_H
#include <stdint.h>

#define COV4_MAGIC   0x34564f43u        /* "COV4" */
#define COV4_VERSION 1u
#define COV4_KIND_MAIN 1u               /* cov.bin: records */
#define COV4_KIND_DEC  2u               /* dec.bin: int16 [I0 Q0 .. I3 Q3] box sums of `dec` received samples */

#define COV4_F_DOTPROD 1u               /* processed with sdot (else smull) */
#define COV4_F_HUB     2u               /* head attitude asked for */
#define COV4_F_FIXED   4u               /* gain given, no search */

typedef struct {
    uint32_t magic, version, hdr_bytes, kind;
    uint32_t rate_hz, window, mhz;
    int32_t gain;
    uint32_t dec, bins, bin_every, flags;
    uint64_t t0_mono_us, t0_real_us;    /* the same moment on CLOCK_MONOTONIC and CLOCK_REALTIME */
    uint32_t snap_ms, snap_period_s;
    uint32_t frame_samples, pad;
    char rev[64];                       /* the hook's commit (REV next to cov4), or empty */
    uint8_t reserved[256 - 80 - 64];
} cov4_hdr;
_Static_assert(sizeof(cov4_hdr) == 256, "cov4_hdr");

enum { COV4_WIN = 1, COV4_IMU, COV4_GAP, COV4_STAT, COV4_EVENT, COV4_BINS, COV4_SNAP, COV4_FLIP, COV4_MARK };

typedef struct { uint16_t type, len; } cov4_rec;    /* len: the whole record, this included */

#define COV4_WF_CLIP 1u                 /* some component reached 127 (or -128, counted as -127) */
#define COV4_WF_GAIN 2u                 /* the gain epoch changed inside the window */
typedef struct {
    cov4_rec r;
    uint32_t seq;                       /* window number */
    uint64_t sample;                    /* received samples before the window */
    uint64_t stream;                    /* the same on the stream's clock: lost samples counted */
    uint64_t fr_t_us;                   /* CLOCK_MONOTONIC when the frame with the window's last sample arrived */
    uint64_t fr_end;                    /* stream index just past that frame */
    uint32_t n, lost;                   /* samples in the window, samples lost inside it */
    uint16_t gaps; int8_t gain; uint8_t flags;
    uint8_t peak[4];                    /* max |I|, |Q| per chain */
    uint32_t seg;                       /* stream segment: + 1 at every restart of the radio's stream and every receiver
                                           pause (a new receive window: a new sign epoch) */
    uint32_t frame;                     /* frames received before the one with the window's last sample */
    uint16_t hseq, pad16; uint32_t pad; /* the hook's frame counter of that frame */
    uint32_t clip[4];                   /* components (I or Q) at |127| per chain */
    int64_t pw[4], re[6], im[6];
} cov4_win;
_Static_assert(sizeof(cov4_win) == 216, "cov4_win");

typedef struct {
    cov4_rec r;
    uint32_t seq;                       /* the hub's sample counter */
    uint32_t mcu_t_us, pad;
    uint64_t hub_t_us;                  /* CLOCK_MONOTONIC when the hub got it */
    uint64_t recv_us;                   /* CLOCK_MONOTONIC when cov4 got it */
    float q[4];                         /* w x y z, tg_hub.h */
} cov4_imu;
_Static_assert(sizeof(cov4_imu) == 48, "cov4_imu");

#define COV4_GF_PAUSE 1u                /* the receiver paused (the search was not held): a new segment starts here */
typedef struct {
    cov4_rec r;
    uint32_t missing;                   /* frames missing from the sequence */
    uint64_t sample, stream, t_us;      /* where (received, stream index after the gap), frame arrival */
    uint32_t lost, flags;               /* samples the radio reports missing; COV4_GF_* */
} cov4_gap;
_Static_assert(sizeof(cov4_gap) == 40, "cov4_gap");

typedef struct {
    cov4_rec r;
    uint32_t pad0;
    uint64_t t_us, sample, stream;
    /* radio.c: frames, frames it dropped because we were late, stream restarts, failed */
    uint32_t frames, overruns, restarts, failed;
    uint64_t ring_lost, paused;         /* samples lost to the hook's ring, to receiver pauses */
    uint32_t pauses, gains;
    /* ours */
    uint64_t proc_cpu_us, cpu_us;       /* the processing thread's CPU time, the process's */
    uint64_t written[3], dropped[3];    /* bytes: cov.bin, dec.bin, snapshots */
    uint64_t write_us;                  /* time spent inside write() */
    uint32_t write_max_us, queue_max;   /* longest write(), most blocks waiting */
    uint32_t imu, imu_lost, imu_dropped, hub_state; /* IMU records, hub seq gaps, lost here, last hub status */
    uint32_t snaps, snaps_skipped, flips, pad1;
    uint64_t seq_missing;               /* frames missing from the hook's sequence */
} cov4_stat;
_Static_assert(sizeof(cov4_stat) == 192, "cov4_stat");

#define COV4_TEXT_MAX 120
typedef struct {
    cov4_rec r;
    uint32_t pad;
    uint64_t t_us, stream;
    char text[COV4_TEXT_MAX];           /* NUL-terminated; len trims it to a multiple of 8 */
} cov4_event;

/* After a window when --bins: K bins (FFT order: 0, 1, .. K/2-1, -K/2, .. -1) x 16 floats: pw[4], re[6], im[6] */
typedef struct {
    cov4_rec r;
    uint32_t seq;
    uint16_t k, blocks; uint32_t pad;   /* bins, FFT blocks summed */
    float v[];
} cov4_bins;
_Static_assert(sizeof(cov4_bins) == 16, "cov4_bins");

typedef struct {
    cov4_rec r;
    uint32_t index;                     /* snap-NNNN.cs8 */
    uint64_t sample, stream, t_us;      /* its first sample; arrival of its first frame */
    uint32_t samples, lost;             /* in the file; lost inside it (not filled) */
} cov4_snap;
_Static_assert(sizeof(cov4_snap) == 40, "cov4_snap");

/* A pair's phase moved by more than 120 degrees from one window to the next, both windows coherent */
typedef struct {
    cov4_rec r;
    uint32_t seq;                       /* the window after the jump */
    uint64_t stream;
    uint32_t pairs, chains;             /* bits: pairs that jumped (01 = bit 0 ..), chains that explain them (0 if none) */
    float dphi[6];                      /* degrees, every pair */
} cov4_flip;
_Static_assert(sizeof(cov4_flip) == 48, "cov4_flip");

/* A button event from /dev/input (read only, not grabbed) */
typedef struct {
    cov4_rec r;
    uint16_t dev, code;                 /* /dev/input/event<dev>, key code (contract/device.json "keys") */
    int32_t value;                      /* 1 down, 0 up, 2 repeat */
    uint32_t pad;
    uint64_t ev_us;                     /* the kernel's timestamp, CLOCK_MONOTONIC */
    uint64_t recv_us;                   /* CLOCK_MONOTONIC when cov4 read it */
} cov4_mark;
_Static_assert(sizeof(cov4_mark) == 32, "cov4_mark");

#endif
