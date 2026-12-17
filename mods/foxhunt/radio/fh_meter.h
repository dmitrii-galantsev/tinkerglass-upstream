// SPDX-License-Identifier: AGPL-3.0-or-later
/* Client of Fox Hunt's hold level FIFO (receiver/view/hold_levels.h): 48-byte fixed records, magic 'ANL1',
 * mean per-antenna power in 16-bit sample-squared units and the receive gain in dB. Pure parser and conversion; the
 * FIFO is non-blocking on both ends. */
#ifndef FH_METER_H
#define FH_METER_H
#include <stdint.h>
#include "fh_s2w.h"

#define FH_METER_MAGIC 0x314c4e41u
#define FH_METER_VERSION 1
#define FH_METER_REC_SIZE 48
#define FH_METER_FLAG_CP 1
#define FH_METER_FLAG_RAW 2
#define FH_METER_FLAG_HB 0x40               /* headband switch mask in bits 4-5 (0..3) */
#define FH_METER_HB_OF(flags) (((flags) >> 4) & 3u)
/* dBm = 10 log10(p / 2047^2) - gain - K. K follows the analog HUD's signal_db offset (20 log10(peak/2047) - gain
 * - 30) and puts the receiver noise floor near -90 dBm on the same hardware as DJI's S2Whole log. */
#define FH_METER_K_DB 30.0f

typedef struct {
    uint32_t magic, seq;
    uint64_t t_mono_us;
    uint32_t p[4];
    int32_t gain;
    uint16_t mhz;
    uint8_t flags, bw, version;
    uint8_t reserved[7];
} fh_meter_rec;

_Static_assert(sizeof(fh_meter_rec) == FH_METER_REC_SIZE, "ANL1 record size");

typedef struct {
    char path[320];
    int fd;
    uint8_t buf[4096];
    int have;
    uint64_t records, skipped, bad;
    uint32_t last_seq;
} fh_meter;

void fh_meter_init(fh_meter *m, const char *path);
int  fh_meter_is_open(const fh_meter *m);
int  fh_meter_open(fh_meter *m);
void fh_meter_close(fh_meter *m);
/* Reads what is available and returns the valid records parsed, up to max. Partial records stay buffered; bytes
 * before a magic are skipped and counted. */
int  fh_meter_read(fh_meter *m, fh_meter_rec *out, int max);
/* One record's antenna levels in dBm, -127 when not listening, clamped to -126..0. */
int  fh_meter_dbm(uint32_t p, int gain);
/* The record as a radio level sample on the front end's 1 ms tick grid. */
fh_s2w_level fh_meter_level(const fh_meter_rec *r);
#endif
