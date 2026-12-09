// SPDX-License-Identifier: AGPL-3.0-or-later
/* The picture's settings from mod.json's config: the file the console and `tg config analog` write
 * (key=value, only the keys someone set). The viewer reads it at start and again every second. */
#ifndef ANALOG_SETTINGS_H
#define ANALOG_SETTINGS_H
#include "radio.h"

#define SETTINGS_FILE "analog.conf"     /* in TG_PATH_CONFIG, as for every mod's config */

typedef struct {
    int wide;           /* bandwidth: 20 MHz instead of 10 */
    int combined;
    int click_filter;   /* replace single-sample clicks (fm_cvbs_demod's despike) */
    int temporal;       /* mix still parts of the picture with the frame before (field_calm) */
    int recording;      /* what Record makes: SETTINGS_REC_* (record.c reads the same setting) */
} analog_settings_t;

static inline uint32_t settings_flags(const analog_settings_t *s) {
    return s->wide ? RADIO_FLAGS_20 : RADIO_FLAGS | (s->combined ? IQP_F_PAIR : 0u);
}

enum { SETTINGS_REC_DJI, SETTINGS_REC_H264, SETTINGS_REC_RAW };

/* Defaults for what the file does not say, or when there is no file (mod.json's) */
void settings_read(const char *path, analog_settings_t *s);
void settings_apply(const analog_settings_t *s, int *despike, int *calm);
#endif
