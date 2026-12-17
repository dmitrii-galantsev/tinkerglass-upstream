// SPDX-License-Identifier: AGPL-3.0-or-later
/* fh_hold: the client side of Fox Hunt's radio lease and the guard snapshot it obeys.
 * cc -O2 -Wall -Wextra -Werror -std=gnu11 -D_GNU_SOURCE -DFH_HOLD_TOUCH_MS=20 -I device/sdk \
 *    -I mods/foxhunt/gen -I mods/foxhunt/radio -o /tmp/fh_hold_test \
 *    mods/foxhunt/test/fh_hold_test.c mods/foxhunt/radio/fh_hold.c */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "tg_foxhunt_contract.h"
#include "fh_hold.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); fails++; } } while (0)

static char g_dir[240];

static void pathof(char *out, size_t n, const char *name) { snprintf(out, n, "%s/%s", g_dir, name); }
static void put(const char *name, const char *text) {
    char p[300];
    pathof(p, sizeof p, name);
    FILE *f = fopen(p, "w");
    if (f) { fputs(text, f); fclose(f); }
}
static int exists(const char *name) { char p[300]; pathof(p, sizeof p, name); return access(p, F_OK) == 0; }

static void boot_id(char *out, size_t n) {
    FILE *f = fopen("/proc/sys/kernel/random/boot_id", "r");
    out[0] = 0;
    if (f) { if (fgets(out, (int)n, f)) out[strcspn(out, "\r\n")] = 0; fclose(f); }
}

static void guard_safe(const char *dir, int safe) {
    char p[300], b[80], text[256];
    boot_id(b, sizeof b);
    snprintf(p, sizeof p, "%s/flying", dir);
    snprintf(text, sizeof text, "safe=%d\nstate=%s\nconnected=0\nmotors=0\nboot=%s\n", safe, safe ? "safe" : "connected", b);
    FILE *f = fopen(p, "w");
    if (f) { fputs(text, f); fclose(f); }
}

static void arguments(void) {
    fh_hold h, bad;
    fh_hold_init(&h, g_dir, "foxhunt");
    CHECK(fh_hold_take(&h, 5469, 10) == FH_HOLD_BAD && fh_hold_take(&h, 5970, 10) == FH_HOLD_BAD);
    CHECK(fh_hold_take(&h, 5695, 40) == FH_HOLD_BAD && !fh_hold_held(&h) && !exists("analog.cmd"));
    fh_hold_init(&bad, g_dir, "Fox Hunt");
    CHECK(fh_hold_take(&bad, 5695, 10) == FH_HOLD_BAD && !exists("analog.cmd"));
    fh_hold_init(&h, NULL, "foxhunt");
    CHECK(!strcmp(h.dir, TG_PATH_ANALOG_DIR));
}

