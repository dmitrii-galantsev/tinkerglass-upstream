// SPDX-License-Identifier: AGPL-3.0-or-later
#include "settings.h"
#include <stdio.h>
#include <string.h>

static int on(const char *v, int dflt) {
    return v[0] == '1' ? 1 : v[0] == '0' ? 0 : dflt;
}

void settings_read(const char *path, analog_settings_t *s) {
    s->wide = 0;
    s->combined = 0;
    s->click_filter = 1;
    s->temporal = 1;
    s->recording = SETTINGS_REC_H264;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "bandwidth")) s->wide = !strncmp(v, "20", 2);
        if (!strcmp(line, "antennas")) s->combined = !strcmp(v, "2 combined");
        if (!strcmp(line, "click_filter")) s->click_filter = on(v, 1);
        if (!strcmp(line, "temporal_filter")) s->temporal = on(v, 1);
        static const char *const recordings[] = { [SETTINGS_REC_DJI] = "DJI 30 fps", [SETTINGS_REC_H264] = "H.264 full rate",
                                                  [SETTINGS_REC_RAW] = "Raw full rate" };
        for (int r = 0; !strcmp(line, "recording") && r < (int)(sizeof recordings / sizeof *recordings); r++)
            if (!strcmp(v, recordings[r])) s->recording = r;
    }
    fclose(f);
}

void settings_apply(const analog_settings_t *s, int *despike, int *calm) {
    *despike = s->click_filter;
    __atomic_store_n(calm, s->temporal, __ATOMIC_RELAXED);
}
