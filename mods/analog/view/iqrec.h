// SPDX-License-Identifier: AGPL-3.0-or-later
/* iqrec.c: `analog_view -o FILE` writes every frame the radio delivers (struct iqp_frame_hdr and its n payload bytes),
 * the format `-r FILE` plays back. A thread of its own writes from a ring; a frame that does not fit is dropped whole
 * and counted, so the radio and the decoder never wait for the file. */
#ifndef ANALOG_IQREC_H
#define ANALOG_IQREC_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "iq_pack.h"

#define IQREC_RING (32u << 20)          /* about 2 s at 15.36 Msps, one byte a sample */

typedef struct { uint64_t frames, bytes, dropped, dropped_bytes; int failed; } iqrec_stats_t;

int  iqrec_open(const char *path, size_t ring);     /* "-": standard output */
void iqrec_put(const struct iqp_frame_hdr *h);      /* the header with its payload right behind it */
void iqrec_close(iqrec_stats_t *s);                 /* writes what the ring holds, then stops */
/* One frame of a recording into buf: 1, 0 at the end, -1 for a broken frame */
int  iqrec_read(FILE *fp, void *buf, size_t cap);
#ifdef IQREC_TEST
void iqrec_test_stall(int on);
#endif
#endif
