// SPDX-License-Identifier: AGPL-3.0-or-later
/* Clock core: date payload, current timezone offset, DUSS sys_event_set_date, and an SNTP query.
 * See README.md for the payload and the duss_shell invocation. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "clock_core.h"

long long clock_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

void clock_set_error(char *err, size_t en, const char *fmt, ...) {
    if (!err || !en) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, en, fmt, ap);
    va_end(ap);
}

static void sanitize_error(char *err, size_t en) {
    if (!err || !en) return;
    for (char *c = err; *c; c++)
        if ((unsigned char)*c < 0x20 || *c == 0x7f) *c = ' ';
}

const char *clock_duss_shell_path(void) {
#ifdef TG_CLOCK_HOST_TEST
    const char *v = getenv("TG_CLOCK_DUSS_SHELL");
    if (v && *v) return v;
#endif
    return TG_DUSS_SHELL;
}

const char *clock_duss_conf_path(void) {
#ifdef TG_CLOCK_HOST_TEST
    const char *v = getenv("TG_CLOCK_DUSS_CONFIG");
    if (v && *v) return v;
#endif
    return TG_DUSS_CONFIG;
}

const char *clock_duss_tmp_path(void) {
#ifdef TG_CLOCK_HOST_TEST
    const char *v = getenv("TG_CLOCK_DUSS_TMP");
    if (v && *v) return v;
#endif
    return TG_DUSS_TMP_DIR;
}

int clock_payload(uint64_t epoch, int offset_minutes, uint8_t out[9], char *err, size_t en) {
    if (!out) return -1;
    if (offset_minutes < -TG_TIME_OFFSET_LIMIT_MINUTES || offset_minutes > TG_TIME_OFFSET_LIMIT_MINUTES) {
        clock_set_error(err, en, "UTC offset must be within %d minutes of UTC", TG_TIME_OFFSET_LIMIT_MINUTES);
        return -1;
    }
    int64_t local = (int64_t)epoch + (int64_t)offset_minutes * 60;
    if (local < 0) {
        clock_set_error(err, en, "time is before 1970");
        return -1;
    }
    time_t t = (time_t)local;
    struct tm tm;
    if (!gmtime_r(&t, &tm)) {
        clock_set_error(err, en, "cannot convert the time");
        return -1;
    }
    int year = tm.tm_year + 1900;
    if (year < TG_TIME_YEAR_MIN || year > TG_TIME_YEAR_MAX) {
        clock_set_error(err, en, "year %d is outside %d to %d", year, TG_TIME_YEAR_MIN, TG_TIME_YEAR_MAX);
        return -1;
    }
    out[0] = (uint8_t)(year & 0xff);
    out[1] = (uint8_t)((year >> 8) & 0xff);
    out[2] = (uint8_t)(tm.tm_mon + 1);
    out[3] = (uint8_t)tm.tm_mday;
    out[4] = (uint8_t)tm.tm_hour;
    out[5] = (uint8_t)tm.tm_min;
    out[6] = (uint8_t)tm.tm_sec;
    uint16_t off = (uint16_t)(int16_t)offset_minutes;
    out[7] = (uint8_t)(off & 0xff);
    out[8] = (uint8_t)((off >> 8) & 0xff);
    return 0;
}

static void format_time_at(uint64_t epoch, int offset_minutes, char *out, size_t n) {
    int64_t local = (int64_t)epoch + (int64_t)offset_minutes * 60;
    time_t t = local < 0 ? 0 : (time_t)local;
    struct tm tm;
    if (!gmtime_r(&t, &tm)) {
        snprintf(out, n, "?");
        return;
    }
    snprintf(out, n, "%04d-%02d-%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
}

void clock_local_time(uint64_t epoch, int offset_minutes, char *out, size_t n) {
    format_time_at(epoch, offset_minutes, out, n);
}

void clock_utc_time(uint64_t epoch, char *out, size_t n) {
    format_time_at(epoch, 0, out, n);
}

void clock_offset_label(int offset_minutes, char *out, size_t n) {
    int sign = offset_minutes < 0 ? -1 : 1;
    int abs = offset_minutes * sign;
    int h = abs / 60, m = abs % 60;
    if (m) snprintf(out, n, "GMT%c%d:%02d", sign < 0 ? '-' : '+', h, m);
    else snprintf(out, n, "GMT%c%d", sign < 0 ? '-' : '+', h);
}

int clock_current_offset(int *minutes, char *err, size_t en) {
    time_t now = time(NULL);
    struct tm tm;
    if (!localtime_r(&now, &tm)) {
        clock_set_error(err, en, "cannot read the timezone");
        return -1;
    }
    int m = (int)(tm.tm_gmtoff / 60);
    if (m < -TG_TIME_OFFSET_LIMIT_MINUTES || m > TG_TIME_OFFSET_LIMIT_MINUTES) {
        clock_set_error(err, en, "timezone offset %d minutes is out of range", m);
        return -1;
    }
    *minutes = m;
    return 0;
}

/* Spawn argv, capture stdout and stderr together, wait at most timeout_ms. Returns the exit status,
 * or -1 with err set for a timeout, signal, or failed spawn. */
