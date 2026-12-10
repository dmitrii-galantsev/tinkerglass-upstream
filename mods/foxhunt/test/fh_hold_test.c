// SPDX-License-Identifier: AGPL-3.0-or-later
/* fh_hold against Analog FPV's real radio service (mods/analog/view/service.c) on a faster clock, with a pretended
 * radio; the service's children are this program again. A second, scripted directory checks what the client writes.
 * cc -O2 -Wall -Wextra -Werror -std=gnu11 -D_GNU_SOURCE -DFH_HOLD_TOUCH_MS=20 -I device/sdk -I mods/foxhunt/radio \
 *    -o /tmp/fh_hold_test mods/foxhunt/test/fh_hold_test.c mods/foxhunt/radio/fh_hold.c -lpthread && /tmp/fh_hold_test */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <string.h>
#define SERVICE_MS(x) ((x) / 20 + 1)
#include "../../analog/view/service.c"
#include "../../analog/view/settings.c"
#include <dirent.h>
#include <pthread.h>
#include "fh_hold.h"

static _Atomic int g_loads, g_stocks, g_hooked;
int radio_hooked(void) { return g_hooked; }
int radio_load(const char *hook, const volatile int *stop) { (void)hook; (void)stop; g_loads++; g_hooked = 1; return 0; }
int radio_stock(int wait) { (void)wait; g_stocks++; g_hooked = 0; return 0; }

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s (loads %d stocks %d)\n", __func__, __LINE__, #c, g_loads, g_stocks); fails++; } } while (0)

static char g_dir[200];
static volatile int g_quit;
static pthread_t T;
static void *run(void *a) { (void)a; service(g_dir, "/proc/self/exe", "hook", &g_quit); return NULL; }
static void on_quit(int s) { (void)s; g_quit = 1; }

static void file(const char *name, const char *text) {
    char p[300];
    snprintf(p, sizeof p, "%s/%s", g_dir, name);
    FILE *f = fopen(p, "w");
    fputs(text, f);
    fclose(f);
}
static int exists(const char *name) { char p[300]; snprintf(p, sizeof p, "%s/%s", g_dir, name); return access(p, F_OK) == 0; }

/* As the preload's worker: a line waiting and no service, so one is started */
static void serve(void) { g_loads = g_stocks = 0; g_quit = 0; pthread_create(&T, NULL, run, NULL); }
static int done(fh_hold *h) {
    for (int i = 0; i < 400; i++, usleep(5000)) {
        fh_hold_renew(h);
        if (pthread_tryjoin_np(T, NULL) == 0) return 1;
    }
    pthread_kill(T, SIGUSR1);
    pthread_join(T, NULL);
    return 0;
}
static int until(fh_hold *h, fh_radio_state s, int mhz, int bw) {
    fh_radio r;
    for (int i = 0; i < 400; i++, usleep(5000)) {
        fh_hold_renew(h);
        if (fh_hold_status(h, &r) == 0 && r.state == s && (!mhz || (r.freq_mhz == mhz && r.bw_mhz == bw))) return 1;
    }
    return 0;
}

/* The service's children: the hold writes the real status lines, the search its results */
static volatile int c_term;
static void on_term(int s) { (void)s; c_term = 1; }
static int child(int argc, char **argv) {
    if (!strcmp(argv[1], "scan")) { FILE *f = fopen(argv[2], "w"); fprintf(f, "%s\n", argv[3]); fclose(f); return 0; }
    if (argc != 10 || strcmp(argv[1], "hold")) return 2;
    signal(SIGTERM, on_term);
    while (!c_term) {
        FILE *f = fopen(argv[9], "w");
        fprintf(f, "state=holding\nlink=0\nholder=%s\nfreq_mhz=%s\nbw_mhz=%s\ngain=-6\nsignal_db=-62\nant=2\n", argv[7], argv[3], argv[5]);
        fclose(f);
        usleep(10000);
    }
    return 0;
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
    fh_hold h, other;
    fh_hold_init(&h, d, "foxhunt");
    fh_hold_init(&other, d, "other");
    CHECK(fh_hold_take(&h, 5695, 10) == FH_HOLD_OK && fh_hold_held(&h));
    CHECK(fh_hold_take(&other, 5740, 10) == FH_HOLD_BUSY && !fh_hold_held(&other));
    snprintf(p, sizeof p, "%s/hold.lock", d);
    const int probe = open(p, O_RDWR);
    CHECK(probe >= 0 && flock(probe, LOCK_SH | LOCK_NB) != 0);      /* as the service looks at it */
    CHECK(fh_hold_take(&h, 5740, 20) == FH_HOLD_OK);
    snprintf(p, sizeof p, "%s/analog.cmd", d);
    FILE *f = fopen(p, "r");
    const size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n] = 0;
    CHECK(!strcmp(b, "hold freq 5695 bw 10 holder foxhunt\nhold freq 5740 bw 20 holder foxhunt\n"));
    int names = 0, others = 0;
    DIR *dir = opendir(d);
    for (struct dirent *e; dir && (e = readdir(dir));) {
        if (e->d_name[0] == '.') continue;
        names++;
        others += strcmp(e->d_name, "analog.cmd") && strcmp(e->d_name, "hold.lock") && strcmp(e->d_name, "files.lock");
    }
    if (dir) closedir(dir);
    CHECK(names == 3 && !others);
    struct stat a, z;
    snprintf(p, sizeof p, "%s/hold.lock", d);
    stat(p, &a);
    usleep(30000);
    CHECK(fh_hold_renew(&h) == 0 && stat(p, &z) == 0 && (z.st_mtim.tv_sec != a.st_mtim.tv_sec || z.st_mtim.tv_nsec != a.st_mtim.tv_nsec));
    fh_hold_release(&h);
    CHECK(!fh_hold_held(&h) && fh_hold_renew(&h) < 0 && flock(probe, LOCK_SH | LOCK_NB) == 0);
    close(probe);
    snprintf(p, sizeof p, "%s/list.lock", d);                        /* a tool that has the radio to itself (run-cov4.sh's hold) */
    CHECK(!fh_hold_listed(&h));
    const int list = open(p, O_RDWR | O_CREAT, 0644);
    CHECK(list >= 0 && !fh_hold_listed(&h) && flock(list, LOCK_EX | LOCK_NB) == 0 && fh_hold_listed(&h));
    close(list);
    CHECK(!fh_hold_listed(&h));
    snprintf(p, sizeof p, "%s/flying", d);
    close(open(p, O_WRONLY | O_CREAT, 0644));
    CHECK(fh_hold_armed(&h) && fh_hold_take(&h, 5695, 10) == FH_HOLD_ARMED && !fh_hold_held(&h));
    snprintf(b, sizeof b, "rm -r %s", d);
    if (system(b) != 0) fails++;
}

