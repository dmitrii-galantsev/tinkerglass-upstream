/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "tgc.h"

static int raced_cfg_get_many(const char *mod, int count, const char *const *keys, char *const *out, size_t n);
#define tgc_cfg_get_many raced_cfg_get_many
#define main settings_main
#include "../settings.c"
#undef main
#undef tgc_cfg_get_many

/* Return the old read, then replace the file before init finishes. */
static int raced_cfg_get_many(const char *mod, int count, const char *const *keys, char *const *out, size_t n) {
    int rc = tgc_cfg_get_many(mod, count, keys, out, n);
    const char *path = getenv("TG_RACE_CONF");
    if (path && *path) {
        if (tgc_write_str(path, "picture_tuning=On\n") < 0) return -1;
        unsetenv("TG_RACE_CONF");
    }
    return rc;
}

int main(void) {
    if (init_state() < 0 || g_nmods != 1) return 2;
    char before[TGC_CFG_VALUE];
    snprintf(before, sizeof before, "%s", g_mods[0].f[0].value);
    console_t c = { .page = -1, .sect = -1, .follow = { .i = -1 }, .action = ACT_NONE };
    int changed = refresh_configs(&c, tgc_mono_ms());
    const char *after = g_mods[0].f[0].value;
    printf("%s %d %s\n", before, changed, after);
    return strcmp(before, "Off") || changed != 1 || strcmp(after, "On");
}
