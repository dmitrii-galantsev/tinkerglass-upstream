// SPDX-License-Identifier: AGPL-3.0-or-later
/* Analog FPV's real radio service (mods/analog/view/service.c) with a pretended radio, for host runs of the app.
 *   worker DIR      as the preload's worker: a line in analog.cmd and no service, so one runs. Every command file the
 *                   service takes is appended to DIR/analog.cmd.seen, each load and stock to DIR/stub.log.
 *                   STUB_LOAD_FAIL=1: every load fails.
 *   lock PATH       holds PATH with flock(LOCK_EX) until killed (another holder of the lease)
 * The service's children (hold, scan, the picture) are this program again. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static int stub_unlink(const char *p);
#define unlink(p) stub_unlink(p)
#include "../../analog/view/service.c"
#undef unlink
#include "../../analog/view/settings.c"

static char g_dir[260];

static void note(const char *name, const char *text) {
    char p[320];
    snprintf(p, sizeof p, "%s/%s", g_dir, name);
    FILE *f = fopen(p, "a");
    if (f) { fputs(text, f); fclose(f); }
}

static int stub_unlink(const char *p) {
    const size_t n = strlen(p), k = strlen("/analog.cmd");
    if (n >= k && !strcmp(p + n - k, "/analog.cmd")) {
        char b[4096];
        FILE *f = fopen(p, "r");
        const size_t r = f ? fread(b, 1, sizeof b - 1, f) : 0;
        if (f) fclose(f);
        b[r] = 0;
        note("analog.cmd.seen", b);
    }
    return unlink(p);
}

static volatile int g_hooked;
int radio_hooked(void) { return g_hooked; }
int radio_load(const char *hook, const volatile int *stop) {
    (void)hook; (void)stop;
    const char *fail = getenv("STUB_LOAD_FAIL");
    note("stub.log", fail && *fail == '1' ? "load failed\n" : "load\n");
    if (fail && *fail == '1') { usleep(50000); return -1; }
    usleep(150000);
    g_hooked = 1;
    return 0;
}
int radio_stock(int wait) { (void)wait; note("stub.log", "stock\n"); g_hooked = 0; return 0; }

static void store(const char *path, const char *text) {
    char tmp[320];
    snprintf(tmp, sizeof tmp, "%s.stub", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fputs(text, f);
    fclose(f);
    rename(tmp, path);
}

static volatile int g_quit;
static void on_term(int s) { (void)s; g_quit = 1; }

static const char *arg(int argc, char **argv, const char *flag) {
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], flag)) return argv[i + 1];
    return "";
}

static int child(int argc, char **argv) {
    char t[512];
    signal(SIGTERM, on_term);
    if (!strcmp(argv[1], "scan")) {
        usleep(400000);
        store(argv[2], "# band ch freq_mhz nf_hex rms est_dbm hit\nR 2 5695 0x00e1 900.00 -48 1\nF 1 5740 0x010e 300.00 -60 0\n"
                       "E 1 5705 0x00eb 120.00 -70 0\n");
        return 0;
    }
    if (!strcmp(argv[1], "hold")) snprintf(t, sizeof t, "state=holding\nlink=0\nholder=%s\nfreq_mhz=%s\nbw_mhz=%s\ngain=-6\nsignal_db=-62\nant=2\n",
                                           arg(argc, argv, "-m"), arg(argc, argv, "-f"), arg(argc, argv, "-b"));
    else snprintf(t, sizeof t, "state=viewing\nlink=1\nvideo=1\nnoise=10\nsync=90\nsignal_db=-55\nchannel=%s\nfreq_mhz=%s\nstandard=PAL\nrecording_s=-1\n",
                  arg(argc, argv, "-n"), arg(argc, argv, "-f"));
    while (!g_quit) { store(arg(argc, argv, "-s"), t); usleep(100000); }
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "lock")) {
        const int fd = open(argv[2], O_RDWR | O_CREAT, 0644);
        if (fd < 0 || flock(fd, LOCK_EX) != 0) return 1;
        signal(SIGTERM, on_term);
        while (!g_quit) usleep(20000);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "worker")) {
        snprintf(g_dir, sizeof g_dir, "%s", argv[2]);
        signal(SIGTERM, on_term);
        char cmd[320];
        snprintf(cmd, sizeof cmd, "%s/analog.cmd", g_dir);
        while (!g_quit) {
            if (access(cmd, F_OK) == 0) service(g_dir, "/proc/self/exe", "hook", &g_quit);
            usleep(20000);
        }
        return 0;
    }
    if (argc > 2) {
        for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "-s")) {         /* the status file names the dir */
            snprintf(g_dir, sizeof g_dir, "%s", argv[i + 1]);
            char *slash = strrchr(g_dir, '/');
            if (slash) *slash = 0;
        }
        return child(argc, argv);
    }
    fprintf(stderr, "usage: fh_analog_stub worker DIR | lock PATH\n");
    return 2;
}
