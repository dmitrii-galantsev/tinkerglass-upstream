// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include "fh_cfg.h"

void fh_cfg_defaults(fh_cfg *out) {
    *out = (fh_cfg){ .arrow = FH_ARROW_3D, .minimap = FH_MAP_HEADING_UP, .peak_hold_s = 30, .bars = 1,
                     .target = FH_TARGET_STILL, .environment = FH_ENV_OPEN, .tx_power_mw = 0, .units = FH_UNITS_M,
                     .profile = 1, .expert = 0, .log = 1, .log_raw = 1, .log_cap_gb = 8, .align_ms = 40,
                     .noise_dbm = -90, .horizon = 0, .freq_mhz = 0, .width = 10, .headband = 0, .fps = 60 };
}

static int pick(const char *v, const char *const *opt, const int *val, int n, int dflt) {
    for (int i = 0; i < n; i++) if (!strcmp(v, opt[i])) return val[i];
    return dflt;
}

static int boolean(const char *v, int dflt) {
    if (!strcmp(v, "1") || !strcmp(v, "true")) return 1;
    if (!strcmp(v, "0") || !strcmp(v, "false")) return 0;
    return dflt;
}

static int integer(const char *v, int lo, int hi, int step, int dflt) {
    char *end;
    const long x = strtol(v, &end, 10);
    if (end == v || *end) return dflt;
    long r = x < lo ? lo : x > hi ? hi : x;
    if (step > 1) r = (r >= 0 ? r + step / 2 : r - step / 2) / step * step;
    return (int)r;
}

static int apply(fh_cfg *c, const fh_cfg *d, const char *k, const char *v) {
    static const char *const arrow[] = { "3D", "Flat", "Off" }, *const map[] = { "Heading up", "North up", "Off" },
                             *const peak[] = { "Off", "5 s", "30 s", "60 s" }, *const target[] = { "Still", "Moving" },
                             *const env[] = { "Open", "Trees", "Indoor" },
                             *const power[] = { "?", "25", "200", "400", "800", "1600" }, *const units[] = { "m", "ft" },
                             *const profile[] = { "Default", "2", "3" }, *const fps[] = { "30", "60" },
                             *const headband[] = { "Fold-outs", "Left headband", "Right headband", "Both headband", "Time-share" };
    static const int i3[] = { 0, 1, 2 }, peak_v[] = { 0, 5, 30, 60 }, power_v[] = { 0, 25, 200, 400, 800, 1600 },
                     profile_v[] = { 1, 2, 3 }, fps_v[] = { 30, 60 }, headband_v[] = { 0, 1, 2, 3, 4 };
    if (!strcmp(k, "arrow")) c->arrow = pick(v, arrow, i3, 3, d->arrow);
    else if (!strcmp(k, "minimap")) c->minimap = pick(v, map, i3, 3, d->minimap);
    else if (!strcmp(k, "peak_hold")) c->peak_hold_s = pick(v, peak, peak_v, 4, d->peak_hold_s);
    else if (!strcmp(k, "bars")) c->bars = boolean(v, d->bars);
    else if (!strcmp(k, "target")) c->target = pick(v, target, i3, 2, d->target);
    else if (!strcmp(k, "environment")) c->environment = pick(v, env, i3, 3, d->environment);
    else if (!strcmp(k, "tx_power")) c->tx_power_mw = pick(v, power, power_v, 6, d->tx_power_mw);
    else if (!strcmp(k, "units")) c->units = pick(v, units, i3, 2, d->units);
    else if (!strcmp(k, "profile")) c->profile = pick(v, profile, profile_v, 3, d->profile);
    else if (!strcmp(k, "expert")) c->expert = boolean(v, d->expert);
    else if (!strcmp(k, "log")) c->log = boolean(v, d->log);
    else if (!strcmp(k, "log_raw")) c->log_raw = boolean(v, d->log_raw);
    else if (!strcmp(k, "log_cap_gb")) c->log_cap_gb = integer(v, 1, 32, 1, d->log_cap_gb);
    else if (!strcmp(k, "align_ms")) c->align_ms = integer(v, -3000, 3000, 5, d->align_ms);
    else if (!strcmp(k, "noise_dbm")) c->noise_dbm = integer(v, -110, -70, 1, d->noise_dbm);
    else if (!strcmp(k, "horizon")) c->horizon = boolean(v, d->horizon);
    else if (!strcmp(k, "freq_mhz")) { const int f = integer(v, 0, 9999, 1, 0); c->freq_mhz = f >= 5470 && f <= 5969 ? f : 0; }
    else if (!strcmp(k, "width")) c->width = !strcmp(v, "20") ? 20 : !strcmp(v, "10") ? 10 : d->width;
    else if (!strcmp(k, "headband")) c->headband = pick(v, headband, headband_v, 5, d->headband);
    else if (!strcmp(k, "fps")) c->fps = pick(v, fps, fps_v, 2, d->fps);
    else return 0;
    return 1;
}

int fh_cfg_parse(const char *text, fh_cfg *out) {
    fh_cfg d;
    fh_cfg_defaults(&d);
    *out = d;
    int known = 0;
    for (const char *p = text; p && *p;) {
        const char *nl = strchr(p, '\n'), *end = nl ? nl : p + strlen(p);
        char line[256];
        size_t n = (size_t)(end - p);
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, p, n); line[n] = 0;
        p = nl ? nl + 1 : end;
        while (n && (line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = 0;
        char *k = line;
        while (*k == ' ' || *k == '\t') k++;
        char *eq = strchr(k, '=');
        if (!eq || *k == '#') continue;
        *eq = 0;
        char *v = eq + 1, *ke = eq;
        while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = 0;
        while (*v == ' ' || *v == '\t') v++;
        known += apply(out, &d, k, v);
    }
    return known;
}