static void what_it_writes(void) {
    char d[260], p[300], b[300];
    snprintf(d, sizeof d, "%s/scripted", g_dir);
    mkdir(d, 0755);
    guard_safe(d, 1);
    fh_hold h, other;
    fh_hold_init(&h, d, "foxhunt");
    fh_hold_init(&other, d, "other");
    CHECK(fh_hold_take(&h, 5695, 10) == FH_HOLD_OK && fh_hold_held(&h));
    CHECK(fh_hold_take(&other, 5740, 10) == FH_HOLD_BUSY && !fh_hold_held(&other));
    snprintf(p, sizeof p, "%s/hold.lock", d);
    const int probe = open(p, O_RDWR);
    CHECK(probe >= 0 && flock(probe, LOCK_SH | LOCK_NB) != 0);
    h.phase_hunt = 0;
    CHECK(fh_hold_take(&h, 5740, 20) == FH_HOLD_OK);
    snprintf(p, sizeof p, "%s/analog.cmd", d);
    FILE *f = fopen(p, "r");
    const size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n] = 0;
    CHECK(!strcmp(b, "hold freq 5695 bw 10 holder foxhunt phase\nhold freq 5740 bw 20 holder foxhunt\n"));
    h.phase_hunt = 0; h.headband = 3;
    CHECK(fh_hold_take(&h, 5740, 20) == FH_HOLD_OK);
    f = fopen(p, "r");
    const size_t n2 = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n2] = 0;
    CHECK(!strcmp(b, "hold freq 5695 bw 10 holder foxhunt phase\nhold freq 5740 bw 20 holder foxhunt\nhold freq 5740 bw 20 holder foxhunt hb 3\n"));
    h.headband = 4;
    CHECK(fh_hold_take(&h, 5740, 20) == FH_HOLD_OK);
    f = fopen(p, "r");
    const size_t n3 = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n3] = 0;
    CHECK(!strcmp(b, "hold freq 5695 bw 10 holder foxhunt phase\nhold freq 5740 bw 20 holder foxhunt\nhold freq 5740 bw 20 holder foxhunt hb 3\nhold freq 5740 bw 20 holder foxhunt hb 4\n"));
    int names = 0, others = 0;
    DIR *dir = opendir(d);
    for (struct dirent *e; dir && (e = readdir(dir));) {
        if (e->d_name[0] == '.') continue;
        names++;
        others += strcmp(e->d_name, "analog.cmd") && strcmp(e->d_name, "hold.lock") &&
                  strcmp(e->d_name, "files.lock") && strcmp(e->d_name, "flying");
    }
    if (dir) closedir(dir);
    CHECK(names == 4 && !others);
    struct stat a, z;
    snprintf(p, sizeof p, "%s/hold.lock", d);
    stat(p, &a);
    usleep(30000);
    CHECK(fh_hold_renew(&h) == 0 && stat(p, &z) == 0 &&
          (z.st_mtim.tv_sec != a.st_mtim.tv_sec || z.st_mtim.tv_nsec != a.st_mtim.tv_nsec));
    fh_hold_release(&h);
    CHECK(!fh_hold_held(&h) && fh_hold_renew(&h) < 0 && flock(probe, LOCK_SH | LOCK_NB) == 0);
    close(probe);

    snprintf(p, sizeof p, "%s/list.lock", d);
    CHECK(!fh_hold_listed(&h));
    const int list = open(p, O_RDWR | O_CREAT, 0644);
    CHECK(list >= 0 && !fh_hold_listed(&h) && flock(list, LOCK_EX | LOCK_NB) == 0 && fh_hold_listed(&h));
    close(list);
    CHECK(!fh_hold_listed(&h));

    unlink(strcat(strcpy(p, d), "/flying"));
    CHECK(fh_hold_armed(&h) && fh_hold_take(&h, 5695, 10) == FH_HOLD_ARMED && !fh_hold_held(&h));
    guard_safe(d, 1);
    CHECK(!fh_hold_armed(&h) && fh_hold_take(&h, 5695, 10) == FH_HOLD_OK);
    fh_hold_release(&h);

    snprintf(p, sizeof p, "%s/flying", d);
    guard_safe(d, 0);
    CHECK(fh_hold_armed(&h));

    guard_safe(d, 1);
    FILE *extra = fopen(p, "a");
    if (extra) { fputs("motors=1\n", extra); fclose(extra); }
    CHECK(fh_hold_armed(&h));
    guard_safe(d, 1);
    struct timespec future[2] = { { time(NULL) + 10, 0 }, { time(NULL) + 10, 0 } };
    utimensat(AT_FDCWD, p, future, 0);
    CHECK(fh_hold_armed(&h));

    char text[256];
    snprintf(text, sizeof text, "safe=1\nstate=safe\nboot=00000000-0000-0000-0000-000000000000\n");
    FILE *g = fopen(p, "w");
    if (g) { fputs(text, g); fclose(g); }
    CHECK(fh_hold_armed(&h));

    guard_safe(d, 1);
    struct timespec old[2] = { { time(NULL) - 60, 0 }, { time(NULL) - 60, 0 } };
    utimensat(AT_FDCWD, p, old, 0);
    CHECK(fh_hold_armed(&h));
    snprintf(b, sizeof b, "rm -r %s", d);
    if (system(b) != 0) fails++;
}

static void status_lines(void) {
    fh_hold h;
    fh_radio r;
    fh_hold_init(&h, g_dir, "foxhunt");
    char p[300];
    pathof(p, sizeof p, "analog.status");
    unlink(p);
    CHECK(fh_hold_status(&h, &r) < 0 && r.state == FH_RADIO_NONE);
    put("analog.status", "state=digital\nlink=0\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_DIGITAL);
    put("analog.status", "state=starting\nlink=0\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_STARTING);
    put("analog.status", "state=failed\nlink=0\nreason=load\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_FAILED);
    put("analog.status", "state=holdingx\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_OTHER);
    put("analog.status", "state=holding\nlink=0\nholder=foxhuntx\nfreq_mhz=5695\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_HOLDING && !r.ours);
    put("analog.status", "state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\nbw_mhz=10\ngain=-6\nsignal_db=-62\nant=2\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.ours && r.state == FH_RADIO_HOLDING && r.freq_mhz == 5695 &&
          r.bw_mhz == 10 && r.gain == -6 && r.signal_db == -62 && r.ant == 2);
    CHECK(fh_hold_start_service(1) == 0);
}

int main(void) {
    if (!freopen("/dev/null", "w", stderr)) return 1;
    snprintf(g_dir, sizeof g_dir, "%s/fh-hold-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(g_dir)) return 1;
    arguments(); what_it_writes(); status_lines();
    char c[300];
    snprintf(c, sizeof c, "rm -rf %s", g_dir);
    if (system(c) != 0) fails++;
    puts(fails ? "FAILED" : "ok");
    return fails != 0;
}
