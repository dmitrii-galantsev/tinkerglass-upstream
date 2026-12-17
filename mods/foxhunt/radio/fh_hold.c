// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_hold.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "tg_contract.h"
#include "tg_foxhunt_contract.h"
#include "../guard/snapshot.h"

#ifndef FH_HOLD_TOUCH_MS
#define FH_HOLD_TOUCH_MS (TG_LIMIT_ANALOG_HOLD_TOUCH_S * 1000)
#endif

static uint64_t mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static void path(const fh_hold *h, const char *name, char *out, size_t n) { snprintf(out, n, "%s/%s", h->dir, name); }

/* The service and Analog FPV's own writers only look for a moment. 0, FH_HOLD_BUSY or FH_HOLD_IO */
static int lock_nb(int fd) {
    for (int i = 0; i < 50; i++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return 0;
        if (errno != EWOULDBLOCK && errno != EINTR) return FH_HOLD_IO;
        usleep(10000);
    }
    return FH_HOLD_BUSY;
}

/* As Analog FPV's cmd_append (files_lock.h): one whole line under files.lock, or the file as it was */
static int append(const fh_hold *h, const char *line) {
    char p[300], b[256];
    const int n = snprintf(b, sizeof b, "%s\n", line);
    if (n <= 0 || n >= (int)sizeof b) return -1;
    path(h, TG_FILE_ANALOG_FILES_LOCK, p, sizeof p);
    const int lock = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock < 0) return -1;
    if (lock_nb(lock) < 0) { close(lock); return -1; }
    path(h, TG_FILE_ANALOG_CMD, p, sizeof p);
    const int fd = open(p, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    struct stat st;
    int ok = fd >= 0 && fstat(fd, &st) == 0;
    if (ok && write(fd, b, (size_t)n) != n) {
        ok = 0;
        if (ftruncate(fd, st.st_size) != 0) unlink(p);
    }
    if (fd >= 0) close(fd);
    close(lock);
    return ok ? 0 : -1;
}

void fh_hold_init(fh_hold *h, const char *dir, const char *holder) {
    snprintf(h->dir, sizeof h->dir, "%s", dir ? dir : TG_PATH_ANALOG_DIR);
    snprintf(h->holder, sizeof h->holder, "%s", holder);
    h->fd = -1;
    h->touched_ms = 0;
    h->phase_hunt = 1;
    h->headband = 0;
}

int fh_hold_held(const fh_hold *h) { return h->fd >= 0; }

int fh_hold_append(const fh_hold *h, const char *line) { return append(h, line); }

