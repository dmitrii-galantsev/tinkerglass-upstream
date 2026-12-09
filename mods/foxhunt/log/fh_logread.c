// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stddef.h>
#include "fh_logread.h"

struct fh_logread { int fd; };

fh_logread *fh_logread_open(const char *session_dir) { return NULL; }
int fh_logread_next(fh_logread *r, fh_rec *out) { return 0; }
uint64_t fh_logread_skipped(const fh_logread *r) { return 0; }
void fh_logread_close(fh_logread *r) {}
