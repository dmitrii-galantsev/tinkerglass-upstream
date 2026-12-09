// SPDX-License-Identifier: AGPL-3.0-or-later
/* The radio chip's receive gain, written into its SPI port (radio.c, gain_mode=direct).
 * Addresses, trigger words and registers are AnalG3N's (0x796935/AnalG3N, MIT, sdr/s2_ap_hook.c),
 * found on this radio at fw 01.00.1600. Its code table does not fit what the chips hold under our
 * search: measured on 2026-12-08 at 20 MHz, r25 is linear at about 2 dB a unit over 0x00..0x10 and
 * 0x40..0x55, bit 6 takes about 7 dB off, the search leaves codes in both halves, and the two chips
 * differ by 3. So a change steps each chip's own code from what the search left, in bits 0-4 only. */
#ifndef ANALOG_RFIC_H
#define ANALOG_RFIC_H
#include <stdint.h>

typedef struct { uint32_t addr, val; } rfic_w_t;

#define RFIC_DB_STEP   2        /* dB a code unit */
#define RFIC_TOP       0x17u    /* the highest bits 0-4 written: 0x17 already clips a link at -65 dB */
#define RFIC_WRITES    8u       /* a gain change on one chip: r25 and r2d, each triggered and its status cleared */
#define RFIC_WORDS_MAX 4u

#define RFIC_CTL       0x10u
#define RFIC_DAT       0x14u
#define RFIC_RDAT      0x18u
#define RFIC_TRG       0x1cu
#define RFIC_ST        0x44u
#define RFIC_CLR       0x50u
#define RFIC_ST_WRITE  2u
#define RFIC_ST_READ   4u
#define RFIC_REG_GAIN  0x25u
#define RFIC_REG_GAIN2 0x2du

static inline unsigned rfic_base(unsigned ch) { return ch ? 0x52009000u : 0x52008800u; }  /* CH0: RX0/RX1, CH1: ANT2/ANT3 */
static inline uint32_t rfic_trg(unsigned ch) { return ch ? 0x00a42021u : 0x00a42001u; }

/* Code units for a change of db, rounded half away from zero */
static inline int rfic_steps(int db) {
    return db >= 0 ? (db + RFIC_DB_STEP / 2) / RFIC_DB_STEP : -((-db + RFIC_DB_STEP / 2) / RFIC_DB_STEP);
}

/* base moved by steps in bits 0-4, held to 0..RFIC_TOP; bits 5-7 stay */
static inline uint32_t rfic_code(uint32_t base, int steps) {
    const int low = (int)(base & 0x1fu) + steps;
    return (base & 0xe0u) | (uint32_t)(low < 0 ? 0 : low > (int)RFIC_TOP ? (int)RFIC_TOP : low);
}

/* One register write: control, data, trigger. The caller watches the status word and clears it. */
static inline unsigned rfic_seq_word(unsigned ch, unsigned reg, uint32_t val, rfic_w_t *out, unsigned max) {
    const uint32_t b = rfic_base(ch);
    if (max < 3u) return 0;
    out[0].addr = b + RFIC_CTL; out[0].val = 0x00000780u;
    out[1].addr = b + RFIC_DAT; out[1].val = ((reg & 0x7fu) << 8) | (val & 0xffu);
    out[2].addr = b + RFIC_TRG; out[2].val = rfic_trg(ch);
    return 3u;
}

/* The read of one register; the value is at rfic_base(ch) + RFIC_RDAT once RFIC_ST_READ is up */
static inline unsigned rfic_seq_read(unsigned ch, unsigned reg, rfic_w_t *out, unsigned max) {
    const uint32_t b = rfic_base(ch);
    if (max < 3u) return 0;
    out[0].addr = b + RFIC_CTL; out[0].val = 0x00c00781u;
    out[1].addr = b + RFIC_DAT; out[1].val = 0x8000u | ((reg & 0x7fu) << 8);
    out[2].addr = b + RFIC_TRG; out[2].val = rfic_trg(ch);
    return 3u;
}

static inline unsigned rfic_seq_clear(unsigned ch, unsigned bit, rfic_w_t *out, unsigned max) {
    if (max < 1u) return 0;
    out[0].addr = rfic_base(ch) + RFIC_CLR;
    out[0].val = bit;
    return 1u;
}

/* Back to the control word of a write, which a read leaves changed */
static inline unsigned rfic_seq_idle(unsigned ch, rfic_w_t *out, unsigned max) {
    if (max < 1u) return 0;
    out[0].addr = rfic_base(ch) + RFIC_CTL;
    out[0].val = 0x00000780u;
    return 1u;
}

/* The whole change for one chip */
static inline unsigned rfic_plan_apply(unsigned ch, uint32_t c25, uint32_t c2d, rfic_w_t *out, unsigned max) {
    unsigned n = 0;
    if (max < RFIC_WRITES) return 0;
    n += rfic_seq_word(ch, RFIC_REG_GAIN, c25, out + n, max - n);
    n += rfic_seq_clear(ch, RFIC_ST_WRITE, out + n, max - n);
    n += rfic_seq_word(ch, RFIC_REG_GAIN2, c2d, out + n, max - n);
    n += rfic_seq_clear(ch, RFIC_ST_WRITE, out + n, max - n);
    return n;
}

#endif
