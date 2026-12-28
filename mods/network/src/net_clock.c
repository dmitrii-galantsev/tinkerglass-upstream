// SPDX-License-Identifier: AGPL-3.0-or-later
/* `network clock [--auto] [--id=ID]`: one SNTP query to the ntp_server setting, then the goggles' clock set through
 * dji_sys's sys_event_set_date (README, Clock). duss_shell's config path is compiled into it: it runs in a mount
 * namespace of this process with a tmpfs over that directory, so DJI's directory is never written and a kill leaves
 * nothing to restore. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include "net_internal.h"
#include "tg_contract.h"
#include "tg_network_contract.h"
#include "tg_status.h"

#define ERR_MAX 200
#define AGENT_STOPPED "DJI's 2.4 GHz service, which carries the call, is stopped (by Analog or the 2.4 GHz RF kill)"

static volatile sig_atomic_t g_stop;

static void on_term(int sig) { (void)sig; g_stop = 1; }

/* The host test points these at a fake duss_shell, its own directories and a local SNTP server. */
#ifdef TG_WIFI_HOST_TEST
static const char *seam(const char *env, const char *def) {
    const char *v = getenv(env);
    return v && *v ? v : def;
}
#else
static const char *seam(const char *env, const char *def) {
    (void)env;
    return def;
}
#endif

static long long wall_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* "stopped" in the init property of DJI's 2.4 GHz agent, whose channel the call goes through. */
static int agent_stopped(void) {
#ifdef TG_WIFI_HOST_TEST
    const char *v = getenv("TG_NET_CLOCK_AGENT");
    return v && !strcmp(v, TG_DUSS_AGENT_STOPPED);
#elif defined(__ANDROID__)
    char v[PROP_VALUE_MAX] = "";
    return __system_property_get(TG_DUSS_AGENT_PROP, v) > 0 && !strcmp(v, TG_DUSS_AGENT_STOPPED);
#else
    return 0;
#endif
}

/* ---- SNTP ---------------------------------------------------------------------------------- */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* An NTP timestamp as unix ms. NTP seconds wrap in 2036: the era that lands inside the accepted span is taken. */
static long long ntp_ms(const uint8_t *p) {
    long long s = (long long)be32(p) - TG_NTP_UNIX_OFFSET;
    if (s < 0 || (s < TG_NTP_FLOOR_S && s + (1LL << 32) <= (long long)TG_NTP_FLOOR_S + TG_NTP_SPAN_S)) s += 1LL << 32;
    return s * 1000 + (((long long)be32(p + 4) * 1000) >> 32);
}

static void show_utc(long long ms, char *out, size_t n) {
    time_t t = (time_t)(ms / 1000);
    struct tm tm;
    if (!gmtime_r(&t, &tm)) {
        snprintf(out, n, "%lld", ms / 1000);
        return;
    }
    snprintf(out, n, "%04d-%02d-%02d %02d:%02d:%02d UTC", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
             tm.tm_sec);
}

/* A server's answer to the request whose transmit field was tx, checked as RFC 4330 asks of a client. t1 and t4: our
 * wall clock when it was sent and when the answer came. *now_ms: the true time at t4 (offset from all four stamps). */
int ntp_reply(const uint8_t tx[8], const uint8_t *r, size_t n, long long t1, long long t4, long long *now_ms, char *err,
              size_t en) {
    if (n < 48) return net_fail(err, en, "the NTP reply is too short (%zu bytes)", n);
    int leap = r[0] >> 6, version = r[0] >> 3 & 7, mode = r[0] & 7, stratum = r[1];
    if (mode != 4) return net_fail(err, en, "not an NTP server reply (mode %d)", mode);
    if (version < 3 || version > 4) return net_fail(err, en, "the NTP reply has version %d", version);
    if (!stratum) {
        char code[5] = "";
        for (int i = 0; i < 4 && r[12 + i] >= 0x20 && r[12 + i] < 0x7f; i++) code[i] = (char)r[12 + i];
        return net_fail(err, en, "the NTP server refused (stratum 0%s%s)", *code ? ", " : "", code);
    }
    if (stratum > TG_NTP_STRATUM_MAX) return net_fail(err, en, "the NTP server is not synchronised (stratum %d)", stratum);
    if (leap == 3) return net_fail(err, en, "the NTP server is not synchronised (leap indicator 3)");
    if (memcmp(r + 24, tx, 8)) return net_fail(err, en, "the NTP reply does not answer this request");
    if (!be32(r + 40) && !be32(r + 44)) return net_fail(err, en, "the NTP reply has no transmit time");
    if (!be32(r + 32) && !be32(r + 36)) return net_fail(err, en, "the NTP reply has no receive time");
    const long long t2 = ntp_ms(r + 32), t3 = ntp_ms(r + 40), now = t4 + ((t2 - t1) + (t3 - t4)) / 2;
    char shown[40], bound[40];
    show_utc(now, shown, sizeof shown);
    if (now < TG_NTP_FLOOR_S * 1000LL) {
        show_utc(TG_NTP_FLOOR_S * 1000LL, bound, sizeof bound);
        return net_fail(err, en, "the NTP time %s is before %s", shown, bound);
    }
    if (now > ((long long)TG_NTP_FLOOR_S + TG_NTP_SPAN_S) * 1000) {
        show_utc(((long long)TG_NTP_FLOOR_S + TG_NTP_SPAN_S) * 1000, bound, sizeof bound);
        return net_fail(err, en, "the NTP time %s is after %s", shown, bound);
    }
    *now_ms = now;
    return 0;
}