static void status_lines(void) {
    fh_hold h;
    fh_radio r;
    fh_hold_init(&h, g_dir, "foxhunt");
    unlink(F.status);
    CHECK(fh_hold_status(&h, &r) < 0 && r.state == FH_RADIO_NONE);
    file("analog.status", "state=viewing\nlink=1\nfreq_mhz=5806\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_OTHER && r.freq_mhz == 5806);
    file("analog.status", "state=failed\nlink=0\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_FAILED);
    file("analog.status", "state=holdingx\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_OTHER);
    file("analog.status", "state=holding\nlink=0\nholder=foxhuntx\nfreq_mhz=5695\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_HOLDING && !r.ours);
    file("analog.status", "state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\n");
    CHECK(fh_hold_status(&h, &r) == 0 && r.ours && r.freq_mhz == 5695);
}

static void with_the_service(void) {
    fh_hold h;
    fh_radio r;
    fh_hold_init(&h, g_dir, "foxhunt");
    file("analog.conf", "locked=1\nband=R\nmode=0\n");
    CHECK(fh_hold_take(&h, 5695, 10) == FH_HOLD_OK);
    serve();
    CHECK(until(&h, FH_RADIO_HOLDING, 5695, 10) && g_loads == 1);
    CHECK(fh_hold_status(&h, &r) == 0 && r.ours && r.gain == -6 && r.signal_db == -62 && r.ant == 2);
    CHECK(fh_hold_take(&h, 5740, 20) == FH_HOLD_OK && until(&h, FH_RADIO_HOLDING, 5740, 20) && g_loads == 1);
    for (int i = 0; i < 3 * HOLD_STALE_MS / 5; i++) { fh_hold_renew(&h); usleep(5000); }    /* renewed: not stale */
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_HOLDING && !g_stocks);
    fh_hold_release(&h);
    CHECK(until(&h, FH_RADIO_DIGITAL, 0, 0) && done(&h) && g_stocks == 1);

    CHECK(fh_hold_take(&h, 5695, 10) == FH_HOLD_OK);
    serve();
    CHECK(until(&h, FH_RADIO_HOLDING, 5695, 10));
    const uint64_t quiet = mono_ms();                           /* hangs: holds the lock and stops touching it */
    while (pthread_tryjoin_np(T, NULL) != 0 && mono_ms() - quiet < 4 * HOLD_STALE_MS) usleep(5000);
    CHECK(fh_hold_status(&h, &r) == 0 && r.state == FH_RADIO_DIGITAL && g_stocks == 1);
    fh_hold_release(&h);
}

int main(int argc, char **argv) {
    if (argc > 1) return child(argc, argv);
    signal(SIGUSR1, on_quit);
    if (!freopen("/dev/null", "w", stderr)) return 1;
    snprintf(g_dir, sizeof g_dir, "%s/fh-hold-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(g_dir)) return 1;
    snprintf(F.status, sizeof F.status, "%s/analog.status", g_dir);
    arguments(); what_it_writes(); status_lines(); with_the_service();
    char c[300];
    snprintf(c, sizeof c, "rm -rf %s", g_dir);
    if (system(c) != 0) fails++;
    puts(fails ? "FAILED" : "ok");
    return fails != 0;
}