static int locked(const fh_hold *h, const char *name) {
    char p[300];
    path(h, name, p, sizeof p);
    const int fd = open(p, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    const int busy = flock(fd, LOCK_SH | LOCK_NB) != 0;
    close(fd);
    return busy;
}

int fh_hold_busy(const fh_hold *h) { return h->fd < 0 && locked(h, TG_FILE_ANALOG_HOLD_LOCK); }

int fh_hold_listed(const fh_hold *h) { return locked(h, TG_FILE_ANALOG_LIST_LOCK); }

int fh_hold_service(const fh_hold *h) { return locked(h, TG_FILE_ANALOG_SERVICE_LOCK); }

int fh_hold_armed(const fh_hold *h) {
    char p[300];
    path(h, TG_FILE_ANALOG_FLYING, p, sizeof p);
    return !fh_guard_safe(p, NULL);
}

int fh_hold_start_service(uint64_t grant) {
#ifdef TG_HOST
    (void)grant;
    return 0;
#else
    char exe[512], radio[560], logp[512];
    const ssize_t k = readlink("/proc/self/exe", exe, sizeof exe);
    if (k <= 0 || (size_t)k >= sizeof exe) return -1;
    exe[k] = 0;
    char *slash = strrchr(exe, '/');
    if (!slash) return -1;
    *slash = 0;
    snprintf(radio, sizeof radio, "%s/foxhunt_radio", exe);
    if (access(radio, X_OK) != 0) return 0;
    snprintf(logp, sizeof logp, "%s/foxhunt/radio.log", TG_PATH_RUN);
    const pid_t mid = fork();
    if (mid < 0) return -1;
    if (mid > 0) { waitpid(mid, NULL, 0); return 0; }
    if (fork() != 0) _exit(0);
    setsid();
    int nul = open("/dev/null", O_RDONLY);
    int out = open(logp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (nul >= 0) dup2(nul, 0);
    if (out < 0) out = open("/dev/null", O_RDWR);
    if (out >= 0) { dup2(out, 1); dup2(out, 2); }
    for (int fd = 3; fd < 1024; fd++) close(fd);
    extern char **environ;
    char *env[256];
    int n = 0;
    for (int i = 0; environ[i] && n < 254; i++)
        if (strncmp(environ[i], "LD_PRELOAD=", 11) && strncmp(environ[i], "TG_", 3)) env[n++] = environ[i];
    env[n] = NULL;
    char token[32];
    snprintf(token, sizeof token, "%llu", (unsigned long long)grant);
    char *argv[] = { radio, (char *)"serve", token, NULL };
    execve(radio, argv, env);
    _exit(127);
#endif
}

static int lease(fh_hold *h, int *taken) {
    char p[300];
    *taken = 0;
    if (h->fd >= 0) return FH_HOLD_OK;
    if (fh_hold_armed(h)) return FH_HOLD_ARMED;
    path(h, TG_FILE_ANALOG_HOLD_LOCK, p, sizeof p);
    const int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return FH_HOLD_IO;
    const int rc = lock_nb(fd);
    if (rc != 0) { close(fd); return rc; }
    h->fd = fd;
    futimens(fd, NULL);
    h->touched_ms = mono_ms();
    *taken = 1;
    return FH_HOLD_OK;
}

int fh_hold_take(fh_hold *h, int mhz, int bw) {
    char line[128];
    if (mhz < 5470 || mhz > 5969 || (bw != 10 && bw != 20) || h->headband < 0 || h->headband > 4 || !h->holder[0] ||
        h->holder[strspn(h->holder, "abcdefghijklmnopqrstuvwxyz0123456789._-")])
        return FH_HOLD_BAD;
    char hb[12] = "";
    if (h->headband) snprintf(hb, sizeof hb, " hb %d", h->headband);
    snprintf(line, sizeof line, "hold freq %d bw %d holder %s%s%s", mhz, bw, h->holder, hb, h->phase_hunt ? " phase" : "");
    int taken;
    const int rc = lease(h, &taken);
    if (rc != FH_HOLD_OK) return rc;
    if (append(h, line) == 0) return FH_HOLD_OK;
    if (taken) fh_hold_release(h);
    return FH_HOLD_IO;
}

int fh_hold_renew(fh_hold *h) {
    if (h->fd < 0) return -1;
    const uint64_t now = mono_ms();
    if (now - h->touched_ms < FH_HOLD_TOUCH_MS) return 0;
    if (futimens(h->fd, NULL) != 0) return -1;
    h->touched_ms = now;
    return 0;
}

void fh_hold_release(fh_hold *h) {
    if (h->fd >= 0) close(h->fd);
    h->fd = -1;
}

static int kv(const char *text, const char *key, int dflt) {
    const size_t n = strlen(key);
    for (const char *p = text; *p;) {
        if (!strncmp(p, key, n) && p[n] == '=') return atoi(p + n + 1);
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
    return dflt;
}

int fh_hold_status(const fh_hold *h, fh_radio *r) {
    static const struct { const char *name; fh_radio_state state; } states[] = {
        { "digital", FH_RADIO_DIGITAL }, { "starting", FH_RADIO_STARTING }, { "holding", FH_RADIO_HOLDING },
        { "failed", FH_RADIO_FAILED }, { "phase", FH_RADIO_PHASE },
    };
    char p[300], b[512];
    memset(r, 0, sizeof *r);
    path(h, TG_FILE_ANALOG_STATUS, p, sizeof p);
    const int fd = open(p, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0)
        r->stamp = (uint64_t)st.st_ino * 1000003u ^ (uint64_t)st.st_mtim.tv_sec * 1000000000u ^ (uint64_t)st.st_mtim.tv_nsec;
    const ssize_t k = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (fd >= 0) close(fd);
    if (k <= 0) return -1;
    b[k] = 0;
    r->state = FH_RADIO_OTHER;
    if (!strncmp(b, "state=", 6)) {
        const size_t len = strcspn(b + 6, "\n");
        snprintf(r->word, sizeof r->word, "%.*s", (int)(len < sizeof r->word ? len : sizeof r->word - 1), b + 6);
        for (unsigned i = 0; i < sizeof states / sizeof *states; i++)
            if (strlen(states[i].name) == len && !strncmp(b + 6, states[i].name, len)) r->state = states[i].state;
    }
    const char *by = strstr(b, "\nholder=");
    const size_t n = strlen(h->holder);
    r->ours = (r->state == FH_RADIO_HOLDING || r->state == FH_RADIO_PHASE) && by && n &&
              !strncmp(by + 8, h->holder, n) && (by[8 + n] == '\n' || !by[8 + n]);
    const char *raw = strstr(b, "\nraw=");
    if (raw) sscanf(raw + 5, "%47[0-9 ]", r->raw);
    const char *reason = strstr(b, "\nreason=");
    if (reason) sscanf(reason + 8, "%31[^\n]", r->reason);
    r->freq_mhz = kv(b, "freq_mhz", 0);
    r->bw_mhz = kv(b, "bw_mhz", 0);
    r->gain = kv(b, "gain", 0);
    r->signal_db = kv(b, "signal_db", 0);
    r->ant = kv(b, "ant", -1);
    return 0;
}
