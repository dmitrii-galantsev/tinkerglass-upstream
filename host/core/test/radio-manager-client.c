#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/prctl.h>

#include "tg_radio_session.h"

#undef TG_LIMIT_RADIO_MANAGER_MS
#define TG_LIMIT_RADIO_MANAGER_MS 1500

#include "tg_radio_manager.h"

extern char **environ;

static char root[2048];

static void at(char *out, const char *name) {
    snprintf(out, 4096, "%s/%s", root, name);
}

static void put(const char *name, const char *text) {
    char p[4096];
    at(p, name);
    FILE *f = fopen(p, "w");
    assert(f);
    fputs(text, f);
    fclose(f);
}

static int get(const char *name, char *buf, size_t size) {
    char p[4096];
    at(p, name);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, size - 1, f);
    buf[n] = 0;
    fclose(f);
    return (int)n;
}

static void gone(const char *name) {
    char p[4096];
    at(p, name);
    unlink(p);
}

static int fake_manager(int argc, char **argv) {
    FILE *f;
    char p[4096], mode[32] = "";
    get("mode", mode, sizeof mode);
    at(p, "out");
    f = fopen(p, "w");
    if (!f) return 90;
    fprintf(f, "argc=%d\n", argc);
    for (int i = 0; i < argc; i++) fprintf(f, "argv%d=%s\n", i, argv[i]);
    for (char **e = environ; *e; e++) fprintf(f, "env=%s\n", *e);
    fprintf(f, "leader=%d\n", getpgrp() == getpid());
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        int fd = atoi(e->d_name);
        if (e->d_name[0] == '.' || fd == dirfd(d) || fd == fileno(f)) continue;
        struct stat st;
        fstat(fd, &st);
        fprintf(f, "fd%d=%lu:%lu:%d\n", fd, (unsigned long)st.st_dev, (unsigned long)st.st_ino,
                (fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
    }
    if (d) closedir(d);
    struct sigaction sa;
    sigaction(SIGTERM, NULL, &sa);
    sigset_t mask;
    sigprocmask(SIG_SETMASK, NULL, &mask);
    fprintf(f, "term=%d blocked=%d\n", sa.sa_handler == SIG_DFL, sigismember(&mask, SIGTERM));
    fclose(f);
    char pid[32];
    snprintf(pid, sizeof pid, "%d", getpid());
    put("pid", pid);
    if (!strcmp(mode, "fail")) return 3;
    if (!strcmp(mode, "signal")) raise(SIGKILL);
    if (!strcmp(mode, "stray") || !strcmp(mode, "stray-hang")) {
        pid_t c = fork();
        if (c == 0) {
            for (;;) pause();
        }
        snprintf(pid, sizeof pid, "%d", c);
        put("stray", pid);
        if (!strcmp(mode, "stray")) return 0;
    }
    if (!strcmp(mode, "hang") || !strcmp(mode, "stray-hang")) {
        signal(SIGTERM, SIG_IGN);
        for (;;) pause();
    }
    return 0;
}

static int lock_ino_ok(const char *out, int expect_fd) {
    char key[16];
    snprintf(key, sizeof key, "fd%d=", expect_fd);
    return strstr(out, key) != NULL;
}

static int dead(const char *name) {
    char buf[32];
    if (get(name, buf, sizeof buf) <= 0) return 1;
    pid_t pid = atoi(buf);
    for (int i = 0; i < 200; i++) {
        char p[64], st[512];
        snprintf(p, sizeof p, "/proc/%d/stat", pid);
        FILE *f = fopen(p, "r");
        if (!f) return 1;
        size_t n = fread(st, 1, sizeof st - 1, f);
        st[n] = 0;
        fclose(f);
        char *s = strrchr(st, ')');
        if (s && s[2] == 'Z') return 1;
        usleep(10000);
    }
    return 0;
}

static int run(int fd, enum tg_rc_role role, uint64_t lease, const char *op, const char *mode) {
    put("mode", mode);
    gone("out");
    gone("pid");
    gone("stray");
    return tg_rm_run(fd, role, lease, op);
}

static int ran(void) {
    char buf[8];
    return get("out", buf, sizeof buf) > 0;
}

static int lock_free(int data) {
    int probe = openat(data, TG_FILE_RADIO_LOCK, O_RDWR | O_CLOEXEC);
    assert(probe >= 0);
    int ok = !flock(probe, LOCK_EX | LOCK_NB);
    close(probe);
    return ok;
}

static void client(const char *expect_path) {
    char p[4096];
    snprintf(p, sizeof p, "%s%s", root, TG_PATH_DATA);
    int opened = open(p, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    assert(opened >= 0);
    int data = fcntl(opened, F_DUPFD_CLOEXEC, 40);
    assert(data >= 40 && close(opened) == 0);
    tg_rc_state s;
    assert(tg_rc_read(data, &s) == 0);
    assert(tg_rc_update(data, &s, TG_RC_START, TG_RC_NONE, 42) == 0);
    assert(tg_rc_update(data, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0) == 0);
    assert(tg_rc_update(data, &s, TG_RC_ACCEPT, TG_RC_ANALOG, s.ticket) == 0);
    int lease_fd = tg_rc_update(data, &s, TG_RC_TAKE, TG_RC_ANALOG, 1);
    assert(lease_fd >= 0);
    uint64_t lease = s.lease;

    int moved = fcntl(lease_fd, F_DUPFD_CLOEXEC, 20);
    assert(moved >= 20 && close(lease_fd) == 0);
    lease_fd = moved;
    int junk3 = fcntl(STDERR_FILENO, F_DUPFD, 30);
    assert(junk3 >= 30 && dup2(junk3, 3) == 3 && dup2(junk3, 4) == 4);
    int junk4 = 4;
    int extra = open("/dev/null", O_RDONLY);
    assert(extra > 4);

    assert(tg_rm_available());
    char path[4096];
    assert(tg_rm_path(path, sizeof path) == 0 && !strcmp(path, expect_path));

    int pipefd[2];
    assert(pipe(pipefd) == 0 && dup2(pipefd[0], STDIN_FILENO) == STDIN_FILENO);
    close(pipefd[0]);
    signal(SIGTERM, SIG_IGN);
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigprocmask(SIG_BLOCK, &block, NULL);
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "ok") == 0);
    sigprocmask(SIG_UNBLOCK, &block, NULL);
    signal(SIGTERM, SIG_DFL);
    close(pipefd[1]);
    char out[8192];
    assert(get("out", out, sizeof out) > 0);
    char want[4200];
    snprintf(want, sizeof want, "argc=4\nargv0=%s\nargv1=load\nargv2=1\nargv3=%" PRIu64 "\n", path, lease);
    assert(!strncmp(out, want, strlen(want)));
    snprintf(want, sizeof want, "env=TG_ROOT=%s\nenv=TG_TEST_RUN=", root);
    assert(strstr(out, want));
    assert(strstr(out, "env=") == strstr(out, want) && !strstr(strstr(out, want) + strlen(want), "env=TG_") &&
           !strstr(out, "env=PATH") && !strstr(out, "LD_PRELOAD"));
    assert(strstr(out, "leader=1\n"));
    assert(strstr(out, "term=1 blocked=0"));
    struct stat lk, nul;
    assert(fstat(lease_fd, &lk) == 0 && stat("/dev/null", &nul) == 0);
    snprintf(want, sizeof want, "fd4=%lu:%lu:0\n", (unsigned long)lk.st_dev, (unsigned long)lk.st_ino);
    assert(strstr(out, want));
    snprintf(want, sizeof want, "fd0=%lu:%lu:0\n", (unsigned long)nul.st_dev, (unsigned long)nul.st_ino);
    assert(strstr(out, want));
    assert(!lock_ino_ok(out, 3));
    for (int fd = 5; fd < 64; fd++) assert(!lock_ino_ok(out, fd));
    assert(fcntl(lease_fd, F_GETFD) == FD_CLOEXEC);
    assert(fcntl(extra, F_GETFD) == 0 && fcntl(junk4, F_GETFD) == 0);
    assert(dead("pid"));

    assert(run(lease_fd, TG_RC_ANALOG, lease, "quiet", "ok") == 0 && ran());
    assert(run(lease_fd, TG_RC_FOXHUNT, lease, "restore", "ok") == 0 && ran());
    int lease_at4 = dup(lease_fd);
    assert(dup2(lease_at4, 4) == 4 && fcntl(4, F_SETFD, FD_CLOEXEC) == 0);
    close(lease_at4);
    assert(run(4, TG_RC_ANALOG, lease, "restore", "ok") == 0);
    assert(get("out", out, sizeof out) > 0);
    snprintf(want, sizeof want, "fd4=%lu:%lu:0\n", (unsigned long)lk.st_dev, (unsigned long)lk.st_ino);
    assert(strstr(out, want) && !lock_ino_ok(out, 3));
    assert(fcntl(4, F_GETFD) == FD_CLOEXEC);

    const char *bad_ops[] = { "flash", "", "load ", "restore;reboot", "LOAD", NULL };
    for (int i = 0; bad_ops[i]; i++) {
        errno = 0;
        assert(run(lease_fd, TG_RC_ANALOG, lease, bad_ops[i], "ok") < 0 && errno == EINVAL && !ran());
    }
    assert(run(lease_fd, TG_RC_ANALOG, lease, NULL, "ok") < 0 && !ran());
    assert(run(lease_fd, TG_RC_NONE, lease, "load", "ok") < 0 && !ran());
    assert(run(lease_fd, (enum tg_rc_role)7, lease, "load", "ok") < 0 && !ran());
    assert(run(lease_fd, TG_RC_ANALOG, 0, "load", "ok") < 0 && !ran());
    assert(run(extra, TG_RC_ANALOG, lease, "load", "ok") < 0 && !ran());
    assert(run(2, TG_RC_ANALOG, lease, "load", "ok") < 0 && !ran());
    assert(run(999, TG_RC_ANALOG, lease, "load", "ok") < 0 && !ran());
    int gate = openat(data, TG_FILE_RADIO_JOURNAL, O_RDONLY | O_CLOEXEC);
    assert(gate >= 0);
    assert(run(gate, TG_RC_ANALOG, lease, "load", "ok") < 0 && !ran());
    close(gate);

    errno = 0;
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "fail") < 0 && errno == EIO && ran() && dead("pid"));
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "signal") < 0 && ran() && dead("pid"));

    int64_t t0 = tg_rm_now_ms();
    errno = 0;
    assert(run(lease_fd, TG_RC_ANALOG, lease, "restore", "hang") < 0 && errno == ETIMEDOUT);
    int64_t took = tg_rm_now_ms() - t0;
    assert(took >= 1500 && took < 5000);
    assert(dead("pid"));

    errno = 0;
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "stray") < 0 && errno == EIO);
    assert(dead("pid") && dead("stray"));
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "stray-hang") < 0 && errno == ETIMEDOUT);
    assert(dead("pid") && dead("stray"));

    struct sigaction ign = { .sa_handler = SIG_IGN }, old;
    sigaction(SIGCHLD, &ign, &old);
    errno = 0;
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "ok") < 0 && errno == ECHILD && !ran());
    struct sigaction nocld = { .sa_handler = SIG_DFL, .sa_flags = SA_NOCLDWAIT };
    sigaction(SIGCHLD, &nocld, NULL);
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "ok") < 0 && errno == ECHILD && !ran());
    sigaction(SIGCHLD, &old, NULL);

    char mgr[4096];
    snprintf(mgr, sizeof mgr, "%s", path);
    assert(chmod(mgr, 0775) == 0);
    assert(!tg_rm_available());
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "ok") < 0 && errno == ENOENT && !ran());
    assert(chmod(mgr, 0755) == 0 && tg_rm_available());
    char aside[4200];
    snprintf(aside, sizeof aside, "%s.real", mgr);
    assert(rename(mgr, aside) == 0);
    assert(!tg_rm_available());
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "ok") < 0 && errno == ENOENT && !ran());
    assert(symlink(aside, mgr) == 0);
    assert(!tg_rm_available());
    assert(run(lease_fd, TG_RC_ANALOG, lease, "load", "ok") < 0 && !ran());
    assert(unlink(mgr) == 0 && rename(aside, mgr) == 0);

    assert(run(lease_fd, TG_RC_ANALOG, lease, "restore", "ok") == 0);
    assert(!lock_free(data));
    close(lease_fd);
    close(4);
    assert(lock_free(data));
    close(junk3);
    close(extra);
    close(data);
}

int main(int argc, char **argv) {
    const char *base = strrchr(argv[0], '/');
    base = base ? base + 1 : argv[0];
    const char *r = getenv("TG_ROOT");
    if (!r) return 2;
    snprintf(root, sizeof root, "%s", r);
    if (!strcmp(base, "radiomanager")) return fake_manager(argc, argv);
    if (argc == 3 && !strcmp(argv[1], "unavailable")) {
        char path[4096];
        assert(!tg_rm_available() && tg_rm_path(path, sizeof path) < 0);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "client")) {
        assert(prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
        pid_t child = fork();
        assert(child >= 0);
        if (!child) {
            client(argv[2]);
            return 0;
        }
        int status, result = 1;
        for (;;) {
            pid_t pid = wait(&status);
            if (pid < 0 && errno == EINTR) continue;
            if (pid < 0) break;
            if (pid == child) result = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        return result;
    }
    if (argc == 2 && !strcmp(argv[1], "provision")) {
        char p[4096];
        snprintf(p, sizeof p, "%s%s", root, TG_PATH_DATA);
        int data = open(p, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        assert(data >= 0 && tg_rc_provision(data) == 0);
        return 0;
    }
    return 2;
}
