// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stddef.h>
#include "fh_tail.h"

struct fh_tail { int fd; };

fh_tail *fh_tail_open(const char *blackbox_root) { return NULL; }
int fh_tail_poll(fh_tail *t, uint8_t *out, int max, int *switched) { return FH_TAIL_NOFILE; }
const char *fh_tail_name(const fh_tail *t) { return NULL; }
uint64_t fh_tail_offset(const fh_tail *t) { return 0; }
uint32_t fh_tail_file_id(const fh_tail *t) { return 0; }
void fh_tail_close(fh_tail *t) {}
