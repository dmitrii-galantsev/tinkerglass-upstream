// SPDX-License-Identifier: AGPL-3.0-or-later
/* The calibration file data/foxhunt/cal-<profile>.txt to and from a buffer (format in app-plan 3.4). */
#ifndef FH_CALFILE_H
#define FH_CALFILE_H
#include <stddef.h>
#include <stdint.h>

#define FH_CALFILE_VERSION 3         /* 3: aimed within 15 degrees of the horizon, and the level's lobe stored */
#define FH_CALFILE_ANT 4
#define FH_CALFILE_COEF 25
#define FH_CALFILE_MASK_EL 37
#define FH_CALFILE_MASK_AZ 73

/* What a run scored. xerr: the arrow's hold-out error in degrees (fh_cal.h); split: the two half fits' difference;
 * discr: the pattern's spread over directions; fb: level facing the beacon over level facing away; resid: one look's
 * scatter around the fit (how rough the place was; it does not gate); cover: percent of the cells the mode asks for
 * (Quick: 24 sectors around; Full: those, and the cells of the bands above and below that a pitched turn reaches). */
typedef struct { float resid, split, discr, fb, cover, xerr; } fh_calscore;

typedef struct { int version, order, freq_mhz, looks, mode, grade, room; long made; char pol[8], fw[16];
                 fh_calscore score; float rho;
                 float lobe_deg, lobe_db;       /* where in the head frame the four antennas' sum is strongest (azimuth), and by how much */
                 double coef[FH_CALFILE_ANT][FH_CALFILE_COEF];
                 uint8_t mask[FH_CALFILE_MASK_EL][FH_CALFILE_MASK_AZ]; } fh_calfile;

/* 0 failed, 1 rough, 2 usable, 3 good; mode 0 Quick, 1 Full. The limits come from the field sessions of 2026-12-10
 * (a 25 mW beacon 2 to 4 m off: xerr 5 to 10, split 0.6 to 1.4, discr 3 to 6, fb 2 to 16, resid 3.9 to 5.1; shuffled
 * levels give xerr 80 and discr 0.8) and from the simulated goggles. A Quick is rough whatever it scores: in the
 * field its pattern pointed the same run's later levels to 15 degrees, but a run made at another head pitch to 100. */
#define FH_CALFILE_FB_MIN 1.0f
int fh_calfile_room(const fh_calscore *s);
int fh_calfile_grade(const fh_calscore *s, int mode);
float fh_calfile_cover_min(int mode);
uint32_t fh_crc32(const void *data, size_t n);

int fh_calfile_format(const fh_calfile *c, char *out, int max);          /* bytes, -1 too small */
int fh_calfile_parse(const char *text, int len, fh_calfile *c, char *why, int why_max);   /* 0 ok */

#endif
