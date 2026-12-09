// SPDX-License-Identifier: AGPL-3.0-or-later
/* The calibration file data/foxhunt/cal-<profile>.txt to and from a buffer (format in app-plan 3.4). */
#ifndef FH_CALFILE_H
#define FH_CALFILE_H
#include <stddef.h>
#include <stdint.h>

#define FH_CALFILE_VERSION 1
#define FH_CALFILE_ANT 4
#define FH_CALFILE_COEF 25
#define FH_CALFILE_MASK_EL 37
#define FH_CALFILE_MASK_AZ 73

typedef struct { int version, order, freq_mhz, looks; long made; char pol[8], fw[16];
                 float resid, split, discr, fb, cover, rho;
                 double coef[FH_CALFILE_ANT][FH_CALFILE_COEF];
                 uint8_t mask[FH_CALFILE_MASK_EL][FH_CALFILE_MASK_AZ]; } fh_calfile;

/* Design 3.1's score table: 2 pass, 1 usable, 0 failed. resid, split, discr, fb in dB, cover in percent. The
 * simulated goggles of layout 1 learn well with a 4 to 6 dB composite front to back, so usable starts at 3 dB. */
#define FH_CALFILE_FB_USABLE 3.0f
int fh_calfile_verdict(float resid, float split, float discr, float fb, float cover);
uint32_t fh_crc32(const void *data, size_t n);

int fh_calfile_format(const fh_calfile *c, char *out, int max);          /* bytes, -1 too small */
int fh_calfile_parse(const char *text, int len, fh_calfile *c, char *why, int why_max);   /* 0 ok */

#endif
