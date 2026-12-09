// SPDX-License-Identifier: AGPL-3.0-or-later
/* Follows the newest <blackbox_root>/<flight>/sdrs/S2Whole-*.log, read-only (O_RDONLY, no lock). */
#ifndef FH_TAIL_H
#define FH_TAIL_H
#include <stdint.h>

enum { FH_TAIL_OK = 0, FH_TAIL_NOFILE = -1, FH_TAIL_DENIED = -2, FH_TAIL_IO = -3 };
typedef struct fh_tail fh_tail;

fh_tail *fh_tail_open(const char *blackbox_root);                          /* starts at the end of the newest file */
/* Reads what was appended (up to max bytes). *switched: 1 when it moved to a newer file. Returns bytes or FH_TAIL_*;
 * errno holds the cause of FH_TAIL_DENIED and FH_TAIL_IO. The old file is read to its end first; bytes returned
 * together with *switched belong to the new file. A newer file seen after the open is read from its start.
 * fh_tail_open returns a handle even when nothing is there yet (poll then answers FH_TAIL_NOFILE or FH_TAIL_DENIED
 * and retries once a second); NULL only for a NULL root or no memory. */
int fh_tail_poll(fh_tail *t, uint8_t *out, int max, int *switched);
const char *fh_tail_name(const fh_tail *t);                                /* base name of the current file, NULL if none */
uint64_t fh_tail_offset(const fh_tail *t);                                 /* bytes of the current file consumed */
uint32_t fh_tail_file_id(const fh_tail *t);                                /* flight number << 16 | file number, from the name */
void fh_tail_close(fh_tail *t);

#endif
