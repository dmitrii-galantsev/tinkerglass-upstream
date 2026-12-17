// SPDX-License-Identifier: AGPL-3.0-or-later
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fh_calfile.h"
#include "../core/fh_sh.h"

_Static_assert(FH_CALFILE_COEF == FH_SH_N, "the file stores the harmonics fh_sh.h evaluates");

uint32_t fh_crc32(const void *data, size_t n) {
    const uint8_t *p = data;
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1;
    }
    return ~c;
}

float fh_calfile_cover_min(int mode) { return mode ? 60 : 80; }

static int legacy_grade(const fh_calscore *s, int mode) {
    if (!(s->cover >= fh_calfile_cover_min(mode) && s->fb >= FH_CALFILE_FB_MIN && s->discr >= 1.5f && s->split <= 3 && s->xerr <= 30)) return 0;
    if (!mode) return 1;
    return s->cover >= 85 && s->xerr <= 10 && s->split <= 1.2f ? 3 : s->xerr <= 20 && s->split <= 2 ? 2 : 1;
}

int fh_calfile_room(const fh_calscore *s) {
    return s->fb < 8 || s->discr < 3.5f || s->split > 1.5f || s->resid > 5;
}

int fh_calfile_grade(const fh_calscore *s, int mode) {
    const int grade = legacy_grade(s, mode);
    return grade == 3 && fh_calfile_room(s) ? 2 : grade;
}

typedef struct { char *p; int n, max, over; } out_t;

static void put(out_t *o, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(o->p + o->n, o->n < o->max ? (size_t)(o->max - o->n) : 0, fmt, ap);
    va_end(ap);
    if (k < 0 || o->n + k >= o->max) o->over = 1;
    o->n += k > 0 ? k : 0;
}

static long cdb(float x) { return lround(x * 100); }

int fh_calfile_format(const fh_calfile *c, char *out, int max) {
    out_t o = { out, 0, max, 0 };
    put(&o, "v=%d\nfw=%s\nmade=%ld\nfreq=%d\npol=%s\norder=%d\nlooks=%d\nmode=%d\ngrade=%d\ncover=%ld\n", c->version, c->fw,
        c->made, c->freq_mhz, c->pol, c->order, c->looks, c->mode, c->grade, lround(c->score.cover));
    put(&o, "environment=%s\n", c->room || fh_calfile_room(&c->score) ? "room" : "open");
    put(&o, "xerr=%ld\nresid=%ld\nsplit=%ld\ndiscr=%ld\nfb=%ld\nrho=%ld\nlobe=%ld\nlobe_db=%ld\n", cdb(c->score.xerr), cdb(c->score.resid),
        cdb(c->score.split), cdb(c->score.discr), cdb(c->score.fb), lround(c->rho * 100), cdb(c->lobe_deg), cdb(c->lobe_db));
    for (int i = 0; i < FH_CALFILE_ANT; i++) {
        put(&o, "ant.%d=", i);
        for (int j = 0; j < FH_CALFILE_COEF; j++) put(&o, "%s%lld", j ? " " : "", llround(c->coef[i][j] * 1000));
        put(&o, "\n");
    }
    for (int e = 0; e < FH_CALFILE_MASK_EL; e++) {
        char row[FH_CALFILE_MASK_AZ + 1];
        for (int a = 0; a < FH_CALFILE_MASK_AZ; a++) row[a] = c->mask[e][a] ? '1' : '0';
        row[FH_CALFILE_MASK_AZ] = 0;
        put(&o, "mask.%02d=%s\n", e, row);
    }
    if (o.over) return -1;
    put(&o, "crc=%08x\n", (unsigned)fh_crc32(out, (size_t)o.n));
    return o.over ? -1 : o.n;
}

static int fail(char *why, int why_max, const char *fmt, const char *arg) {
    if (why && why_max > 0) snprintf(why, (size_t)why_max, fmt, arg);
    return -1;
}

static int num(const char *v, long *x) {
    char *end;
    *x = strtol(v, &end, 10);
    return end != v && !*end;
}