static int run_capture(char *const argv[], char *out, size_t outn, int timeout_ms, char *err, size_t en) {
    if (outn) out[0] = 0;
    int fds[2];
    if (pipe(fds) < 0) {
        clock_set_error(err, en, "pipe: %s", strerror(errno));
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        clock_set_error(err, en, "fork: %s", strerror(errno));
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0 || dup2(fds[1], STDERR_FILENO) < 0) _exit(127);
        if (fds[1] != STDOUT_FILENO && fds[1] != STDERR_FILENO) close(fds[1]);
        execv(argv[0], argv);
        dprintf(STDERR_FILENO, "%s: %s", argv[0], strerror(errno));
        _exit(127);
    }
    close(fds[1]);
    size_t used = 0;
    int open_pipe = 1, exited = 0, status = -1, spawned = 1;
    long long deadline = clock_mono_ms() + timeout_ms;
    while ((!exited || open_pipe) && clock_mono_ms() < deadline) {
        if (open_pipe) {
            struct pollfd p = { .fd = fds[0], .events = POLLIN | POLLHUP };
            int pr;
            do pr = poll(&p, 1, 40); while (pr < 0 && errno == EINTR);
            if (pr > 0) {
                char buf[512];
                ssize_t n = read(fds[0], buf, sizeof buf);
                if (n > 0) {
                    if (used + 1 < outn) {
                        size_t take = (size_t)n;
                        if (take > outn - 1 - used) take = outn - 1 - used;
                        memcpy(out + used, buf, take);
                        used += take;
                        out[used] = 0;
                    }
                } else if (n == 0) {
                    close(fds[0]);
                    open_pipe = 0;
                } else if (errno != EINTR && errno != EAGAIN) {
                    close(fds[0]);
                    open_pipe = 0;
                }
            }
        }
        if (!exited) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) exited = 1;
            else if (w < 0 && errno != EINTR) {
                exited = 1;
                spawned = 0;
                status = -1;
            }
        }
        if (!open_pipe && !exited) usleep(5000);
    }
    if (!exited) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        if (open_pipe) close(fds[0]);
        clock_set_error(err, en, "%s timed out after %d ms", argv[0], timeout_ms);
        return -1;
    }
    if (open_pipe) close(fds[0]);
    if (outn) out[used] = 0;
    if (!spawned) {
        clock_set_error(err, en, "%s could not be run", argv[0]);
        return -1;
    }
    if (!WIFEXITED(status)) {
        clock_set_error(err, en, "%s was ended by signal %d", argv[0], WIFSIGNALED(status) ? WTERMSIG(status) : 0);
        return -1;
    }
    int rc = WEXITSTATUS(status);
    if (rc != 0) {
        size_t ol = outn ? strcspn(out, "\r\n") : 0;
        if (ol) clock_set_error(err, en, "%s exited with status %d: %.*s", argv[0], rc, (int)ol, out);
        else clock_set_error(err, en, "%s exited with status %d", argv[0], rc);
    }
    return rc;
}

