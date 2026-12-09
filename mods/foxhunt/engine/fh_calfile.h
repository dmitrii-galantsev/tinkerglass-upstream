// SPDX-License-Identifier: AGPL-3.0-or-later
/* The calibration file data/foxhunt/cal-<profile>.txt to and from a buffer (format in app-plan 3.4). */
#ifndef FH_CALFILE_H
#define FH_CALFILE_H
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

int fh_calfile_format(const fh_calfile *c, char *out, int max);          /* bytes, -1 too small */
int fh_calfile_parse(const char *text, int len, fh_calfile *c, char *why, int why_max);   /* 0 ok */

#endif