int fh_calfile_parse(const char *text, int len, fh_calfile *c, char *why, int why_max) {
    memset(c, 0, sizeof *c);
    enum { K_V = 1, K_FREQ = 2, K_ORDER = 4, K_RESID = 8, K_SPLIT = 16, K_DISCR = 32, K_FB = 64, K_COVER = 128, K_MODE = 256,
           K_GRADE = 512, K_XERR = 1024, K_ALL = 2047 };
    int tagged = 0;
    int have = 0, ant = 0, crc_ok = -1;
    uint64_t mask_rows = 0;
    char line[640];
    for (int p = 0; p < len;) {
        int e = p;
        while (e < len && text[e] != '\n') e++;
        const int n = e - p;
        if (n >= (int)sizeof line) return fail(why, why_max, "line too long at %s", "byte");
        memcpy(line, text + p, (size_t)n); line[n] = 0;
        const int start = p;
        p = e + 1;
        char *eq = strchr(line, '=');
        if (!eq) { if (n) return fail(why, why_max, "bad line: %s", line); continue; }
        *eq = 0;
        const char *k = line, *v = eq + 1;
        long x;
        if (!strcmp(k, "crc")) {
            char *end;
            const unsigned long want = strtoul(v, &end, 16);
            crc_ok = end != v && !*end && want == fh_crc32(text, (size_t)start);
            break;
        }
        if (crc_ok != -1) continue;
        if (!strcmp(k, "v")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->version = (int)x; have |= K_V; }
        else if (!strcmp(k, "fw")) snprintf(c->fw, sizeof c->fw, "%s", v);
        else if (!strcmp(k, "environment")) {
            tagged = 1;
            c->room = !strcmp(v, "room");
            if (!c->room && strcmp(v, "open")) return fail(why, why_max, "bad %s", k);
        }
        else if (!strcmp(k, "pol")) snprintf(c->pol, sizeof c->pol, "%s", v);
        else if (!strcmp(k, "made")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->made = x; }
        else if (!strcmp(k, "freq")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->freq_mhz = (int)x; have |= K_FREQ; }
        else if (!strcmp(k, "order")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->order = (int)x; have |= K_ORDER; }
        else if (!strcmp(k, "looks")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->looks = (int)x; }
        else if (!strcmp(k, "mode")) { if (!num(v, &x) || x < 0 || x > 1) return fail(why, why_max, "bad %s", k); c->mode = (int)x; have |= K_MODE; }
        else if (!strcmp(k, "grade")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->grade = (int)x; have |= K_GRADE; }
        else if (!strcmp(k, "cover")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->score.cover = (float)x; have |= K_COVER; }
        else if (!strcmp(k, "xerr")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->score.xerr = x / 100.f; have |= K_XERR; }
        else if (!strcmp(k, "resid")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->score.resid = x / 100.f; have |= K_RESID; }
        else if (!strcmp(k, "split")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->score.split = x / 100.f; have |= K_SPLIT; }
        else if (!strcmp(k, "discr")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->score.discr = x / 100.f; have |= K_DISCR; }
        else if (!strcmp(k, "fb")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->score.fb = x / 100.f; have |= K_FB; }
        else if (!strcmp(k, "rho")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->rho = x / 100.f; }
        else if (!strcmp(k, "lobe")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->lobe_deg = x / 100.f; }
        else if (!strcmp(k, "lobe_db")) { if (!num(v, &x)) return fail(why, why_max, "bad %s", k); c->lobe_db = x / 100.f; }
        else if (!strncmp(k, "ant.", 4) && k[4] >= '0' && k[4] < '0' + FH_CALFILE_ANT && !k[5]) {
            const int i = k[4] - '0';
            const char *s = v;
            for (int j = 0; j < FH_CALFILE_COEF; j++) {
                char *end;
                const long long m = strtoll(s, &end, 10);
                if (end == s) return fail(why, why_max, "bad coefficient in %s", k);
                c->coef[i][j] = m / 1000.0;
                s = end;
            }
            if (*s) return fail(why, why_max, "too many coefficients in %s", k);
            ant |= 1 << i;
        } else if (!strncmp(k, "mask.", 5)) {
            if (!num(k + 5, &x) || x < 0 || x >= FH_CALFILE_MASK_EL || (int)strlen(v) != FH_CALFILE_MASK_AZ)
                return fail(why, why_max, "bad %s", k);
            for (int a = 0; a < FH_CALFILE_MASK_AZ; a++) {
                if (v[a] != '0' && v[a] != '1') return fail(why, why_max, "bad %s", k);
                c->mask[x][a] = (uint8_t)(v[a] == '1');
            }
            mask_rows |= 1ull << x;
        }
    }
    if (crc_ok != 1) return fail(why, why_max, "%s", crc_ok < 0 ? "no crc" : "bad crc");
    if (!(have & K_V) || c->version != FH_CALFILE_VERSION) return fail(why, why_max, "%s", "version");
    if (have != K_ALL || ant != (1 << FH_CALFILE_ANT) - 1 || mask_rows != (1ull << FH_CALFILE_MASK_EL) - 1)
        return fail(why, why_max, "%s", "incomplete");
    if (c->order != FH_SH_L) return fail(why, why_max, "%s", "order");
    for (int i = 0; i < FH_CALFILE_ANT; i++)
        for (int j = 0; j < FH_CALFILE_COEF; j++)
            if (!isfinite(c->coef[i][j])) return fail(why, why_max, "%s", "not finite");
    for (int e = 0; e < FH_CALFILE_MASK_EL; e++)
        for (int a = 0; a < FH_CALFILE_MASK_AZ; a++) {
            double y[FH_SH_N], g[FH_CALFILE_ANT], m = 0;
            fh_sh_eval(fh_dir((a * 5 - 180) * FH_PI / 180, (e * 5 - 90) * FH_PI / 180), y);
            for (int i = 0; i < FH_CALFILE_ANT; i++) {
                g[i] = 0;
                for (int j = 0; j < FH_SH_N; j++) g[i] += c->coef[i][j] * y[j];
                m += g[i] / FH_CALFILE_ANT;
            }
            for (int i = 0; i < FH_CALFILE_ANT; i++)
                if (fabs(g[i] - m) >= 40) return fail(why, why_max, "%s", "pattern over 40 dB");
        }
    if (!tagged) c->room = fh_calfile_room(&c->score);
    int grade = legacy_grade(&c->score, c->mode);
    if (tagged && c->room && grade == 3) grade = 2;
    if (c->grade < 1 || c->grade != grade) return fail(why, why_max, "%s", "scores");
    if (!tagged) c->grade = fh_calfile_grade(&c->score, c->mode);
    return 0;
}
