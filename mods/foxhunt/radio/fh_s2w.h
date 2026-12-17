// SPDX-License-Identifier: AGPL-3.0-or-later
/* Parser of the radio's S2Whole log records (framing in app-plan 3.2, from hw/s2whole_dump.py). Pure, no I/O. */
#ifndef FH_S2W_H
#define FH_S2W_H
#include <stdint.h>

#define FH_S2W_MAGIC0 0xf6
#define FH_S2W_MAGIC1 0x64
#define FH_S2W_LEN_MIN 24
#define FH_S2W_LEN_MAX 4096
#define FH_S2W_NOT_LISTENING (-127)
#define FH_S2W_MHZ_BASE 3186

enum { FH_S2W_MSG_LVL_1020 = 0x1020, FH_S2W_MSG_LVL_6085 = 0x6085, FH_S2W_MSG_LVL_6231 = 0x6231,
       FH_S2W_MSG_CHAN_6041 = 0x6041, FH_S2W_MSG_CHAN_6044 = 0x6044 };

typedef struct { uint16_t tick; int8_t dbm[4]; uint16_t mask; } fh_s2w_level;  /* -127: not listening; mask: headband switch mask 0..3 */
typedef struct {
    uint8_t buf[8192]; int have;                                           /* carry between feeds */
    uint64_t bytes, records, skipped;                                      /* counters */
    int mhz;                                                               /* last channel seen, 0 = none */
    uint16_t mhz_tick;
    uint64_t bad, overflow;                                                /* records with a lane outside -127..0; levels that did not fit out[] */
    fh_s2w_level pend; uint8_t pend_valid, pend_prio;                      /* the level of the newest tick, held until a later tick shows */
} fh_s2w;

void fh_s2w_init(fh_s2w *p);
/* Feed bytes as read; fills out[] (up to max) with one level per tick (0x6085 wins over 0x6231 over 0x1020 for
 * the same tick); returns the count. *chan_changed is set when the channel message changed mhz.
 * The newest tick is held back until a level of another tick arrives, so its records may span feeds; a feed of n
 * bytes yields at most n / 24 + 1 levels, anything beyond max is dropped and counted in overflow. */
int fh_s2w_feed(fh_s2w *p, const uint8_t *data, int n, fh_s2w_level *out, int max, int *chan_changed);
/* The stream ended (file switch, shutdown): emits the held level and drops a cut record into skipped. */
int fh_s2w_end(fh_s2w *p, fh_s2w_level *out, int max);

#endif