static int same_peer(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_family == b->sin_family && a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

typedef struct {
    int fd;
    struct sockaddr_in peer;
    const char *host;
    uint8_t tx[8];
    long long t1, end;
} ntp_ask_t;

/* One wait for the answer: 1 to wait on, 0 with the time, -1 with the reason. A datagram from anywhere but the
 * address and port asked is ignored; the first one from there decides. */
static int ntp_wait(const ntp_ask_t *q, long long *now_ms, long long *at_ms, char *err, size_t en) {
    const long long left = q->end - sys_ms();
    if (g_stop) return net_fail(err, en, "stopped before %s answered", q->host);
    if (left <= 0) return net_fail(err, en, "no NTP reply from %s within %d s", q->host, TG_NTP_TIMEOUT_MS / 1000);
    struct pollfd p = { .fd = q->fd, .events = POLLIN };
    if (poll(&p, 1, left > 200 ? 200 : (int)left) <= 0) return 1;
    uint8_t resp[128];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t n = recvfrom(q->fd, resp, sizeof resp, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
    const long long t4 = wall_ms();
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 1;
    if (n < 0) return net_fail(err, en, "no NTP reply from %s: %s", q->host, strerror(errno));
    if (!same_peer(&from, &q->peer)) return 1;
    *at_ms = sys_ms();
    return ntp_reply(q->tx, resp, (size_t)n, q->t1, t4, now_ms, err, en);
}

/* The true time and the monotonic ms it was true at. */
static int ntp_query(const char *host, long long *now_ms, long long *at_ms, char *err, size_t en) {
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *ai;
    int gai = getaddrinfo(host, NULL, &hints, &ai);
    if (gai) return net_fail(err, en, "cannot resolve %s: %s", host, gai_strerror(gai));
    ntp_ask_t q = { .fd = -1, .host = host };
    memcpy(&q.peer, ai->ai_addr, sizeof q.peer);
    freeaddrinfo(ai);
    int port = atoi(seam("TG_NET_CLOCK_NTP_PORT", "0"));
    q.peer.sin_port = htons((uint16_t)(port > 0 ? port : TG_NTP_PORT));
    /* the transmit field carries random bytes, not our clock: the reply must echo them (RFC 4330, section 5) */
    int rnd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    int got = rnd >= 0 && read(rnd, q.tx, sizeof q.tx) == (ssize_t)sizeof q.tx;
    if (rnd >= 0) close(rnd);
    if (!got) return net_fail(err, en, "cannot read /dev/urandom for the NTP request");
    uint8_t req[48] = { 4 << 3 | 3 };
    memcpy(req + 40, q.tx, sizeof q.tx);
    q.fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (q.fd < 0 || connect(q.fd, (struct sockaddr *)&q.peer, sizeof q.peer) < 0) {
        int e = errno;
        if (q.fd >= 0) close(q.fd);
        return net_fail(err, en, "cannot reach %s: %s", host, strerror(e));
    }
    q.t1 = wall_ms();
    q.end = sys_ms() + TG_NTP_TIMEOUT_MS;
    int rc = 1;
    if (send(q.fd, req, sizeof req, 0) != (ssize_t)sizeof req) rc = net_fail(err, en, "cannot send to %s: %s", host, strerror(errno));
    while (rc > 0) rc = ntp_wait(&q, now_ms, at_ms, err, en);
    close(q.fd);
    return rc;
}

/* ---- the date call -------------------------------------------------------------------------- */

/* The goggles keep whole hours only (measured with the Clock mod on firmware 01.00.1600). */
static long long whole_hours(long long minutes) { return minutes / 60 * 60; }

static void show_local(long long epoch, long long offset, char *out, size_t n) {
    time_t t = (time_t)(epoch + offset * 60);
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, n, "%04d-%02d-%02d %02d:%02d:%02d GMT%+d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
             tm.tm_min, tm.tm_sec, (int)(offset / 60));
}

/* sys_event_set_date's payload: year (LE16), month, day, hour, minute, second, offset in minutes (LE16), all local. */
int clock_payload(long long epoch, long long offset, uint8_t out[9], char *err, size_t en) {
    if (offset < -TG_DUSS_OFFSET_LIMIT_MINUTES || offset > TG_DUSS_OFFSET_LIMIT_MINUTES)
        return net_fail(err, en, "the UTC offset must be within %d minutes of UTC", TG_DUSS_OFFSET_LIMIT_MINUTES);
    time_t t = (time_t)(epoch + offset * 60);
    struct tm tm;
    if (t < 0 || !gmtime_r(&t, &tm)) return net_fail(err, en, "the time is before 1970 or out of range");
    int year = tm.tm_year + 1900;
    if (year > TG_DUSS_YEAR_MAX) return net_fail(err, en, "the year %d is after %d", year, TG_DUSS_YEAR_MAX);
    out[0] = (uint8_t)year;
    out[1] = (uint8_t)(year >> 8);
    out[2] = (uint8_t)(tm.tm_mon + 1);
    out[3] = (uint8_t)tm.tm_mday;
    out[4] = (uint8_t)tm.tm_hour;
    out[5] = (uint8_t)tm.tm_min;
    out[6] = (uint8_t)tm.tm_sec;
    out[7] = (uint8_t)offset;
    out[8] = (uint8_t)(offset >> 8);
    return 0;
}

/* duss_shell prints "resp_len 1, resp_data:\n<result byte> \nfailed count: 0/1" for a call that was answered. */
int clock_duss_result(const char *text, char *err, size_t en) {
    const char *len = strstr(text, "resp_len"), *data = strstr(text, "resp_data:");
    int n = 0, result = 0;
    if (!strstr(text, "failed count: 0/")) return net_fail(err, en, "the date service call did not complete");
    if (!len || !data || sscanf(len, "resp_len %d", &n) != 1 || n != 1 || sscanf(data, "resp_data: %x", &result) != 1)
        return net_fail(err, en, "the date service gave no readable answer");
    if (result) return net_fail(err, en, "the date service returned result %d", result);
    return 0;
}

#ifdef TG_WIFI_HOST_TEST
/* The host test runs unprivileged: a user namespace of its own gives it the mounts. */
static int map_self(const char *file, const char *line) {
    char p[64];
    snprintf(p, sizeof p, "/proc/self/%s", file);
    int fd = open(p, O_WRONLY | O_CLOEXEC);
    int ok = fd >= 0 && write(fd, line, strlen(line)) == (ssize_t)strlen(line);
    if (fd >= 0) close(fd);
    return ok ? 0 : -1;
}

static int test_namespace(int *skip) {
    const char *how = getenv("TG_NET_CLOCK_ISOLATE");
    *skip = how && !strcmp(how, "skip");
    if (*skip) return 0;
    if (!how || strcmp(how, "userns")) return unshare(CLONE_NEWNS);
    char uid[48], gid[48];
    snprintf(uid, sizeof uid, "0 %d 1\n", (int)getuid());
    snprintf(gid, sizeof gid, "0 %d 1\n", (int)getgid());
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS) < 0) return -1;
    return map_self("setgroups", "deny") || map_self("uid_map", uid) || map_self("gid_map", gid) ? -1 : 0;
}
#endif

