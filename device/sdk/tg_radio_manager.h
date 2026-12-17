#ifndef TG_RADIO_MANAGER_H
#define TG_RADIO_MANAGER_H

#include "tg_radio_session.h"
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>

#define TG_RM_FD 4

static inline int tg_rm_path(char *out, size_t size) {
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe);
    if (n <= 0 || n >= (ssize_t)sizeof exe) return -1;
    exe[n] = 0;
    char *name = strrchr(exe, '/');
    if (!name || !name[1]) return -1;
    *name = 0;
    char *bin = strrchr(exe, '/');
    if (!bin || strcmp(bin + 1, "bin")) return -1;
    *bin = 0;
    char *id = strrchr(exe, '/');
    if (!id || !id[1] || id[1] == '.') return -1;
    *id = 0;
    char *mods = strrchr(exe, '/');
    if (!mods || strcmp(mods + 1, "mods")) return -1;
    int w = snprintf(out, size, "%s/%s", exe, TG_TOOL_RADIO_MANAGER);
    if (w <= 0 || w >= (int)size) return -1;
    struct stat st;
    if (lstat(out, &st) || !S_ISREG(st.st_mode) || (st.st_mode & (S_IWGRP | S_IWOTH)) ||
        !(st.st_mode & S_IXUSR) || access(out, X_OK)) return -1;
    return 0;
}

static inline int tg_rm_available(void) {
    char path[4096];
    return !tg_rm_path(path, sizeof path);
}

static inline int tg_rm_lock_is(int fd) {
    struct stat held, named;
    int dir = tg_rc_session_open(TG_PATH_DATA, O_DIRECTORY);
    if (dir < 0) return 0;
    int ok = !fstat(fd, &held) && !fstatat(dir, TG_FILE_RADIO_LOCK, &named, AT_SYMLINK_NOFOLLOW) &&
             S_ISREG(held.st_mode) && held.st_nlink == 1 && held.st_dev == named.st_dev && held.st_ino == named.st_ino;
    close(dir);
    return ok;
}

static inline int64_t tg_rm_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static inline void tg_rm_child(int fd, const char *path, char *const argv[], char *const envp[], int null) {
    sigset_t all;
    sigemptyset(&all);
    struct sigaction dfl = { .sa_handler = SIG_DFL };
    for (int sig = 1; sig < NSIG; sig++) sigaction(sig, &dfl, NULL);
    sigprocmask(SIG_SETMASK, &all, NULL);
    if (setpgid(0, 0)) _exit(127);
    if (fd == TG_RM_FD ? fcntl(fd, F_SETFD, 0) : dup2(fd, TG_RM_FD) != TG_RM_FD) _exit(127);
    if (dup2(null, STDIN_FILENO) != STDIN_FILENO) _exit(127);
    if (fcntl(STDOUT_FILENO, F_GETFD) < 0 && dup2(null, STDOUT_FILENO) != STDOUT_FILENO) _exit(127);
    if (fcntl(STDERR_FILENO, F_GETFD) < 0 && dup2(null, STDERR_FILENO) != STDERR_FILENO) _exit(127);
    if (fcntl(STDOUT_FILENO, F_SETFD, 0) || fcntl(STDERR_FILENO, F_SETFD, 0)) _exit(127);
    close(3);
#ifdef SYS_close_range
    if (syscall(SYS_close_range, TG_RM_FD + 1, ~0U, 0))
#endif
    {
        struct rlimit lim;
        unsigned max = !getrlimit(RLIMIT_NOFILE, &lim) && lim.rlim_cur != RLIM_INFINITY && lim.rlim_cur < 65536
                           ? (unsigned)lim.rlim_cur : 65536;
        for (unsigned i = TG_RM_FD + 1; i < max; i++) close((int)i);
    }
    execve(path, argv, envp);
    _exit(127);
}

static inline int tg_rm_run(int fd, enum tg_rc_role role, uint64_t lease, const char *operation) {
    if (!operation || (strcmp(operation, "load") && strcmp(operation, "quiet") && strcmp(operation, "restore")) ||
        (role != TG_RC_ANALOG && role != TG_RC_FOXHUNT) || !lease || fd <= STDERR_FILENO ||
        fcntl(fd, F_GETFD) < 0 || !tg_rm_lock_is(fd)) return tg_rc_error(EINVAL);
    char path[4096], op[16], r[24], l[24];
    if (tg_rm_path(path, sizeof path)) return tg_rc_error(ENOENT);
    snprintf(op, sizeof op, "%s", operation);
    snprintf(r, sizeof r, "%d", (int)role);
    snprintf(l, sizeof l, "%" PRIu64, lease);
    char *argv[] = { path, op, r, l, NULL };
#ifdef TG_HOST
    char root[4200], run[4200];
    const char *rv = getenv("TG_ROOT"), *tv = getenv("TG_TEST_RUN");
    snprintf(root, sizeof root, "TG_ROOT=%s", rv ? rv : "");
    snprintf(run, sizeof run, "TG_TEST_RUN=%s", tv ? tv : "");
    char *envp[] = { root, run, NULL };
#else
    char *envp[] = { NULL };
#endif
    struct sigaction chld;
    if (sigaction(SIGCHLD, NULL, &chld) || chld.sa_handler == SIG_IGN || (chld.sa_flags & SA_NOCLDWAIT))
        return tg_rc_error(ECHILD);
    int null = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) tg_rm_child(fd, path, argv, envp, null);
    close(null);
    if (pid < 0) return -1;
    setpgid(pid, pid);
    const int64_t end = tg_rm_now_ms() + TG_LIMIT_RADIO_MANAGER_MS;
    siginfo_t info;
    int done = 0, failed = 0;
    for (;;) {
        memset(&info, 0, sizeof info);
        if (waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT)) {
            if (errno == EINTR) continue;
            failed = 1;
            break;
        }
        if (info.si_pid == pid) { done = 1; break; }
        if (tg_rm_now_ms() >= end) break;
        struct timespec nap = { 0, (long)TG_LIMIT_RADIO_POLL_MS * 1000000L };
        nanosleep(&nap, NULL);
    }
    if (failed) return tg_rc_error(ECHILD);
    kill(-pid, SIGKILL);
    while (waitid(P_PID, (id_t)pid, &info, WEXITED) && errno == EINTR) {}
    int stray = 0;
    for (int i = 0; kill(-pid, 0) == 0 || errno != ESRCH; i++) {
        stray = 1;
        if (i >= 100) return tg_rc_error(EBUSY);
        kill(-pid, SIGKILL);
        struct timespec nap = { 0, 10000000L };
        nanosleep(&nap, NULL);
    }
    if (stray || !done || info.si_code != CLD_EXITED || info.si_status != 0) return tg_rc_error(done ? EIO : ETIMEDOUT);
    return 0;
}

#endif
