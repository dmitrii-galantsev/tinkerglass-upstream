// SPDX-License-Identifier: AGPL-3.0-or-later
/* H.264 after the take: the converter turns the raw fields of each take marked convert=1 into an MP4 (convert.c),
 * with the goggles' encoder and the fragmented MP4 writer of hwenc.c */
#ifndef ANALOG_CONVERT_H
#define ANALOG_CONVERT_H
#include <stddef.h>
#include <stdint.h>

/* analog_view convert <folder> <lock file> <control fd> <keep raw 0|1> */
int convert_main(int argc, char **argv);
enum { CONVERT_DONE = 0, CONVERT_STOPPED = 3, CONVERT_FAILED = 4 };

/* Over the control socket. To the converter: one byte each. From it: one line per message. */
#define CONVERT_STOP 'S'        /* stop within a picture and exit with work left */
#define CONVERT_PACE 'P'        /* at most analog_convert_fps_viewing pictures a second */
#define CONVERT_FAST 'U'        /* unpaced */

/* What a finished MP4 must be before the raw fields may go: structure, counts and durations */
typedef struct { uint64_t samples, units; const char *why; int stoppable; } convert_check_t;
int convert_verify(int fd, convert_check_t *c);

int hwenc_libs(void);
int hwenc_open(int out, unsigned lines, unsigned kbps);
int hwenc_picture(const uint8_t *field, uint64_t index);
int hwenc_end(void);
unsigned hwenc_pictures(void);
int hwenc_append(uint64_t at, unsigned fragments, const uint8_t *sps, size_t sps_n, const uint8_t *pps, size_t pps_n);
int hwenc_mismatch(void);
#endif
