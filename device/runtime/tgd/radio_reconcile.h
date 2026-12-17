#ifndef TGD_RADIO_RECONCILE_H
#define TGD_RADIO_RECONCILE_H

#include "tg_radio_manager.h"
#include <limits.h>

static inline uint64_t rr_boot_hash(const char *id, ssize_t n) {
    if (n == 37 && id[36] == '\n') n = 36;
    if (n != 36) return 0;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (int i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') return 0;
        } else if (!id[i] || !strchr("0123456789abcdef", id[i])) return 0;
        hash = (hash ^ (unsigned char)id[i]) * UINT64_C(1099511628211);
    }
    return hash;
}

static inline int rr_marker_ok(int dir, const char *name, const char *pending, uint64_t boot, int own) {
    struct stat st;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW)) return errno == ENOENT;
    if (!own || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size <= 0 || st.st_size > 40) return 0;
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    char text[48];
    ssize_t n = read(fd, text, sizeof text);
    close(fd);
    if (n != st.st_size) return 0;
    if ((size_t)n == strlen(pending) && !memcmp(text, pending, n)) return 1;
    return rr_boot_hash(text, n) == boot;
}

static inline int rr_markers_ok(int dir, const tg_rc_state *s) {
    int analog = s->owner == TG_RC_ANALOG;
    return rr_marker_ok(dir, TG_FILE_RADIO_ANALOG_MARKER, "unverified\n", s->boot, analog) &&
           rr_marker_ok(dir, TG_FILE_RADIO_FOXHUNT_MARKER, "restoring\n", s->boot, !analog);
}

static inline int rr_tool_ok(const char *tool) {
    struct stat st;
    return tool && tool[0] == '/' && !lstat(tool, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
           (st.st_mode & 07777) == 0755;
}

static inline int rr_run(int lock, const char *tool, const tg_rc_state *s, long ms) {
    struct sigaction chld;
    if (sigaction(SIGCHLD, NULL, &chld) || chld.sa_handler == SIG_IGN || (chld.sa_flags & SA_NOCLDWAIT)) return -1;
    char path[PATH_MAX], role[24], lease[24], op[] = "reconcile";
    if (snprintf(path, sizeof path, "%s", tool) >= (int)sizeof path) return -1;
    snprintf(role, sizeof role, "%d", (int)s->owner);
    snprintf(lease, sizeof lease, "%" PRIu64, s->lease);
    char *argv[] = { path, op, role, lease, NULL };
#ifdef TG_HOST
    char root[PATH_MAX + 16], run[PATH_MAX + 16];
    const char *rv = getenv("TG_ROOT"), *tv = getenv("TG_TEST_RUN");
    snprintf(root, sizeof root, "TG_ROOT=%s", rv ? rv : "");
    snprintf(run, sizeof run, "TG_TEST_RUN=%s", tv ? tv : "");
    char *envp[] = { root, run, NULL };
#else
    char *envp[] = { NULL };
#endif
    int null = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) tg_rm_child(lock, path, argv, envp, null);
    close(null);
    if (pid < 0) return -1;
    setpgid(pid, pid);
    const int64_t end = tg_rm_now_ms() + ms;
    siginfo_t info;
    int done = 0;
    for (;;) {
        memset(&info, 0, sizeof info);
        if (waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT)) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (info.si_pid == pid) { done = 1; break; }
        if (tg_rm_now_ms() >= end) break;
        struct timespec nap = { 0, (long)TG_LIMIT_RADIO_POLL_MS * 1000000L };
        nanosleep(&nap, NULL);
    }
    kill(-pid, SIGKILL);
    while (waitid(P_PID, (id_t)pid, &info, WEXITED) && errno == EINTR) {}
    int stray = 0;
    for (int i = 0; kill(-pid, 0) == 0 || errno != ESRCH; i++) {
        stray = 1;
        if (i >= 100) return -1;
        kill(-pid, SIGKILL);
        struct timespec nap = { 0, 10000000L };
        nanosleep(&nap, NULL);
    }
    return done && !stray && info.si_code == CLD_EXITED && info.si_status == 0 ? 0 : -1;
}

static inline int tgd_radio_reconcile(int dir, tg_rc_state *s, const char *tool, long ms) {
    struct stat st;
    uint64_t now = tg_rc_boot();
    int analog = s->owner == TG_RC_ANALOG;
    if (!now || !s->boot || s->boot == now || !s->lease ||
        (!analog && s->owner != TG_RC_FOXHUNT) || s->obligations != (uint64_t)analog || tg_rc_live(s) ||
        !fstatat(dir, TG_FILE_RADIO_PENDING, &st, AT_SYMLINK_NOFOLLOW) || errno != ENOENT ||
        !rr_markers_ok(dir, s) || !rr_tool_ok(tool)) return -1;
    if (!s->draining && tg_rc_update(dir, s, TG_RC_DRAIN, TG_RC_NONE, 0)) return -1;
    if (s->target || s->ticket) return -1;
    uint64_t ino = s->gate_ino;
    int gate = tg_rc_lock(dir, TG_FILE_RADIO_GATE, 0, &ino);
    if (gate < 0) return -1;
    tg_rc_state held;
    if (tg_rc_read(dir, &held) || memcmp(&held, s, sizeof held)) return tg_rc_close(gate, -1);
    ino = s->lock_ino;
    int lock = tg_rc_lock(dir, TG_FILE_RADIO_LOCK, 0, &ino);
    close(gate);
    if (lock < 0) return -1;
    int ok = !rr_run(lock, tool, s, ms) && !tg_rc_read(dir, &held) && !memcmp(&held, s, sizeof held) &&
             rr_markers_ok(dir, s);
    if (ok) {
        const char *own = analog ? TG_FILE_RADIO_ANALOG_MARKER : TG_FILE_RADIO_FOXHUNT_MARKER;
        ok = (!unlinkat(dir, own, 0) || errno == ENOENT) && !fsync(dir);
    }
    close(lock);
    return ok ? tg_rc_update(dir, s, TG_RC_CONFIRM, (enum tg_rc_role)s->owner, s->lease) : -1;
}

#endif
