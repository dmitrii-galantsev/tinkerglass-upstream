// SPDX-License-Identifier: AGPL-3.0-or-later
/* The calibration file and the settings text: round trips, every load check, unknown keys and bad values. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../engine/fh_calfile.h"
#include "../engine/fh_cfg.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } else { printf("PASS "); printf(__VA_ARGS__); puts(""); } } while (0)

static char buf[16384], buf2[16384];
static fh_calfile a, b;

static void sample(fh_calfile *c) {
    memset(c, 0, sizeof *c);
    c->version = FH_CALFILE_VERSION; c->order = 4; c->freq_mhz = 5695; c->looks = 104; c->made = 1765000000;
    strcpy(c->pol, "lin"); strcpy(c->fw, "01.00.1600");
    c->mode = 1; c->grade = 2;
    c->score = (fh_calscore){ .resid = 4.93f, .split = 1.21f, .discr = 4.5f, .fb = 9.25f, .cover = 91, .xerr = 12.5f };
    c->rho = 0.05f;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 25; j++) c->coef[i][j] = (j == 0 ? -180.0 : 0) + 3.0 * sin(i * 7.1 + j * 1.3) / (1 + j / 4);
    for (int e = 0; e < 37; e++)
        for (int k = 0; k < 73; k++) c->mask[e][k] = (uint8_t)(e > 10 && e < 26);
}

static int reparse(const char *why_want, const char *label) {
    char why[128] = "";
    const int n = fh_calfile_format(&a, buf, sizeof buf);
    const int r = fh_calfile_parse(buf, n, &b, why, sizeof why);
    const int ok = r != 0 && strstr(why, why_want) != NULL;
    CHECK(ok, "%s is refused (%s)", label, why);
    return ok;
}

static void recrc(char *t) {
    char *c = strstr(t, "crc=");
    snprintf(c, 20, "crc=%08x\n", (unsigned)fh_crc32(t, (size_t)(c - t)));
}

int main(void) {
    char why[128];
    sample(&a);
    int n = fh_calfile_format(&a, buf, sizeof buf);
    CHECK(n > 0 && fh_calfile_format(&a, buf2, 1000) == -1, "format: %d bytes; a small buffer gives -1", n);
    int r = fh_calfile_parse(buf, n, &b, why, sizeof why);
    CHECK(r == 0, "parse of the formatted file (%s)", r ? why : "ok");
    int n2 = fh_calfile_format(&b, buf2, sizeof buf2);
    CHECK(n2 == n && !memcmp(buf, buf2, (size_t)n), "format, parse, format gives the same bytes");
    double worst = 0;
    for (int i = 0; i < 4; i++) for (int j = 0; j < 25; j++) worst = fmax(worst, fabs(a.coef[i][j] - b.coef[i][j]));
    CHECK(worst <= 0.0005 && !memcmp(a.mask, b.mask, sizeof a.mask) && b.freq_mhz == 5695 && fabsf(b.score.fb - 9.25f) < 1e-4f && fabsf(b.score.xerr - 12.5f) < 1e-4f && b.mode == 1 && b.grade == 2 &&
          !strcmp(b.fw, "01.00.1600") && b.made == 1765000000 && fabsf(b.rho - 0.05f) < 1e-6f,
          "fields survive: coefficients within %.4f dB, mask, scores, names", worst);
    {
        const fh_calscore field = { .resid = 5.1f, .split = 0.8f, .discr = 3.1f, .fb = 4.4f, .cover = 92, .xerr = 10 };
        fh_calscore s = field;
        CHECK(fh_calfile_grade(&field, 0) == 1 && fh_calfile_grade(&field, 1) == 2, "low contrast caps a Full at Usable");
        s.cover = 70; CHECK(fh_calfile_grade(&s, 0) == 0 && fh_calfile_grade(&s, 1) == 2, "a Quick wants the whole turn, a Full two thirds of its cells");
        s = field; s.xerr = 15; CHECK(fh_calfile_grade(&s, 1) == 2, "15 degrees of hold-out error is usable");
        s.xerr = 25; CHECK(fh_calfile_grade(&s, 0) == 1 && fh_calfile_grade(&s, 1) == 1, "25 degrees is rough");
        s.xerr = 35; CHECK(!fh_calfile_grade(&s, 0) && !fh_calfile_grade(&s, 1), "35 degrees fails");
        s = field; s.fb = 0.5f; CHECK(!fh_calfile_grade(&s, 1), "no front to back fails");
        s = field; s.discr = 1; CHECK(!fh_calfile_grade(&s, 1), "a flat pattern fails");
        s = field; s.split = 3.5f; CHECK(!fh_calfile_grade(&s, 1), "halves that disagree fail");
    }

    memcpy(buf2, buf, (size_t)n);
    buf2[40] ^= 1;
    r = fh_calfile_parse(buf2, n, &b, why, sizeof why);
    CHECK(r && !strcmp(why, "bad crc"), "a flipped byte fails the crc (%s)", why);
    memcpy(buf2, buf, (size_t)n);
    char *c = strstr(buf2, "crc=");
    r = fh_calfile_parse(buf2, (int)(c - buf2), &b, why, sizeof why);
    CHECK(r && !strcmp(why, "no crc"), "a cut file has no crc (%s)", why);
    memcpy(buf2, buf, (size_t)n + 1);
    c = strstr(buf2, "mask.20=");
    char *e = strchr(c, '\n') + 1;
    memmove(c, e, strlen(e) + 1);
    recrc(buf2);
    r = fh_calfile_parse(buf2, (int)strlen(buf2), &b, why, sizeof why);
    CHECK(r && !strcmp(why, "incomplete"), "a missing mask row (%s)", why);
    memcpy(buf2, buf, (size_t)n + 1);
    c = strstr(buf2, "ant.2=");
    memcpy(c + 6, "x", 1);
    recrc(buf2);
    r = fh_calfile_parse(buf2, (int)strlen(buf2), &b, why, sizeof why);
    CHECK(r && strstr(why, "coefficient"), "a bad coefficient (%s)", why);
    {
        static char t[sizeof buf + 64];
        snprintf(t, sizeof t, "label.0=left antenna\n%s", buf);
        recrc(t);
        r = fh_calfile_parse(t, (int)strlen(t), &b, why, sizeof why);
        CHECK(r == 0, "an unknown key is ignored (%s)", r ? why : "ok");
    }

    sample(&a);
    const fh_calscore quick_open = {4.50f, 1.07f, 3.55f, 10.90f, 100, 0};
    const fh_calscore quick_room = {4.28f, 1.81f, 3.20f, 6.84f, 100, 0};
    CHECK(!fh_calfile_room(&quick_open) && fh_calfile_room(&quick_room), "outdoor and indoor Quick contrast");
    a.score = (fh_calscore){3.95f, .68f, 5.49f, 10.72f, 62, 5};
    n = fh_calfile_format(&a, buf, sizeof buf);
    CHECK(strstr(buf, "environment=open\n") && !fh_calfile_parse(buf, n, &b, why, sizeof why), "outdoor Full");
    a.score.cover = 90;
    CHECK(fh_calfile_grade(&a.score, 1) == 3, "full coverage and outdoor contrast");
    a.score = (fh_calscore){4.72f, .93f, 3.71f, 5.30f, 90, 5};
    CHECK(fh_calfile_grade(&a.score, 1) == 2, "indoor Full: coverage alone cannot earn Good");
    n = fh_calfile_format(&a, buf, sizeof buf);
    CHECK(strstr(buf, "environment=room\n") && !fh_calfile_parse(buf, n, &b, why, sizeof why), "indoor Full");
    char *tag = strstr(buf, "environment=");
    if (tag) {
        char *next = strchr(tag, '\n') + 1;
        memmove(tag, next, strlen(next) + 1);
        strstr(buf, "grade=2")[6] = '3';
        recrc(buf);
        CHECK(!fh_calfile_parse(buf, (int)strlen(buf), &b, why, sizeof why) && b.grade == 2, "legacy Good loads at revised grade");
    }
    sample(&a); a.version = 1; reparse("version", "version 1");
    sample(&a); a.order = 3; reparse("order", "order 3");
    sample(&a); a.score.xerr = 45; reparse("scores", "a failed hold-out error");
    sample(&a); a.score.cover = 50; reparse("scores", "coverage 50 %");
    sample(&a); a.grade = 3; reparse("scores", "a grade the scores do not give");
    sample(&a); a.coef[1][3] = 200; reparse("40 dB", "a pattern over 40 dB");
    sample(&a); a.coef[0][0] = -1e9; a.coef[1][0] = -1e9; a.coef[2][0] = -1e9; a.coef[3][0] = -1e9;
    n = fh_calfile_format(&a, buf, sizeof buf);
    CHECK(fh_calfile_parse(buf, n, &b, why, sizeof why) == 0, "the absolute level is not limited (%s)", "only the relative pattern is");

    fh_cfg cfg, d;
    fh_cfg_defaults(&d);
    int k = fh_cfg_parse("", &cfg);
    CHECK(k == 0 && !memcmp(&cfg, &d, sizeof d), "empty text gives the defaults");
    k = fh_cfg_parse("arrow=Flat\nminimap=North up\r\npeak_hold=5 s\nbars=0\ntarget=Moving\nenvironment=Indoor\n"
                     "tx_power=200\nunits=ft\nprofile=3\nexpert=1\nlog=0\nlog_raw=0\nlog_cap_gb=12\nalign_ms=-1250\n"
                     "noise_dbm=-101\nhorizon=1\nfps=30\nsomething_new=7\n", &cfg);
    CHECK(k == 17 && cfg.fps == 30 && cfg.arrow == FH_ARROW_FLAT && cfg.minimap == FH_MAP_NORTH_UP && cfg.peak_hold_s == 5 && !cfg.bars &&
          cfg.target == FH_TARGET_MOVING && cfg.environment == FH_ENV_INDOOR && cfg.tx_power_mw == 200 &&
          cfg.units == FH_UNITS_FT && cfg.profile == 3 && cfg.expert && !cfg.log && !cfg.log_raw && cfg.log_cap_gb == 12 &&
          cfg.align_ms == -1250 && cfg.noise_dbm == -101 && cfg.horizon, "every key read, the unknown one ignored (%d known)", k);
    CHECK(d.fps == 60, "60 frames a second by default");
    k = fh_cfg_parse("arrow=Huge\npeak_hold=7 s\nbars=maybe\nlog_cap_gb=99\nalign_ms=12\nnoise_dbm=loud\ntx_power=?\nprofile=Default\n", &cfg);
    CHECK(cfg.arrow == d.arrow && cfg.peak_hold_s == d.peak_hold_s && cfg.bars == d.bars && cfg.log_cap_gb == 32 &&
          cfg.align_ms == 10 && cfg.noise_dbm == d.noise_dbm && cfg.tx_power_mw == 0 && cfg.profile == 1,
          "bad values give the default, numbers are kept in range and on their step");
    k = fh_cfg_parse("freq_mhz=5695\nwidth=20\nheadband=Both headband\n", &cfg);
    CHECK(k == 3 && cfg.freq_mhz == 5695 && cfg.width == 20 && cfg.headband == 3, "the last channel, the width and the headband");
    k = fh_cfg_parse("headband=Time-share\n", &cfg);
    CHECK(k == 1 && cfg.headband == 4, "time-share headband selection");
    fh_cfg_parse("headband=Maybe\n", &cfg);
    CHECK(cfg.headband == 0, "an unknown headband choice stays on the fold-outs");
    fh_cfg_parse("freq_mhz=6100\nwidth=40\n", &cfg);
    CHECK(cfg.freq_mhz == 0 && cfg.width == 10, "a channel out of the band is none, a width other than 10 or 20 is 10");

    puts(fails ? "fh_calfile: FAILED" : "fh_calfile: ok");
    return fails != 0;
}
