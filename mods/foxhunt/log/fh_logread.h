// SPDX-License-Identifier: AGPL-3.0-or-later
/* Reads a session's fh-NNN.fhl chunks in order: resyncs on the magic, checks the crc, skips damage and counts it. */
#ifndef FH_LOGREAD_H
#define FH_LOGREAD_H
#include <stdint.h>
#include "fh_rec.h"

typedef struct { int type, flags, len; uint64_t t_us; const uint8_t *payload; } fh_rec;
typedef struct fh_logread fh_logread;

fh_logread *fh_logread_open(const char *session_dir);
int fh_logread_next(fh_logread *r, fh_rec *out);       /* 1 record, 0 end, skips damage and counts it; payload valid until the next call */
uint64_t fh_logread_skipped(const fh_logread *r);       /* bytes skipped as damage */
void fh_logread_close(fh_logread *r);

#endif
