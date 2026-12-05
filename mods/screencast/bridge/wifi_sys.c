// SPDX-License-Identifier: AGPL-3.0-or-later
/* How the wifi units touch the system: paths, files, commands and processes. In the host test's dry run a
 * command prints $TG_WIFI_ROOT/dry/<program> when that file exists. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "tg_contract.h"
#include "wifi_internal.h"

static const char *const DAEMONS[] = { "hostapd", "dnsmasq", "wpa_supplicant" };
#define NDAEMONS (sizeof DAEMONS / sizeof *DAEMONS)

static const volatile sig_atomic_t *g_stop;
static pid_t g_stopped[NDAEMONS];      /* signalled by the last daemons_stop: may still be in /proc */
static size_t g_nstopped;

int wifi_fail(char *err, size_t n, const char *fmt, ...) {
    if (err && n) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, n, fmt, ap);
        va_end(ap);
    }
    return -1;
}

static void trim(char *s) {
    size_t l = strlen(s);
    while (l && (s[l - 1] == '\n' || s[l - 1] == '\r' || s[l - 1] == ' ')) s[--l] = 0;
}

/* ---- paths and files ---------------------------------------------------------------------- */

void sys_path(char *out, size_t n, const char *fmt, ...) {
    const char *root = wifi_dry_run() ? getenv("TG_WIFI_ROOT") : NULL;
    int k = snprintf(out, n, "%s", root ? root : "");
    if (k < 0 || (size_t)k >= n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + k, n - (size_t)k, fmt, ap);
    va_end(ap);
}

void sys_run_path(char *out, size_t n, const char *name) {
    const char *dir = getenv("TG_RUN_DIR");
    if (dir && *dir) snprintf(out, n, "%s/%s", dir, name);
    else sys_path(out, n, "%s/screencast/%s", TG_PATH_RUN, name);
}

int sys_read(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n - 1);
    int e = errno;
    close(fd);
    errno = e;
    if (r < 0) return -1;
    buf[r] = 0;
    return (int)r;
}

int sys_write(const char *path, mode_t mode, const char *text, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return -1;
    int rc = write(fd, text, len) == (ssize_t)len && fchmod(fd, mode) == 0 ? 0 : -1;
    int e = errno;
    if (close(fd) < 0 && !rc) return -1;
    errno = e;
    return rc;
}

void sys_mkdirs(const char *path, mode_t mode) {
    char b[WIFI_PATH_MAX];
    snprintf(b, sizeof b, "%s", path);
    for (char *p = b + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(b, mode);
        *p = '/';
    }
    mkdir(b, mode);
}

/* hostapd and wpa_supplicant run as the wifi user: what they read or create must be theirs */
static int give_to_daemon(const char *path) {
    if (wifi_dry_run() || geteuid() != 0) return 0;
    return chown(path, TG_WIFI_DAEMON_UID, TG_WIFI_DAEMON_UID);
}

int sys_write_conf(const char *path, const char *text, int len, int for_daemon, char *err, size_t n) {
    if (len < 0 || len >= WIFI_CONF_MAX) return wifi_fail(err, n, "config %s too long", path);
    if (sys_write(path, 0600, text, (size_t)len) < 0) return wifi_fail(err, n, "cannot write %s: %s", path, strerror(errno));
    if (for_daemon && give_to_daemon(path) < 0)
        return wifi_fail(err, n, "cannot hand %s to the daemon user: %s", path, strerror(errno));
    return 0;
}

void sys_sockets_dir(char *out, size_t n) {
    sys_path(out, n, "%s", TG_WIFI_SOCKETS_DIR);
    sys_mkdirs(out, 0770);
    if (wifi_dry_run() || geteuid() != 0) return;
    if (give_to_daemon(out) < 0 || chmod(out, 0770) < 0) {}
}

/* ---- time --------------------------------------------------------------------------------- */

long long sys_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

void sys_stop_on(const volatile sig_atomic_t *flag) { g_stop = flag; }

static int stopped(void) { return g_stop && *g_stop; }

int sys_nap(int ms) {
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
    return stopped();
}

/* ---- commands ----------------------------------------------------------------------------- */

