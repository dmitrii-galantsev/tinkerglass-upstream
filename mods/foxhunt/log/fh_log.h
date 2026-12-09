// SPDX-License-Identifier: AGPL-3.0-or-later
/* The session recorder: one byte queue drained by a writer thread into <dir>/<session>/fh-NNN.fhl, raw-NNN.bin and
 * meta.txt (app-plan 3.3). Session and file names are never DCF shaped. */
#ifndef FH_LOG_H
#define FH_LOG_H
#include <stdint.h>
#include "fh_rec.h"

typedef struct fh_log fh_log;
typedef struct { const char *dir; int raw; int cap_session_mb, cap_raw_mb, cap_total_mb, min_free_mb; } fh_log_opt;

fh_log *fh_log_open(const fh_log_opt *o, const char *build, const char *fw);    /* NULL: logging off, the app still runs */
const char *fh_log_session_dir(const fh_log *l);
void fh_log_put(fh_log *l, int type, const void *payload, int len);               /* any thread; never blocks; drops and counts */
void fh_log_put_at(fh_log *l, int type, uint64_t t_mono_us, const void *payload, int len);   /* replay and simulator */
void fh_log_raw(fh_log *l, const void *bytes, int len);
void fh_log_flush(fh_log *l);                                                      /* asks for an fsync (MARK) */
void fh_log_stats(const fh_log *l, uint64_t *bytes, uint32_t drops[FH_REC_DROP_N], int *level /* 0 all .. 3 minimum */);
void fh_log_close(fh_log *l);                                                      /* drains, final meta.txt */

#endif