/* From here on this process and the duss_shell it starts see a tmpfs of their own at duss_shell's config
 * directory; the mount goes with the namespace when the last of them exits, however it ends. */
static int isolate(char *err, size_t en) {
    const char *dir = seam("TG_NET_CLOCK_DUSS_DIR", TG_DUSS_CONFIG_DIR), *top = seam("TG_NET_CLOCK_MOUNT", TG_DUSS_PRIVATE_MOUNT);
#ifdef TG_WIFI_HOST_TEST
    int skip = 0;
    if (test_namespace(&skip) < 0) return net_fail(err, en, "cannot isolate duss_shell's config (unshare: %s); the clock was not set", strerror(errno));
    if (skip) return 0;
#else
    if (unshare(CLONE_NEWNS) < 0) return net_fail(err, en, "cannot isolate duss_shell's config (unshare: %s); the clock was not set", strerror(errno));
#endif
    if (mount(NULL, top, NULL, MS_REC | MS_PRIVATE, NULL) < 0)
        return net_fail(err, en, "cannot make %s private (%s); the clock was not set", top, strerror(errno));
    if (mount("tmpfs", dir, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, TG_DUSS_TMPFS_OPTIONS) < 0)
        return net_fail(err, en, "cannot mount a private %s (%s); the clock was not set", dir, strerror(errno));
    return 0;
}

