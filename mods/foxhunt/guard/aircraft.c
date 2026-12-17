// SPDX-License-Identifier: AGPL-3.0-or-later
/* Guard: watches DJI's aircraft state from the UI loop and remembers whether the radio may be taken.
 * Missing or stale state is never safe. Also recovers a radio left owned by a crashed receiver. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "aircraft.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "tg_contract.h"
#include "tg_foxhunt_contract.h"
#include "../radio/fh_coord.h"

#define EXPORT __attribute__((visibility("default")))
#define NOTE(lvl, ...) do { if (H) TG_LOG(H, lvl, __VA_ARGS__); } while (0)

static const tg_host *H;
static char g_dir[300], g_guard[340], g_lock[340], g_recover[340], g_owner[340];
static uint64_t g_next_ms;
static int64_t g_until_ms;
static char g_state[32] = "unavailable";
static int g_safe, g_connected, g_motors = -1;
static uint64_t g_last_write_ms;
static int g_have_write;
static char g_written[256];

static void *(*g_auto_object)(void *, void *);
static void *g_status_sym, *g_status_class;
static int (*g_connected_fn)(void *), (*g_motors_fn)(void *);

static uint64_t mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static int read_text(const char *path, char *out, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t k = read(fd, out, n - 1);
    close(fd);
    if (k < 0) return -1;
    out[k] = 0;
    return (int)k;
}

static int write_atomic(const char *path, const char *text) {
    char tmp[400];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t n = strlen(text);
    int ok = write(fd, text, n) == (ssize_t)n;
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

static void publish(void) {
    char boot[64] = "";
    if (read_text("/proc/sys/kernel/random/boot_id", boot, sizeof boot) < 0) boot[0] = 0;
    boot[strcspn(boot, "\r\n")] = 0;
    char text[256];
    snprintf(text, sizeof text, "safe=%d\nstate=%s\nconnected=%d\nmotors=%d\nboot=%s\n",
             g_safe, g_state, g_connected, g_motors, boot);
    const uint64_t now = mono_ms();
    if (!g_have_write || strcmp(text, g_written) != 0) {
        if (write_atomic(g_guard, text) == 0) {
            strncpy(g_written, text, sizeof g_written - 1);
            g_written[sizeof g_written - 1] = 0;
            g_have_write = 1;
            g_last_write_ms = now;
        }
    } else if (now - g_last_write_ms >= 500) {
        utimensat(AT_FDCWD, g_guard, NULL, 0);
        g_last_write_ms = now;
    }
}

static void set_state(const char *state, int safe, int connected, int motors) {
    strncpy(g_state, state, sizeof g_state - 1);
    g_state[sizeof g_state - 1] = 0;
    g_safe = safe;
    g_connected = connected;
    g_motors = motors;
    publish();
}

static void sample(void *root) {
    if (!g_guard[0]) return;
    const uint64_t now = mono_ms();
    if (now < g_next_ms) return;
    g_next_ms = now + 250;
    if (!root || !g_auto_object || !g_status_sym || !g_status_class || !g_connected_fn || !g_motors_fn) {
        g_until_ms = 0;
        set_state("unavailable", 0, 0, -1);
        return;
    }
    void *s = g_auto_object(g_status_sym, g_status_class);
    if (!s) { g_until_ms = 0; set_state("unavailable", 0, 0, -1); return; }
    int connected = g_connected_fn(s) & 0xff;
    int motors = g_motors_fn(s) & 0xff;
    if (connected) {
        if (motors) g_until_ms = (int64_t)now + 10000;
        else g_until_ms = 0;
    }
    const int grace = (int64_t)now < g_until_ms;
    const int safe = !connected && !grace;
    set_state(!connected && grace ? "lost-link" : connected ? "connected" : "safe", safe, connected, motors);
}

static int (*g_real_does_need_update)(void *);
EXPORT int CoreRoot__DoesNeedUpdate(void *root) {
    if (!g_real_does_need_update) g_real_does_need_update = (int (*)(void *))dlsym(RTLD_NEXT, "CoreRoot__DoesNeedUpdate");
    sample(root);
    return g_real_does_need_update ? g_real_does_need_update(root) : 0;
}

static int service_running(void) {
    int fd = open(g_lock, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    int busy = flock(fd, LOCK_SH | LOCK_NB) != 0;
    close(fd);
    return busy;
}

static int clean_env(char **env, int max) {
    extern char **environ;
    int n = 0;
    for (int i = 0; environ[i] && n < max - 1; i++)
        if (strncmp(environ[i], "LD_PRELOAD=", 11) && strncmp(environ[i], "TG_", 3)) env[n++] = environ[i];
    env[n] = NULL;
    return n;
}

static void spawn_recover(void) {
    static char *env[256];
    if (!g_recover[0] || access(g_recover, X_OK) != 0) return;
    clean_env(env, 256);
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
        for (int fd = 3; fd < 1024; fd++) close(fd);
        char *argv[] = { g_recover, (char *)"recover", g_dir, NULL };
        execve(g_recover, argv, env);
        _exit(127);
    } else if (pid > 0) {
        waitpid(pid, NULL, 0);
    }
}

static void *recover_main(void *arg) {
    (void)arg;
    struct timespec ts = { 2, 0 };
    nanosleep(&ts, NULL);
    uint64_t last = 0;
    for (;;) {
        int dir = fh_data();
        tg_rc_state s;
        int pending = dir >= 0 && !tg_rc_read(dir, &s) && s.front == TG_RC_FOXHUNT && !s.recovering;
        if (pending && !s.owner) fh_yield_orphan(dir, s.grant);
        if (dir >= 0) close(dir);
        if (pending && s.owner && tg_rc_live(&s) && !service_running() && fh_owner_current(g_owner)) {
            const uint64_t now = mono_ms();
            if (now - last >= 5000) { last = now; spawn_recover(); }
        }
        usleep(1000000);
    }
    return NULL;
}

#include "view.h"

int foxhunt_guard_start(const tg_host *host) {
    H = host;
    char dir[300];
    if (H->path(TG_PATH_KIND_DATA, NULL, dir, sizeof dir) < 0) return 0;
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    snprintf(g_guard, sizeof g_guard, "%s/%s", g_dir, TG_FILE_ANALOG_FLYING);
    snprintf(g_lock, sizeof g_lock, "%s/%s", g_dir, TG_FILE_ANALOG_SERVICE_LOCK);
    snprintf(g_owner, sizeof g_owner, "%s/%s", g_dir, TG_FILE_FOXHUNT_RADIO_OWNER);
    char files[300];
    if (H->path(TG_PATH_KIND_FILES, NULL, files, sizeof files) >= 0)
        snprintf(g_recover, sizeof g_recover, "%s/bin/foxhunt_radio", files);
    *(void **)&g_auto_object = dlsym(RTLD_DEFAULT, "EwGetAutoObject");
    g_status_sym = dlsym(RTLD_DEFAULT, "DuOSDgCommonStatus");
    g_status_class = dlsym(RTLD_DEFAULT, "__vmt_DuOSDCommonStatus");
    *(void **)&g_connected_fn = dlsym(RTLD_DEFAULT, "DuOSDCommonStatus_OnGetIsUavConnectedProp");
    *(void **)&g_motors_fn = dlsym(RTLD_DEFAULT, "DuOSDCommonStatus_OnGetIsMotorUpProp");
    if (!g_motors_fn || !g_connected_fn || !g_status_sym || !g_status_class || !g_auto_object)
        NOTE(TG_WARN, "aircraft state symbols unavailable: Fox Hunt will refuse to take the radio");
    publish();
    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &a, recover_main, NULL) != 0) NOTE(TG_WARN, "recovery thread not started");
    if (pthread_create(&th, &a, view_main, NULL) != 0) NOTE(TG_WARN, "Real View thread not started");
    pthread_attr_destroy(&a);
    return 0;
}
