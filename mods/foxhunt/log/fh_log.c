// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stddef.h>
#include "fh_log.h"

struct fh_log { int fd; };

fh_log *fh_log_open(const fh_log_opt *o, const char *build, const char *fw) { return NULL; }
const char *fh_log_session_dir(const fh_log *l) { return NULL; }
void fh_log_put(fh_log *l, int type, const void *payload, int len) {}
void fh_log_put_at(fh_log *l, int type, uint64_t t_mono_us, const void *payload, int len) {}
void fh_log_raw(fh_log *l, const void *bytes, int len) {}
void fh_log_flush(fh_log *l) {}
void fh_log_stats(const fh_log *l, uint64_t *bytes, uint32_t drops[FH_REC_DROP_N], int *level) {}
void fh_log_close(fh_log *l) {}