static void dry_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void dry_log(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    if (k < 0) return;
    if ((size_t)k > sizeof b - 2) k = (int)sizeof b - 2;
    b[k++] = '\n';
    int fd = open(getenv("TG_WIFI_DRY_RUN"), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return;
    if (write(fd, b, (size_t)k) < 0) {}
    close(fd);
}

static int dry_command(const char *const argv[], char *out, size_t n) {
    char line[768] = "";
    for (int i = 0; argv[i]; i++) {
        size_t l = strlen(line);
        snprintf(line + l, sizeof line - l, "%s%s", i ? " " : "", argv[i]);
    }
    dry_log("%s", line);
    if (out && n) {
        const char *prog = strrchr(argv[0], '/');
        char p[WIFI_PATH_MAX];
        sys_path(p, sizeof p, "/dry/%s", prog ? prog + 1 : argv[0]);
        if (sys_read(p, out, n) < 0) out[0] = 0;
        trim(out);
    }
    return 0;
}

static int open_output(int capture) {
    if (capture) {
        char p[WIFI_PATH_MAX];
        sys_run_path(p, sizeof p, "wifi.out");
        int fd = open(p, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) return fd;
    }
    return open("/dev/null", O_RDWR | O_CLOEXEC);
}

static void exec_child(const char *const argv[], int outfd) {
    setpgid(0, 0);
    int nul = open("/dev/null", O_RDONLY);
    if (nul >= 0) dup2(nul, 0);
    dup2(outfd, 1);
    dup2(outfd, 2);
    for (int fd = 3; fd < 1024; fd++) close(fd);
    execv(argv[0], (char *const *)argv);
    dprintf(2, "%s: %s", argv[0], strerror(errno));
    _exit(127);
}

/* its exit status, or a RUN_ value once it was killed (its whole process group) */
static int wait_child(pid_t pid, int ms, int stoppable) {
    long long end = sys_ms() + ms;
    for (;;) {
        int st;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : RUN_SIGNALED;
        if (r < 0 && errno != EINTR) return RUN_FAILED;
        int why = stoppable && stopped() ? RUN_STOPPED : sys_ms() >= end ? RUN_TIMEOUT : 0;
        if (why) {
            kill(-pid, SIGKILL);
            waitpid(pid, NULL, 0);
            return why;
        }
        usleep(5000);
    }
}

static int run(const char *const argv[], int ms, int stoppable, char *out, size_t n) {
    if (out && n) out[0] = 0;
    if (wifi_dry_run()) return dry_command(argv, out, n);
    int fd = open_output(out && n);
    pid_t pid = fork();
    if (pid < 0) {
        if (fd >= 0) close(fd);
        return RUN_FAILED;
    }
    if (pid == 0) exec_child(argv, fd);
    setpgid(pid, pid);
    int rc = wait_child(pid, ms, stoppable);
    if (out && n && fd >= 0) {
        ssize_t r = pread(fd, out, n - 1, 0);
        out[r > 0 ? r : 0] = 0;
        trim(out);
    }
    if (fd >= 0) close(fd);
    return rc;
}

/* argv (no shell, stdin /dev/null) until it exits or ms passed; with out, its output (stdout and stderr),
 * trimmed. Its exit status, or a RUN_ value. */
int sys_run(const char *const argv[], int ms, char *out, size_t n) { return run(argv, ms, 0, out, n); }

/* the same, and a stop kills it */
int sys_run_stoppable(const char *const argv[], int ms, char *out, size_t n) { return run(argv, ms, 1, out, n); }

/* "<what> failed (<why>)[: <first line of out>]" */
int sys_failed(const char *what, int rc, int ms, const char *out, char *err, size_t n) {
    char why[48];
    if (rc > 0) snprintf(why, sizeof why, "exit %d", rc);
    else if (rc == RUN_TIMEOUT) snprintf(why, sizeof why, "timed out after %d ms", ms);
    else if (rc == RUN_SIGNALED) snprintf(why, sizeof why, "killed by a signal");
    else if (rc == RUN_STOPPED) snprintf(why, sizeof why, "interrupted");
    else snprintf(why, sizeof why, "could not run");
    int line = (int)strcspn(out, "\n");
    return wifi_fail(err, n, "%s failed (%s)%s%.*s", what, why, line ? ": " : "", line, out);
}

/* a command that has to succeed; its output is kept only for the message */
int sys_step(const char *what, const char *const argv[], int ms, char *err, size_t n) {
    char out[256] = "";
    int rc = sys_run(argv, ms, err ? out : NULL, sizeof out);
    return rc == 0 ? 0 : sys_failed(what, rc, ms, out, err, n);
}

/* ---- processes ---------------------------------------------------------------------------- */

static int comm_is(pid_t pid, const char *comm) {
    char p[WIFI_PATH_MAX], b[64];
    sys_path(p, sizeof p, "/proc/%d/comm", (int)pid);
    if (sys_read(p, b, sizeof b) < 0) return 0;
    trim(b);
    return !strcmp(b, comm);
}

static int alive(pid_t pid, const char *comm) { return pid > 1 && comm_is(pid, comm) && kill(pid, 0) == 0; }

static int was_stopped(pid_t pid) {
    for (size_t i = 0; i < g_nstopped; i++)
        if (g_stopped[i] == pid) return 1;
    return 0;
}

/* a process named comm, other than the daemons we just stopped; 0 if none */
pid_t proc_find(const char *comm) {
    char p[WIFI_PATH_MAX];
    sys_path(p, sizeof p, "/proc");
    DIR *d = opendir(p);
    if (!d) return 0;
    pid_t found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        char *end;
        long pid = strtol(e->d_name, &end, 10);
        if (e->d_name[0] < '0' || e->d_name[0] > '9' || *end || pid <= 1) continue;
        if (!was_stopped((pid_t)pid) && comm_is((pid_t)pid, comm)) found = (pid_t)pid;
    }
    closedir(d);
    return found;
}