/* Waits ms, or less when a stop arrives: -1 then. */
static int pause_ms(long long ms) {
    for (long long end = sys_ms() + ms; !g_stop && sys_ms() < end;) {
        long long left = end - sys_ms();
        sys_nap((int)(left > 50 ? 50 : left));
    }
    return g_stop ? -1 : 0;
}

/* duss_shell's config routes the call to dji_sys through the route host. The payload is the time when msg_send
 * starts: now_ms was right at at_ms (monotonic), and the send waits for a whole second of it, send_lead_ms early for
 * the time msg_send takes to reach dji_sys. *sent is the second that was sent. */
static int send_date(long long now_ms, long long at_ms, long long offset, long long *sent, char *err, size_t en) {
    const char *shell = seam("TG_NET_CLOCK_SHELL", TG_DUSS_SHELL);
    /* the answer comes last, after the DUSS library's start-up lines (a ping printed 2749 bytes on 01.00.1600):
     * the capture keeps the start only */
    static char out[32768];
    char data[32] = "data=0x";
    uint8_t pl[9];
    const char *config[] = { shell, "config", TG_DUSS_CONFIG_ID, TG_DUSS_CONFIG_MID, TG_DUSS_ROUTE_HOST, TG_DUSS_SELF_SERVICE,
                             TG_DUSS_SELF_ROLE, NULL };
    int rc = sys_run_stoppable(config, TG_DUSS_TIMEOUT_MS, out, sizeof out);
    if (rc) return sys_failed("configuring duss_shell", rc, TG_DUSS_TIMEOUT_MS, out, err, en);
    const long long at = now_ms + sys_ms() - at_ms + TG_DUSS_SEND_LEAD_MS, wait = (1000 - at % 1000) % 1000;
    if (pause_ms(wait) < 0) return net_fail(err, en, "stopped; the clock was not set");
    *sent = (at + wait) / 1000;
    if (clock_payload(*sent, offset, pl, err, en) < 0) return -1;
    for (int i = 0; i < 9; i++) snprintf(data + 7 + 2 * i, 3, "%02x", pl[i]);
    const char *send[] = { shell, TG_DUSS_MSG_CONFIG_ID, "msg_send", "host_id=" TG_DUSS_TARGET_HOST, "cmd_set=" TG_DUSS_CMD_SET,
                           "cmd_id=" TG_DUSS_SET_DATE_ID, data, NULL };
    rc = sys_run_stoppable(send, TG_DUSS_TIMEOUT_MS, out, sizeof out);
    /* measured with the Clock mod: dji_sys applied a set whose msg_send was killed by a stop */
    if (rc < 0) {
        char why[ERR_MAX];
        sys_failed("duss_shell msg_send", rc, TG_DUSS_TIMEOUT_MS, out, why, sizeof why);
        return net_fail(err, en, "%s; the clock may have been set", why);
    }
    if (rc && (strstr(out, "host no response") || strstr(out, "Connection refused")))
        return net_fail(err, en, "%s", agent_stopped() ? AGENT_STOPPED : "the goggles' date service did not answer; the clock was not set");
    if (rc) return sys_failed("duss_shell msg_send", rc, TG_DUSS_TIMEOUT_MS, out, err, en);
    return clock_duss_result(out, err, en);
}