static int read_file_bounded(const char *path, char *buf, size_t cap, size_t *len, mode_t *mode, int *exists) {
    *exists = 0;
    *len = 0;
    struct stat st;
    if (lstat(path, &st) < 0) {
        if (errno == ENOENT) return 0;
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        errno = EINVAL;
        return -1;
    }
    if ((size_t)st.st_size > cap) {
        errno = EFBIG;
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    size_t used = 0;
    while (used < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + used, (size_t)st.st_size - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    *len = used;
    *mode = st.st_mode & 0777;
    *exists = 1;
    return 0;
}

static int write_file_raw(const char *path, const char *buf, size_t len, mode_t mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return -1;
    size_t used = 0;
    while (used < len) {
        ssize_t n = write(fd, buf + used, len - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); return -1; }
        used += (size_t)n;
    }
    int rc = close(fd);
    if (rc == 0) chmod(path, mode);
    return rc;
}

static void cleanup_flocks(time_t since) {
    const char *dir = clock_duss_tmp_path();
    DIR *d = opendir(dir);
    if (!d) return;
    const char *prefix = TG_DUSS_FLOCK_PREFIX, *suffix = TG_DUSS_FLOCK_SUFFIX;
    size_t pl = strlen(prefix), sl = strlen(suffix);
    for (struct dirent *e; (e = readdir(d));) {
        size_t nl = strlen(e->d_name);
        if (nl < pl + sl || strncmp(e->d_name, prefix, pl) || strcmp(e->d_name + nl - sl, suffix)) continue;
        char p[CLOCK_PATH_MAX];
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        struct stat st;
        if (stat(p, &st) == 0 && st.st_mtime >= since) unlink(p);
    }
    closedir(d);
}

int clock_duss_parse_output(const char *text, char *err, size_t en) {
    if (!text) text = "";
    if (!strstr(text, "failed count: 0/")) {
        const char *p = strstr(text, "-1007");
        if (p) clock_set_error(err, en, "the DUSS call could not be routed (-1007)");
        else clock_set_error(err, en, "the DUSS call did not complete");
        return -1;
    }
    const char *rl = strstr(text, "resp_len");
    if (!rl) {
        clock_set_error(err, en, "the DUSS call returned no response length");
        return -1;
    }
    const char *r = rl + strlen("resp_len");
    while (*r == ' ' || *r == '\t') r++;
    if (*r == ':' || *r == '=') r++;
    while (*r == ' ' || *r == '\t') r++;
    if (!isdigit((unsigned char)*r)) {
        clock_set_error(err, en, "the DUSS call returned an unreadable response length");
        return -1;
    }
    long resp_len = 0;
    while (isdigit((unsigned char)*r)) {
        if (resp_len < 100000) resp_len = resp_len * 10 + (*r - '0');
        r++;
    }
    if (resp_len != 1) {
        clock_set_error(err, en, "sys_event_set_date returned %ld bytes, expected 1", resp_len);
        return -1;
    }
    const char *rd = strstr(text, "resp_data:");
    if (!rd) {
        clock_set_error(err, en, "the DUSS call returned no response");
        return -1;
    }
    const char *p = rd + strlen("resp_data:");
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    int hi = -1, lo = -1;
    if (*p >= '0' && *p <= '9') hi = *p - '0';
    else if (*p >= 'a' && *p <= 'f') hi = *p - 'a' + 10;
    else if (*p >= 'A' && *p <= 'F') hi = *p - 'A' + 10;
    if (p[0] && p[1]) {
        char c = p[1];
        if (c >= '0' && c <= '9') lo = c - '0';
        else if (c >= 'a' && c <= 'f') lo = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') lo = c - 'A' + 10;
    }
    if (hi < 0 || lo < 0) {
        clock_set_error(err, en, "the DUSS call returned an unreadable response");
        return -1;
    }
    int result = hi * 16 + lo;
    if (result != 0) {
        clock_set_error(err, en, "sys_event_set_date returned result %d", result);
        return -1;
    }
    return 0;
}

int clock_duss_set_date(const uint8_t payload[9], char *err, size_t en) {
    if (err && en) err[0] = 0;
    if (!payload) {
        clock_set_error(err, en, "no date payload");
        return -1;
    }
    const char *shell = clock_duss_shell_path();
    const char *conf = clock_duss_conf_path();
    char saved[TG_DUSS_CONFIG_MAX_BYTES];
    size_t saved_len = 0;
    mode_t saved_mode = 0644;
    int had_conf = 0;
    int timeout = TG_DUSS_TIMEOUT_MS;
    if (read_file_bounded(conf, saved, sizeof saved, &saved_len, &saved_mode, &had_conf) < 0) {
        clock_set_error(err, en, "cannot read %s: %s", conf, strerror(errno));
        return -1;
    }

    time_t since = time(NULL);
    char out[8192], run_err[CLOCK_ERR_MAX] = "";
    int rc = -1;

    const char *config_argv[] = {
        shell, "config", TG_DUSS_CONFIG_ID, TG_DUSS_CONFIG_MID, TG_DUSS_TARGET_HOST,
        TG_DUSS_SELF_SERVICE, TG_DUSS_SELF_ROLE, NULL
    };
    int cfg_rc = run_capture((char *const *)config_argv, out, sizeof out, timeout, run_err, sizeof run_err);
    if (cfg_rc != 0) {
        if (!run_err[0]) clock_set_error(run_err, sizeof run_err, "duss_shell config failed");
        clock_set_error(err, en, "cannot configure duss_shell: %s", run_err);
        goto done;
    }

    char data[32], host_arg[64], set_arg[48], id_arg[48];
    snprintf(data, sizeof data, "data=0x");
    size_t at = strlen(data);
    for (int i = 0; i < 9; i++) {
        snprintf(data + at, sizeof data - at, "%02x", payload[i]);
        at += 2;
    }
    snprintf(host_arg, sizeof host_arg, "host_id=%s", TG_DUSS_REMOTE_HOST);
    snprintf(set_arg, sizeof set_arg, "cmd_set=%s", TG_DUSS_CMD_SET);
    snprintf(id_arg, sizeof id_arg, "cmd_id=%s", TG_DUSS_SET_DATE_ID);
    const char *send_argv[] = {
        shell, TG_DUSS_MSG_CONFIG_ID, "msg_send", host_arg, set_arg, id_arg, data, NULL
    };
    out[0] = 0;
    run_err[0] = 0;
    int send_rc = run_capture((char *const *)send_argv, out, sizeof out, timeout, run_err, sizeof run_err);
    if (send_rc != 0) {
        if (!run_err[0]) clock_set_error(run_err, sizeof run_err, "duss_shell msg_send failed");
        clock_set_error(err, en, "duss_shell msg_send failed: %s", run_err);
        goto done;
    }
    if (clock_duss_parse_output(out, err, en) != 0) goto done;
    rc = 0;

done:
    if (had_conf) {
        if (write_file_raw(conf, saved, saved_len, saved_mode) < 0 && rc == 0) {
            clock_set_error(err, en, "the clock was set but %s could not be restored: %s", conf, strerror(errno));
            rc = -1;
        }
    } else {
        unlink(conf);
    }
    cleanup_flocks(since);
    if (err) sanitize_error(err, en);
    return rc;
}

/* ---- NTP ------------------------------------------------------------------------------------ */

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int parse_server(const char *server, char *host, size_t hn, int *port, char *err, size_t en) {
    if (!server || !*server) {
        clock_set_error(err, en, "the NTP server is empty");
        return -1;
    }
    if (strlen(server) >= hn) {
        clock_set_error(err, en, "the NTP server name is too long");
        return -1;
    }
    for (const unsigned char *p = (const unsigned char *)server; *p; p++)
        if (*p <= 0x20 || *p == 0x7f || *p == '=') {
            clock_set_error(err, en, "the NTP server contains a space or control character");
            return -1;
        }
    const char *colon = strchr(server, ':');
    if (colon && strchr(colon + 1, ':')) {
        clock_set_error(err, en, "the NTP server must be HOST or HOST:PORT (IPv6 is not supported)");
        return -1;
    }
    size_t hl = colon ? (size_t)(colon - server) : strlen(server);
    if (!hl || hl >= hn) {
        clock_set_error(err, en, "the NTP server has no host");
        return -1;
    }
    memcpy(host, server, hl);
    host[hl] = 0;
    int p = TG_NTP_PORT;
    if (colon) {
        const char *ps = colon + 1;
        if (!*ps) {
            clock_set_error(err, en, "the NTP port is missing");
            return -1;
        }
        char *end = NULL;
        long v = strtol(ps, &end, 10);
        if (!end || *end || v < 1 || v > 65535) {
            clock_set_error(err, en, "the NTP port must be 1 to 65535");
            return -1;
        }
        p = (int)v;
    }
    *port = p;
    return 0;
}

int clock_ntp_query(const char *server, uint64_t *epoch_out, long *rtt_ms, int *stratum_out, char *err, size_t en) {
    char host[256];
    int port = TG_NTP_PORT;
    if (parse_server(server, host, sizeof host, &port, err, en) != 0) return -1;

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        char port_text[16];
        snprintf(port_text, sizeof port_text, "%d", port);
        int gai = getaddrinfo(host, port_text, &hints, &res);
        if (gai != 0 || !res) {
            const char *why = gai_strerror(gai);
            clock_set_error(err, en, "cannot resolve \"%s\": %s", host, why ? why : "no address");
            return -1;
        }
        memcpy(&sa, res->ai_addr, sizeof sa);
        freeaddrinfo(res);
    }

    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        clock_set_error(err, en, "socket: %s", strerror(errno));
        return -1;
    }
    uint8_t req[48];
    memset(req, 0, sizeof req);
    req[0] = (0u << 6) | (3u << 3) | 3u;    /* LI 0, version 3, client mode */
    uint64_t now = (uint64_t)time(NULL);
    uint32_t req_sec = (uint32_t)(now + TG_NTP_UNIX_OFFSET);
    put_be32(req + 40, req_sec);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    ssize_t sent = sendto(fd, req, sizeof req, 0, (struct sockaddr *)&sa, sizeof sa);
    if (sent != (ssize_t)sizeof req) {
        clock_set_error(err, en, "sendto %s:%d: %s", host, port, sent < 0 ? strerror(errno) : "short write");
        close(fd);
        return -1;
    }

    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    int pr;
    long long deadline = clock_mono_ms() + TG_NTP_TIMEOUT_MS;
    do {
        int left = (int)(deadline - clock_mono_ms());
        if (left < 0) left = 0;
        pr = poll(&pfd, 1, left);
    } while (pr < 0 && errno == EINTR);
    if (pr <= 0) {
        clock_set_error(err, en, "no NTP reply from %s:%d within %d ms", host, port, TG_NTP_TIMEOUT_MS);
        close(fd);
        return -1;
    }
    uint8_t resp[256];
    ssize_t n = recv(fd, resp, sizeof resp, 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (n < 0) {
        clock_set_error(err, en, "recv from %s:%d: %s", host, port, strerror(errno));
        close(fd);
        return -1;
    }
    close(fd);
    if (n < 48) {
        clock_set_error(err, en, "short NTP reply (%zd bytes) from %s:%d", n, host, port);
        return -1;
    }
    int li = resp[0] >> 6, vn = (resp[0] >> 3) & 7, mode = resp[0] & 7;
    if (mode != 4) {
        clock_set_error(err, en, "not an NTP server reply (mode %d) from %s:%d", mode, host, port);
        return -1;
    }
    if (vn < 3 || vn > 4) {
        clock_set_error(err, en, "unsupported NTP version %d from %s:%d", vn, host, port);
        return -1;
    }
    if (li == 3) {
        clock_set_error(err, en, "the NTP server %s:%d is not synchronised", host, port);
        return -1;
    }
    int stratum = resp[1];
    if (stratum < 1 || stratum > TG_NTP_STRATUM_MAX) {
        clock_set_error(err, en, "the NTP server %s:%d has unusable stratum %d", host, port, stratum);
        return -1;
    }
    if (memcmp(resp + 24, req + 40, 8) != 0) {
        clock_set_error(err, en, "the NTP reply from %s:%d does not match the request", host, port);
        return -1;
    }
    uint32_t sec = get_be32(resp + 40), frac = get_be32(resp + 44);
    if (!sec) {
        clock_set_error(err, en, "the NTP reply from %s:%d has no timestamp", host, port);
        return -1;
    }
    int64_t unix_sec = (int64_t)sec - (int64_t)TG_NTP_UNIX_OFFSET;
    uint64_t epoch = 0;
    /* The 32-bit NTP seconds field wraps in 2036; the contract accepts dates through 2099. */
    for (int era = 0; era < 2 && !epoch; era++) {
        int64_t candidate = unix_sec + (int64_t)era * 4294967296LL;
        uint8_t probe[9];
        if (candidate > 0 && clock_payload((uint64_t)candidate, 0, probe, NULL, 0) == 0)
            epoch = (uint64_t)candidate;
    }
    if (!epoch) {
        clock_set_error(err, en, "the NTP reply from %s:%d is outside the supported time range", host, port);
        return -1;
    }
    long long rtt_us = (long long)(t1.tv_sec - t0.tv_sec) * 1000000LL + (long long)(t1.tv_nsec - t0.tv_nsec) / 1000LL;
    if (rtt_us < 0) rtt_us = 0;
    uint64_t frac_us = ((uint64_t)frac * 1000000ULL) >> 32;
    uint64_t total_us = epoch * 1000000ULL + frac_us + (uint64_t)(rtt_us / 2);
    epoch = (total_us + 500000ULL) / 1000000ULL;
    if (epoch_out) *epoch_out = epoch;
    if (rtt_ms) *rtt_ms = (long)(rtt_us / 1000);
    if (stratum_out) *stratum_out = stratum;
    return 0;
}
