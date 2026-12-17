// SPDX-License-Identifier: AGPL-3.0-or-later
/* Fox Hunt's real receiver supervisor (receiver/service.c) with a pretended radio, for host runs.
 *   worker DIR  serves Fox Hunt's own radio lease in DIR; logs loads/stocks to DIR/stub.log.
 *               STUB_LOAD_FAIL=1 makes every load fail. STUB_PHASE_HANG=1: the Phase worker never sees SIGTERM.
 *   guard DIR [1|0]  writes Fox Hunt's guard snapshot (safe=1 by default) and keeps it fresh until killed.
 *   lock PATH   holds PATH with flock(LOCK_EX) until killed (another holder of the lease).
 *   recover DIR runs the supervisor's crash recovery.
 *   hold ...    the service's worker child; writes the status file and (STUB_LEVELS=1) the levels FIFO. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#define FH_TEST_MANAGER
#include "../receiver/service.c"
#include "../receiver/view/radio.h"
#include "../radio/fh_meter.h"
#include "../phaselog/hunt_sample.h"

static char g_dir[300];
static volatile sig_atomic_t g_quit;
static void on_term(int s) { (void)s; g_quit = 1; }

static void note(const char *name, const char *text) {
    char p[400];
    snprintf(p, sizeof p, "%s/%s", g_dir, name);
    FILE *f = fopen(p, "a");
    if (f) { fputs(text, f); fclose(f); }
}

static void store(const char *path, const char *text) {
    char tmp[400];
    snprintf(tmp, sizeof tmp, "%s.stub", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fputs(text, f);
    fclose(f);
    rename(tmp, path);
}

static int tg_rm_available(void) { return !getenv("STUB_NO_MANAGER"); }

static int tg_rm_run(int fd, enum tg_rc_role role, uint64_t lease, const char *operation) {
    int dir = fh_data();
    tg_rc_state s;
    struct stat held;
    if (dir < 0) return -1;
    int ok = tg_rm_available() && !tg_rc_read(dir, &s) && tg_rc_live(&s) && role == TG_RC_FOXHUNT &&
             s.owner == role && s.lease == lease && !fstat(fd, &held) && held.st_ino == s.lock_ino &&
             !flock(fd, LOCK_EX | LOCK_NB);
    if (!strcmp(operation, "load")) ok = ok && !tg_rc_worker(dir, fd, role, lease);
    close(dir);
    if (!ok) return -1;
    if (!strcmp(operation, "restore")) {
        note("stub.log", "stock\n");
        return getenv("STUB_UNVERIFIED") ? -1 : 0;
    }
    if (strcmp(operation, "load")) return -1;
    const char *fail = getenv("STUB_LOAD_FAIL");
    note("stub.log", fail && *fail == '1' ? "load failed\n" : "load\n");
    if (fail && *fail == '1') { usleep(30000); return -1; }
    usleep(30000);
    return 0;
}

static const char *arg(int argc, char **argv, const char *flag) {
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], flag)) return argv[i + 1];
    return "";
}

static int child(int argc, char **argv) {
    char t[512];
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    const char *status = arg(argc, argv, "-s");
    const char *fault = getenv("STUB_RAW_FAULT");
    if (fault) note("meter.log", !strcmp(argv[argc - 1], "-p") ? "raw\n" : "cp\n");
    snprintf(t, sizeof t, "state=holding\nlink=0\nholder=%s\nfreq_mhz=%s\nbw_mhz=%s\ngain=-6\nsignal_db=-62\nant=2\n",
             arg(argc, argv, "-m"), arg(argc, argv, "-f"), arg(argc, argv, "-b"));
    if (!strcmp(argv[argc - 1], "-c")) strcat(t, "reason=phase-fallback\n");
    if (*arg(argc, argv, "-r")) snprintf(t + strlen(t), sizeof t - strlen(t), "raw=%s\n", arg(argc, argv, "-r"));
    if (fault && !strcmp(argv[argc - 1], "-p")) {
        strcat(t, "raw=123 45 2\n");
        store(status, t);
        if (!strcmp(fault, "stall")) {
            while (!g_quit) pause();
        }
        return 1;
    }
    int levels = getenv("STUB_LEVELS") && !strcmp(getenv("STUB_LEVELS"), "1");
    char lpath[340];
    int lfd = -1;
    uint64_t next_ms = 0;
    uint32_t seq = 0;
    if (levels) {
        snprintf(lpath, sizeof lpath, "%s/levels", g_dir);
        if (mkfifo(lpath, 0644) != 0 && errno != EEXIST) levels = 0;
        signal(SIGPIPE, SIG_IGN);
    }
    if (getenv("STUB_HOLD_EXIT") && !strcmp(getenv("STUB_HOLD_EXIT"), "1")) return 1;
    while (!g_quit) {
        store(status, t);
        if (levels) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            const uint64_t now_ms = (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
            if (!next_ms) next_ms = now_ms;
            if (lfd < 0) lfd = open(lpath, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
            if (lfd >= 0) {
                while (next_ms <= now_ms && !g_quit) {
                    fh_meter_rec r;
                    memset(&r, 0, sizeof r);
                    r.magic = FH_METER_MAGIC;
                    r.seq = seq++;
                    r.t_mono_us = next_ms * 1000u;
                    for (int a = 0; a < 4; a++) r.p[a] = 320u + (uint32_t)(40 * a) + (uint32_t)((seq % 7) * 8);
                    r.gain = 10;
                    r.mhz = (uint16_t)atoi(arg(argc, argv, "-f"));
                    r.bw = (uint8_t)atoi(arg(argc, argv, "-b"));
                    r.flags = FH_METER_FLAG_CP;
                    r.version = FH_METER_VERSION;
                    if (getenv("STUB_SPREAD") && !strcmp(argv[argc - 1], "-p")) {
                        for (int i = 0; i < 4; i++) r.p[i] = 20000;
                        if (!(seq % 10)) {
                            cov4_sums s = { .pw = { 100, 100, 100, 100 }, .re = { seq % 20 ? -100 : 100, 0, 0, 100, 100, 100 } };
                            r.flags = FH_METER_FLAG_RAW | hunt_sample_pack(r.reserved, &s);
                        }
                    }
                    if (write(lfd, &r, sizeof r) != (ssize_t)sizeof r) {
                        if (errno == EPIPE || errno == EBADF) { close(lfd); lfd = -1; }
                        break;
                    }
                    next_ms++;
                }
            }
        }
        usleep(100000);
    }
    if (lfd >= 0) close(lfd);
    return 0;
}

static void guard_write(const char *dir, int safe) {
    char p[400], tmp[420], boot[80], text[256];
    boot[0] = 0;
    FILE *bf = fopen("/proc/sys/kernel/random/boot_id", "r");
    if (bf) { if (fgets(boot, sizeof boot, bf)) boot[strcspn(boot, "\r\n")] = 0; fclose(bf); }
    snprintf(p, sizeof p, "%s/flying", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    snprintf(text, sizeof text, "safe=%d\nstate=%s\nconnected=0\nmotors=0\nboot=%s\n", safe, safe ? "safe" : "connected", boot);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fputs(text, f);
    fclose(f);
    rename(tmp, p);
}

int phase_capture(char *mhz, int bw, char *dir, char *live, const char *settings);
int radio_open(void) { return 0; }
void radio_close(void) {}
void radio_gain(int db) { (void)db; }
void radio_done(void) {}
void radio_stop(void) {}
void radio_stats(radio_stats_t *st) { memset(st, 0, sizeof *st); }
int radio_tune(int mhz) { return mhz == 5695 ? 0 : -1; }
int radio_start(int ant, uint32_t flags) {
    return ant == RADIO_ALL && (flags == (RADIO_FLAGS | IQP_F_FOUR) || flags == (RADIO_FLAGS_20 | IQP_F_FOUR)) ? 0 : -1;
}
radio_frame_t *radio_next(int ms) {
    (void)ms;
    static radio_frame_t f;
    static const int8_t data[] = { 50, 0, 0, 50, 30, -40, 40, 30 };
    if (!f.u.h.n) {
        f.u.h.n = 3840;
        f.u.h.fmt = IQP_FMT_IQ8X4;
        f.u.h.peak = 1000;
        for (int i = 0; i < 3840; i++) memcpy(f.u.bytes + sizeof f.u.h + 8 * i, data, sizeof data);
    }
    usleep(800);
    f.u.h.seq++;
    f.t_us = (uint64_t)mono_ms() * 1000;
    return &f;
}

int main(int argc, char **argv) {
    if (argc == 2) {
        int d = fh_data();
        tg_rc_state s;
        if (d < 0) return 1;
        if (!strcmp(argv[1], "init")) return tg_rc_provision(d) || tg_rc_read(d, &s) || tg_rc_update(d, &s, TG_RC_START, TG_RC_NONE, 1);
        if (tg_rc_read(d, &s)) return 1;
        if (!strcmp(argv[1], "picture")) {
            if (tg_rc_update(d, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0) ||
                tg_rc_update(d, &s, TG_RC_ACCEPT, TG_RC_ANALOG, s.ticket)) return 1;
            return tg_rc_update(d, &s, TG_RC_TAKE, TG_RC_ANALOG, 1) < 0;
        }
        if (!strcmp(argv[1], "give")) {
            if (s.target != TG_RC_FOXHUNT || tg_rc_update(d, &s, TG_RC_CONFIRM, TG_RC_ANALOG, s.lease)) return 1;
            return tg_rc_update(d, &s, TG_RC_YIELD, TG_RC_ANALOG, s.grant);
        }
        if (!strcmp(argv[1], "stock")) return s.front || s.ticket || s.owner;
        if (!strcmp(argv[1], "still-viewing")) return s.front != TG_RC_ANALOG || s.owner != TG_RC_ANALOG || s.ticket || s.grant != 3 || s.lease != 5;
        uint64_t revision;
        if (sscanf(argv[1], "remember-%" SCNu64, &revision) == 1) {
            if (s.revision != revision || s.front || s.owner || s.ticket || tg_rc_update(d, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0)) return 1;
            if (tg_rc_update(d, &s, TG_RC_ACCEPT, TG_RC_ANALOG, s.ticket)) return 1;
            return tg_rc_update(d, &s, TG_RC_TAKE, TG_RC_ANALOG, 1) < 0;
        }
        if (!strcmp(argv[1], "orphan") || !strcmp(argv[1], "worker-check")) {
            uint64_t grant;
            if (fh_select(d, &grant) || tg_rc_read(d, &s)) return 1;
            int fd = tg_rc_update(d, &s, TG_RC_TAKE, TG_RC_FOXHUNT, 0);
            if (fd < 0) return 1;
            if (!strcmp(argv[1], "orphan")) return 0;
            char token[32];
            snprintf(token, sizeof token, "%" PRIu64, s.lease);
            if (d == 4 || dup2(fd, 4) < 0 || fcntl(4, F_SETFD, 0)) return 1;
            if (!fh_worker_admit("1") || fh_worker_admit(token) || !(fcntl(4, F_GETFD) & FD_CLOEXEC)) return 1;
            if (tg_rc_update(d, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0)) return 1;
            return fh_worker_admit(token) == 0;
        }
        if (!strcmp(argv[1], "peer")) return tg_rc_update(d, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0);
        if (!strcmp(argv[1], "accept")) return tg_rc_update(d, &s, TG_RC_ACCEPT, TG_RC_ANALOG, s.ticket);
        if (!strcmp(argv[1], "drain")) return tg_rc_update(d, &s, TG_RC_DRAIN, TG_RC_NONE, 0);
        if (!strcmp(argv[1], "drained")) return tg_rc_update(d, &s, TG_RC_DRAINED, TG_RC_NONE, 0);
        if (!strcmp(argv[1], "idle")) return s.front != TG_RC_FOXHUNT || s.owner != TG_RC_NONE;
    }
    if (argc >= 3 && (!strcmp(argv[1], "phase") || !strcmp(argv[1], "hold"))) {
        if (getenv("LD_PRELOAD") || fh_worker_admit(argv[argc - 1])) return 1;
        argv[--argc] = NULL;
    }
    if (argc == 7 && !strcmp(argv[1], "phase") && getenv("STUB_PHASE_HANG")) {
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGTERM);
        sigprocmask(SIG_BLOCK, &set, NULL);
    }
    if (argc == 7 && !strcmp(argv[1], "phase")) return phase_capture(argv[2], atoi(argv[3]), argv[4], argv[5], argv[6]);
    if (argc >= 2 && !strcmp(argv[1], "hold")) {
        for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "-s")) {
            snprintf(g_dir, sizeof g_dir, "%s", argv[i + 1]);
            char *slash = strrchr(g_dir, '/');
            if (slash) *slash = 0;
        }
        return child(argc, argv);
    }
    if (argc == 3 && !strcmp(argv[1], "lock")) {
        char p[300];
        snprintf(p, sizeof p, "%s", argv[2]);
        const int fd = open(p, O_RDWR | O_CREAT, 0644);
        if (fd < 0 || flock(fd, LOCK_EX) != 0) return 1;
        signal(SIGTERM, on_term);
        while (!g_quit) usleep(20000);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "worker")) {
        if (setenv("LD_PRELOAD", "", 1)) return 1;
        snprintf(g_dir, sizeof g_dir, "%s", argv[2]);
        signal(SIGTERM, on_term);
        signal(SIGINT, on_term);
        int dir = fh_data();
        tg_rc_state s = { 0 };
        while (!g_quit && !tg_rc_read(dir, &s) && s.front != TG_RC_FOXHUNT && !s.draining) usleep(10000);
        close(dir);
        return g_quit || foxhunt_receiver_serve_at(argv[2], &g_quit, s.grant);
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "guard")) {
        signal(SIGTERM, on_term);
        signal(SIGINT, on_term);
        const int safe = argc < 4 || atoi(argv[3]) != 0;
        while (!g_quit) {
            guard_write(argv[2], safe);
            usleep(150000);
        }
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "recover")) {
        snprintf(g_dir, sizeof g_dir, "%s", argv[2]);
        return foxhunt_receiver_recover_at(argv[2]);
    }
    fprintf(stderr, "usage: fh_radio_stub worker DIR | guard DIR [1|0] | lock PATH | recover DIR\n");
    return 2;
}