/* duss_shell takes its role's lock file and never removes it. Ours goes when it was not there before and nobody
 * holds it (a DJI client of the same role may): unlinked under its lock, by exact name. A leftover is harmless
 * (flock dies with its holder; /tmp is cleared at boot). 0, or 1 when one this call made was left. */
static int drop_flock(const char *path, int had) {
    struct stat a, b;
    if (had) return 0;
    int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return 0;
    int gone = flock(fd, LOCK_EX | LOCK_NB) == 0 && fstat(fd, &a) == 0 && lstat(path, &b) == 0 && a.st_ino == b.st_ino &&
               a.st_dev == b.st_dev && unlink(path) == 0;
    close(fd);
    return !gone;
}

/* DJI applies the date asynchronously: the system clock is polled until it agrees. now_ms was right at at_ms. */
static int verify(long long now_ms, long long at_ms, long long offset, char *err, size_t en) {
    long long now = 0;
    for (int i = 0; i < TG_DUSS_READBACK_TRIES; i++) {
        if (i && pause_ms(TG_DUSS_READBACK_POLL_MS) < 0) break;
        now = wall_ms();
        if (llabs(now - (now_ms + sys_ms() - at_ms)) <= TG_DUSS_TOLERANCE_S * 1000) return 0;
    }
    char shown[48];
    show_local(now / 1000, offset, shown, sizeof shown);
    return net_fail(err, en, "the goggles took the time, but their clock shows %s", shown);
}

/* ---- the command ---------------------------------------------------------------------------- */

static void setting(const char *key, const char *def, char *out, size_t n) {
    char path[NET_PATH_MAX], text[8192];
    net_config_path(path, sizeof path);
    snprintf(out, n, "%s", def);
    if (sys_read(path, text, sizeof text) >= 0) cfg_value(text, key, out, n);
}

int net_clock_auto_on(void) {
    char v[8];
    setting(TG_NETWORK_CLOCK_SYNC_KEY, "0", v, sizeof v);
    return !strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "on");
}

static void plain(char *s) {
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || *s == 0x7f) *s = ' ';
}

static int sync_clock(const char *host, long long *sent, long long *offset, char *err, size_t en) {
    long long now_ms = 0, at_ms = 0;
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    *offset = whole_hours(tm.tm_gmtoff / 60);
    if (!*host) return net_fail(err, en, "the NTP server setting is empty");
    if (agent_stopped()) return net_fail(err, en, "%s", AGENT_STOPPED);
    if (ntp_query(host, &now_ms, &at_ms, err, en) < 0) return -1;
    *sent = now_ms / 1000;
    uint8_t pl[9];
    if (clock_payload(*sent, *offset, pl, err, en) < 0 || isolate(err, en) < 0) return -1;
    const char *flock_path = seam("TG_NET_CLOCK_FLOCK", TG_DUSS_FLOCK);
    struct stat st;
    int had = lstat(flock_path, &st) == 0;
    int rc = send_date(now_ms, at_ms, *offset, sent, err, en);
    if (drop_flock(flock_path, had)) net_log("clock: %s left in place: another duss_shell holds it", flock_path);
    if (rc < 0) return -1;
    return verify(now_ms, at_ms, *offset, err, en);
}

/* A caller that passed --id reads its own answer from clock-<id>, which a later sync cannot overwrite (`clock` is
 * the latest, for the status); the caller removes it. At most clock_keyed of them stay: the oldest go first. */
