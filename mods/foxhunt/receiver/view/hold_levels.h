// SPDX-License-Identifier: AGPL-3.0-or-later
/* Four-antenna levels written by a hold child to the analog dir's levels FIFO, for a mod that asks Analog FPV to hold
 * the radio (Fox Hunt). Pure record helpers; the FIFO itself is opened non-blocking and every field is fixed width.
 * magic 'ANL1'; p is the mean per-antenna power in 16-bit sample-squared units (8-bit dump bytes scaled by 16:
 * mean(I^2 + Q^2) * 256). gain is the receive gain in dB of those samples. */
#ifndef ANALOG_HOLD_LEVELS_H
#define ANALOG_HOLD_LEVELS_H
#include <stddef.h>
#include <stdint.h>
#include "radio.h"
#include "../../phaselog/cov4_dsp.h"

static inline uint32_t hold_power16(int64_t power, uint32_t n) {
    return (uint32_t)(power * 256 / n);
}

void hold_frame_cov(const radio_frame_t *f, cov4_sums *s, uint32_t p[4]);

#define HOLD_LEVEL_MAGIC 0x314c4e41u          /* "ANL1" little-endian */
#define HOLD_LEVEL_VERSION 1
#define HOLD_LEVEL_FLAG_CP 1                  /* powers from CP offload's MRC prelude */
#define HOLD_LEVEL_FLAG_RAW 2                 /* powers computed from raw IQ8X4 frames */
#define HOLD_LEVEL_FLAG_HB 0x40               /* headband switch mask in bits 4-5 (0..3) */
#define HOLD_LEVEL_HB(mask) (HOLD_LEVEL_FLAG_HB | (((uint32_t)(mask) & 3u) << 4))
#define HOLD_LEVEL_HB_OF(flags) (((flags) >> 4) & 3u)
#define HOLD_LEVEL_REC_SIZE 48

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint64_t t_mono_us;                       /* CLOCK_MONOTONIC of the samples */
    uint32_t p[4];                            /* mean per-antenna power, 16-bit sample squared */
    int32_t gain;                             /* receive gain, dB */
    uint16_t mhz;                             /* tuned channel */
    uint8_t flags;                            /* HOLD_LEVEL_FLAG_* */
    uint8_t bw;                               /* 10 or 20 MHz */
    uint8_t version;
    uint8_t reserved[7];
} hold_level_rec;

_Static_assert(sizeof(hold_level_rec) == HOLD_LEVEL_REC_SIZE, "ANL1 record size");
_Static_assert(offsetof(hold_level_rec, p) == 16, "ANL1 p offset");
_Static_assert(offsetof(hold_level_rec, gain) == 32, "ANL1 gain offset");
_Static_assert(offsetof(hold_level_rec, mhz) == 36, "ANL1 mhz offset");

/* One frame's four antenna powers in 16-bit sample-squared units. Returns 1 when the frame format carries them
 * (IQP_FMT_IQ8_MRC4 from the CP, or IQP_FMT_IQ8X4 when the CP is unavailable), 0 otherwise. */
int hold_frame_powers(const radio_frame_t *f, uint32_t p16[4], uint8_t *flags);
/* Creates the FIFO beside analog.status on first use; an existing FIFO is reused. 0 ok, -1 error. */
int hold_levels_make_fifo(const char *path);
void hold_level_fill(hold_level_rec *r, uint32_t seq, uint64_t t_mono_us, uint16_t mhz, uint8_t bw, int32_t gain,
                     uint8_t flags, const uint32_t p16[4]);
#endif
