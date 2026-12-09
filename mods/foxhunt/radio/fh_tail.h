// SPDX-License-Identifier: AGPL-3.0-or-later
/* Follows the newest <blackbox_root>/<flight>/sdrs/S2Whole-*.log, read-only (O_RDONLY, no lock). */
#ifndef FH_TAIL_H
#define FH_TAIL_H
#include <stdint.h>

enum { FH_TAIL_OK = 0, FH_TAIL_NOFILE = -1, FH_TAIL_DENIED = -2, FH_TAIL_IO = -3 };
typedef struct fh_tail fh_tail;

fh_tail *fh_tail_open(const char *blackbox_root);                          /* starts at the end of the newest file */
/* Reads what was appended (up to max bytes). *switched: 1 when it moved to a newer file. Returns bytes or FH_TAIL_*;
 * errno holds the cause of FH_TAIL_DENIED and FH_TAIL_IO. */
int fh_tail_poll(fh_tail *t, uint8_t *out, int max, int *switched);
const char *fh_tail_name(const fh_tail *t);
uint64_t fh_tail_offset(const fh_tail *t);
uint32_t fh_tail_file_id(const fh_tail *t);
void fh_tail_close(fh_tail *t);

#endif