static void publish_keyed(const char *id, const char *text, size_t n) {
    char dir[NET_PATH_MAX], path[NET_PATH_MAX + 64];
    sys_run_path(dir, sizeof dir, "");
    for (;;) {
        DIR *d = opendir(dir);
        if (!d) return;
        int count = 0;
        char oldest[NAME_MAX + 1] = "";
        struct timespec at = { 0, 0 };
        for (struct dirent *e; (e = readdir(d));) {
            struct stat st;
            if (strncmp(e->d_name, TG_NETWORK_CLOCK_FILE "-", sizeof TG_NETWORK_CLOCK_FILE) || strstr(e->d_name, ".tmp") ||
                fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
                continue;
            count++;
            int older = st.st_mtim.tv_sec < at.tv_sec || (st.st_mtim.tv_sec == at.tv_sec && st.st_mtim.tv_nsec < at.tv_nsec);
            if (!*oldest || older) {
                snprintf(oldest, sizeof oldest, "%s", e->d_name);
                at = st.st_mtim;
            }
        }
        if (count < TG_NETWORK_CLOCK_KEYED) {
            closedir(d);
            break;
        }
        unlinkat(dirfd(d), oldest, 0);
        closedir(d);
    }
    snprintf(path, sizeof path, "%s" TG_NETWORK_CLOCK_FILE "-%s", dir, id);
    sys_publish(path, 0644, text, n, 0);
}

static int id_ok(const char *s) {
    size_t n = strlen(s);
    return n > 0 && n < 48 && strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == n;
}

/* 0 synced, 1 failed, 2 usage. --auto: the holder's run once the link has an address; it only acts while the
 * clock_sync setting is on and the 2.4 GHz agent runs, and never beside another sync. */
int net_clock(int argc, char **argv) {
    char id[48] = "", err[ERR_MAX] = "", host[128], path[NET_PATH_MAX], text[512];
    int autorun = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--auto") && !autorun) autorun = 1;
        else if (!strncmp(argv[i], "--id=", 5) && !*id && id_ok(argv[i] + 5)) snprintf(id, sizeof id, "%s", argv[i] + 5);
        else {
            fprintf(stderr, "usage: network clock [--auto] [--id=ID]\n");
            return 2;
        }
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sys_stop_on(&g_stop);
    if (autorun && !net_clock_auto_on()) return 0;
    if (autorun && agent_stopped()) {
        net_log("clock: not synced on connect: %s", AGENT_STOPPED);
        return 0;
    }
    sys_run_path(path, sizeof path, TG_NETWORK_CLOCK_LOCK);
    int lock = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) {
        net_log("clock: %s", lock < 0 ? strerror(errno) : "a sync is already running");
        fprintf(stderr, "network: a clock sync is already running\n");
        return 1;
    }
    setting(TG_NETWORK_CLOCK_SERVER_KEY, TG_NTP_SERVER_DEFAULT, host, sizeof host);
    plain(host);
    long long sent = 0, offset = 0;
    int ok = sync_clock(host, &sent, &offset, err, sizeof err) == 0;
    char shown[48] = "";
    if (ok) show_local(sent, offset, shown, sizeof shown);
    plain(id);
    plain(err);
    int n = snprintf(text, sizeof text, "id=%s\nok=%d\nepoch=%lld\noffset_minutes=%lld\nserver=%s\nauto=%d\nerror=%s\n", id, ok,
                     ok ? sent : 0, offset, host, autorun, err);
    sys_run_path(path, sizeof path, TG_NETWORK_CLOCK_FILE);
    if (n > 0 && (size_t)n < sizeof text) sys_publish(path, 0644, text, (size_t)n, 0);
    if (n > 0 && (size_t)n < sizeof text && *id) publish_keyed(id, text, (size_t)n);
    if (ok) net_log("clock: synced to %s from %s", shown, host);
    else net_log("clock: cannot sync from %s: %s", host, err);
    net_status_refresh();
    fputs(text, stdout);
    close(lock);
    return !ok;
}

/* The last sync for the Network status: long ("Clock synced 2026-12-20 10:57 GMT-6", or why not) for the reading
 * while the link is down, short ("clock 12-20 10:57") behind the link's own line. 0 when there was none. */
int net_clock_line(char *out, size_t n, int brief) {
    char path[NET_PATH_MAX], text[512], ok[4] = "", epoch[24] = "", offset[12] = "", err[ERR_MAX] = "";
    sys_run_path(path, sizeof path, TG_NETWORK_CLOCK_FILE);
    if (sys_read(path, text, sizeof text) <= 0 || !cfg_value(text, "ok", ok, sizeof ok)) return 0;
    cfg_value(text, "epoch", epoch, sizeof epoch);
    cfg_value(text, "offset_minutes", offset, sizeof offset);
    cfg_value(text, "error", err, sizeof err);
    if (strcmp(ok, "1") && brief) {
        snprintf(out, n, "clock not set");
        return 1;
    }
    if (strcmp(ok, "1")) {
        snprintf(out, n, "Clock not set: %.80s", err);
        return 1;
    }
    char shown[48];
    show_local(atoll(epoch), atoll(offset), shown, sizeof shown);
    /* "YYYY-MM-DD HH:MM:SS GMT-6": drop the seconds; brief drops the year and zone too */
    if (brief) snprintf(out, n, "clock %.5s %.5s", shown + 5, shown + 11);
    else snprintf(out, n, "Clock synced %.16s %s", shown, shown + 20);
    return 1;
}