void daemon_pidfile(char *out, size_t n, const char *comm) {
    char name[32];
    snprintf(name, sizeof name, "%s.pid", comm);
    sys_run_path(out, n, name);
}

static pid_t pidfile_pid(const char *comm) {
    char p[WIFI_PATH_MAX], b[32];
    daemon_pidfile(p, sizeof p, comm);
    if (sys_read(p, b, sizeof b) < 0) return 0;
    long pid = strtol(b, NULL, 10);
    return pid > 1 ? (pid_t)pid : 0;
}

int daemon_alive(const char *comm) { return alive(pidfile_pid(comm), comm); }

/* hostapd and wpa_supplicant cannot write a pidfile in the run dir: the bridge does */
void daemon_record(const char *comm) {
    pid_t pid = proc_find(comm);
    if (!pid) return;
    char p[WIFI_PATH_MAX], b[24];
    daemon_pidfile(p, sizeof p, comm);
    int k = snprintf(b, sizeof b, "%d\n", (int)pid);
    sys_write(p, 0644, b, (size_t)k);
}

/* Our daemons, by pidfile: SIGTERM, SIGKILL after ms. 1 when any pidfile was there. */
int daemons_stop(int ms) {
    pid_t pids[NDAEMONS] = { 0 };
    int had = 0;
    g_nstopped = 0;
    for (size_t i = 0; i < NDAEMONS; i++) {
        char p[WIFI_PATH_MAX];
        pid_t pid = pidfile_pid(DAEMONS[i]);
        daemon_pidfile(p, sizeof p, DAEMONS[i]);
        had |= unlink(p) == 0;
        if (!pid || !comm_is(pid, DAEMONS[i])) continue;
        pids[i] = g_stopped[g_nstopped++] = pid;
        if (wifi_dry_run()) dry_log("kill %s %d", DAEMONS[i], (int)pid);
        else kill(pid, SIGTERM);
    }
    if (wifi_dry_run()) return had;
    long long end = sys_ms() + ms;
    for (;;) {
        int left = 0;
        for (size_t i = 0; i < NDAEMONS; i++) left += alive(pids[i], DAEMONS[i]);
        if (!left || sys_ms() >= end) break;
        usleep(20000);
    }
    int killed = 0;
    for (size_t i = 0; i < NDAEMONS; i++)
        if (alive(pids[i], DAEMONS[i])) {
            kill(pids[i], SIGKILL);
            killed = 1;
        }
    if (killed) usleep(100000);
    return had;
}
