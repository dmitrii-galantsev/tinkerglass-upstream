// SPDX-License-Identifier: AGPL-3.0-or-later
/* The clock mod's program: status, set (manual epoch + UTC offset) and ntp, reporting key=value
 * lines and writing run/clock/result and run/clock/home. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "clock_core.h"
#include "tg_status.h"

typedef struct {
    char id[80];
    char action[24];
    int ok;
    char error[CLOCK_ERR_MAX];
    int has_epoch;
    uint64_t epoch;
    int has_offset;
    int offset_minutes;
    int has_prev;
    uint64_t prev_epoch;
    int has_source;
    char source[24];
    int has_server;
    char server[256];
    int has_rtt;
    long rtt_ms;
    int has_stratum;
    int stratum;
    int has_ntp_server;
    char ntp_server[256];
} report_t;

static const char *run_dir(void) {
    const char *v = getenv("TG_RUN_DIR");
    return v && *v ? v : NULL;
}

static const char *config_path(void) {
    static char path[CLOCK_PATH_MAX];
    const char *v = getenv("TG_CONFIG_FILE");
    if (v && *v) return v;
    snprintf(path, sizeof path, "%s/%s.conf", TG_PATH_CONFIG, TG_CLOCK_ID);
    return path;
}

static int join_path(char *out, size_t n, const char *dir, const char *name) {
    return snprintf(out, n, "%s/%s", dir, name) < (int)n ? 0 : -1;
}

static void sanitize_copy(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    size_t at = 0;
    if (src) {
        for (const unsigned char *p = (const unsigned char *)src; *p && at + 1 < cap; p++) {
            unsigned char c = *p;
            dst[at++] = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
        }
    }
    dst[at] = 0;
}

static size_t append_field(char *buf, size_t cap, size_t at, const char *key, const char *value) {
    if (!buf || at >= cap) return at;
    char clean[320];
    sanitize_copy(clean, sizeof clean, value);
    int n = snprintf(buf + at, cap - at, "%s=%s\n", key, clean);
    if (n < 0) return at;
    return (size_t)n >= cap - at ? cap : at + (size_t)n;
}

static size_t append_num(char *buf, size_t cap, size_t at, const char *key, const char *fmt, long long value) {
    char val[48];
    snprintf(val, sizeof val, fmt, value);
    return append_field(buf, cap, at, key, val);
}

static size_t report_text(const report_t *r, char *buf, size_t cap) {
    size_t at = 0;
    if (r->id[0]) at = append_field(buf, cap, at, "id", r->id);
    at = append_field(buf, cap, at, "state", "done");
    if (r->action[0]) at = append_field(buf, cap, at, "action", r->action);
    at = append_field(buf, cap, at, "ok", r->ok ? "1" : "0");
    if (!r->ok && r->error[0]) at = append_field(buf, cap, at, "error", r->error);
    if (r->has_epoch) {
        at = append_num(buf, cap, at, "epoch", "%lld", (long long)r->epoch);
        if (r->has_offset) {
            char local[32], utc[32];
            clock_local_time(r->epoch, r->offset_minutes, local, sizeof local);
            clock_utc_time(r->epoch, utc, sizeof utc);
            at = append_field(buf, cap, at, "local", local);
            at = append_field(buf, cap, at, "utc", utc);
        }
    }
    if (r->has_offset) at = append_num(buf, cap, at, "offset_minutes", "%lld", (long long)r->offset_minutes);
    if (r->has_prev) at = append_num(buf, cap, at, "previous_epoch", "%lld", (long long)r->prev_epoch);
    if (r->has_source) at = append_field(buf, cap, at, "source", r->source);
    if (r->has_server) at = append_field(buf, cap, at, "server", r->server);
    if (r->has_rtt) at = append_num(buf, cap, at, "rtt_ms", "%lld", (long long)r->rtt_ms);
    if (r->has_stratum) at = append_num(buf, cap, at, "stratum", "%lld", (long long)r->stratum);
    if (r->has_ntp_server) at = append_field(buf, cap, at, "ntp_server", r->ntp_server);
    return at;
}

static void report_emit(report_t *r) {
    char text[2048];
    size_t n = report_text(r, text, sizeof text);
    if (n >= sizeof text) n = sizeof text - 1;
    text[n] = 0;
    fputs(text, stdout);
    fflush(stdout);
    const char *dir = run_dir();
    if (!dir) return;
    char path[CLOCK_PATH_MAX];
    if (join_path(path, sizeof path, dir, TG_CLOCK_RESULT_FILE) == 0) tg_status_store(path, text);
}

static void home_update(int ok, const char *source, uint64_t epoch, int offset_minutes, const char *err) {
    const char *dir = run_dir();
    if (!dir) return;
    char path[CLOCK_PATH_MAX];
    if (join_path(path, sizeof path, dir, TG_CLOCK_HOME_FILE) != 0) return;
    char text[512];
    if (ok) {
        char local[32], label[16];
        clock_local_time(epoch, offset_minutes, local, sizeof local);
        clock_offset_label(offset_minutes, label, sizeof label);
        const char *value = source && !strcmp(source, "ntp") ? "NTP synced" : "Clock set";
        snprintf(text, sizeof text, "tone=green\nvalue=%s\ndetail=%s %s\nshort=Synced\n", value, local, label);
    } else {
        char detail[TG_STATUS_TEXT];
        sanitize_copy(detail, sizeof detail, err && *err ? err : "failed");
        snprintf(text, sizeof text, "tone=red\nvalue=Failed\ndetail=%s\nshort=Error\n", detail);
    }
    tg_status_store(path, text);
}

static void mark_ready(void) {
    const char *dir = run_dir();
    if (!dir) return;
    char path[CLOCK_PATH_MAX], pid[32];
    if (join_path(path, sizeof path, dir, TG_FILE_APP_READY) != 0) return;
    snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    tg_status_store(path, pid);
}

static int acquire_lock(void) {
    const char *dir = run_dir();
    if (!dir) return -1;
    char path[CLOCK_PATH_MAX];
    if (join_path(path, sizeof path, dir, TG_CLOCK_LOCK_FILE) != 0) return -1;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_EX) < 0 && errno == EINTR) {}
    return fd;
}

static int read_config_ntp(char *out, size_t n, char *err, size_t en) {
    snprintf(out, n, "%s", TG_NTP_SERVER_DEFAULT);
    const char *path = config_path();
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT) return 0;
        clock_set_error(err, en, "cannot read %s: %s", path, strerror(errno));
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        clock_set_error(err, en, "cannot read %s: not a regular file", path);
        return -1;
    }
    char buf[8192];
    size_t used = 0;
    int over = 0;
    for (;;) {
        if (used >= sizeof buf) { over = 1; break; }
        ssize_t r = read(fd, buf + used, sizeof buf - used);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) {
            int e = errno;
            close(fd);
            clock_set_error(err, en, "cannot read %s: %s", path, strerror(e));
            return -1;
        }
        if (r == 0) break;
        used += (size_t)r;
    }
    close(fd);
    if (over || memchr(buf, 0, used)) {
        clock_set_error(err, en, "cannot read %s: invalid settings file", path);
        return -1;
    }
    buf[used] = 0;
    const char *key = "ntp_server";
    size_t kl = strlen(key);
    for (const char *l = buf; l && *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') {
            const char *v = l + kl + 1;
            size_t vn = strcspn(v, "\r\n");
            if (vn >= n) {
                clock_set_error(err, en, "ntp_server is too long");
                return -1;
            }
            memcpy(out, v, vn);
            out[vn] = 0;
            return 0;
        }
        const char *nl = strchr(l, '\n');
        l = nl ? nl + 1 : NULL;
    }
    return 0;
}

static int parse_u64(const char *s, uint64_t *out) {
    if (!s || !*s) return -1;
    for (const char *p = s; *p; p++)
        if (!isdigit((unsigned char)*p)) return -1;
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno == ERANGE || !end || *end) return -1;
    *out = (uint64_t)v;
    return 0;
}

static int parse_i32(const char *s, int *out) {
    if (!s || !*s) return -1;
    const char *p = s;
    if (*p == '-' || *p == '+') p++;
    if (!*p) return -1;
    for (; *p; p++)
        if (!isdigit((unsigned char)*p)) return -1;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno == ERANGE || !end || *end) return -1;
    if (v < -1000000 || v > 1000000) return -1;
    *out = (int)v;
    return 0;
}

static int valid_id(const char *s) {
    size_t n = strlen(s);
    if (n < 1 || n > 64) return 0;
    for (const char *p = s; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '_' || *p == '-')) return 0;
    return 1;
}

static int fail_usage(report_t *r, const char *msg) {
    r->ok = 0;
    sanitize_copy(r->error, sizeof r->error, msg);
    return CLOCK_EXIT_USAGE;
}

static int fail_run(report_t *r, const char *msg, int do_home) {
    r->ok = 0;
    sanitize_copy(r->error, sizeof r->error, msg);
    if (do_home) home_update(0, NULL, 0, 0, r->error);
    return CLOCK_EXIT_FAIL;
}

/* `--name=value`, returns 1 when arg matches and value is set (possibly empty), 0 otherwise. */
static int flag_value(const char *arg, const char *name, const char **value) {
    size_t n = strlen(name);
    if (strncmp(arg, name, n) || arg[n] != '=') return 0;
    *value = arg + n + 1;
    return 1;
}

int main(int argc, char **argv) {
    report_t rep;
    memset(&rep, 0, sizeof rep);
    mark_ready();

    const char *action = argc >= 2 ? argv[1] : "";
    snprintf(rep.action, sizeof rep.action, "%s", action);
    int lock_fd = -1;
    int rc = CLOCK_EXIT_OK;
    char err[CLOCK_ERR_MAX] = "";
    if (strcmp(action, "status") && strcmp(action, "set") && strcmp(action, "ntp")) {
        rep.action[0] = 0;
        rc = fail_usage(&rep, "usage: clock status | set --epoch=SECONDS [--offset=MINUTES] | ntp [--server=HOST[:PORT]] [--offset=MINUTES] [--id=ID]");
        goto out;
    }

    /* Pull the optional request id first so an error answer carries it. */
    for (int i = 2; i < argc; i++) {
        const char *v;
        if (flag_value(argv[i], "--id", &v)) {
            if (!valid_id(v)) {
                rc = fail_usage(&rep, "--id must be 1 to 64 letters, digits, dots, underscores or hyphens");
                goto out;
            }
            snprintf(rep.id, sizeof rep.id, "%s", v);
        }
    }

    lock_fd = acquire_lock();

    if (!strcmp(action, "status")) {
        for (int i = 2; i < argc; i++) {
            const char *v;
            if (flag_value(argv[i], "--id", &v)) continue;
            rc = fail_usage(&rep, "status takes only --id=ID");
            goto out;
        }
        time_t now = time(NULL);
        if (now <= 0) { rc = fail_run(&rep, "cannot read the system clock", 0); goto out; }
        int offset = 0;
        if (clock_current_offset(&offset, err, sizeof err) != 0) { rc = fail_run(&rep, err, 0); goto out; }
        char server[256];
        if (read_config_ntp(server, sizeof server, err, sizeof err) != 0) { rc = fail_run(&rep, err, 0); goto out; }
        rep.ok = 1;
        rep.has_epoch = 1;
        rep.epoch = (uint64_t)now;
        rep.has_offset = 1;
        rep.offset_minutes = offset;
        rep.has_ntp_server = 1;
        snprintf(rep.ntp_server, sizeof rep.ntp_server, "%s", server);
    } else if (!strcmp(action, "set")) {
        int have_epoch = 0, have_offset = 0;
        uint64_t epoch = 0;
        int offset = 0;
        for (int i = 2; i < argc; i++) {
            const char *v;
            if (flag_value(argv[i], "--id", &v)) continue;
            if (flag_value(argv[i], "--epoch", &v)) {
                if (have_epoch++) { rc = fail_usage(&rep, "give --epoch once"); goto out; }
                if (parse_u64(v, &epoch) != 0) { rc = fail_usage(&rep, "--epoch must be non-negative seconds"); goto out; }
            } else if (flag_value(argv[i], "--offset", &v)) {
                if (have_offset++) { rc = fail_usage(&rep, "give --offset once"); goto out; }
                if (parse_i32(v, &offset) != 0) { rc = fail_usage(&rep, "--offset must be minutes east of UTC"); goto out; }
            } else {
                char msg[160];
                snprintf(msg, sizeof msg, "unknown set option %s", argv[i]);
                rc = fail_usage(&rep, msg);
                goto out;
            }
        }
        if (!have_epoch) { rc = fail_usage(&rep, "set needs --epoch=SECONDS (use tg clock set for local or UTC times)"); goto out; }
        if (!have_offset) {
            if (clock_current_offset(&offset, err, sizeof err) != 0) { rc = fail_run(&rep, err, 1); goto out; }
        }
        uint8_t payload[9];
        if (clock_payload(epoch, offset, payload, err, sizeof err) != 0) { rc = fail_run(&rep, err, 1); goto out; }
        uint64_t prev = (uint64_t)time(NULL);
        if (clock_duss_set_date(payload, err, sizeof err) != 0) { rc = fail_run(&rep, err, 1); goto out; }
        rep.ok = 1;
        rep.has_epoch = 1;
        rep.epoch = epoch;
        rep.has_offset = 1;
        rep.offset_minutes = offset;
        rep.has_prev = 1;
        rep.prev_epoch = prev;
        rep.has_source = 1;
        snprintf(rep.source, sizeof rep.source, "manual");
        home_update(1, "manual", epoch, offset, NULL);
    } else { /* ntp */
        const char *server_arg = NULL;
        int have_offset = 0, offset = 0;
        for (int i = 2; i < argc; i++) {
            const char *v;
            if (flag_value(argv[i], "--id", &v)) continue;
            if (flag_value(argv[i], "--server", &v)) {
                if (server_arg) { rc = fail_usage(&rep, "give --server once"); goto out; }
                server_arg = v;
            } else if (flag_value(argv[i], "--offset", &v)) {
                if (have_offset++) { rc = fail_usage(&rep, "give --offset once"); goto out; }
                if (parse_i32(v, &offset) != 0) { rc = fail_usage(&rep, "--offset must be minutes east of UTC"); goto out; }
            } else {
                char msg[160];
                snprintf(msg, sizeof msg, "unknown ntp option %s", argv[i]);
                rc = fail_usage(&rep, msg);
                goto out;
            }
        }
        char server[256];
        if (server_arg) {
            if (!*server_arg) { rc = fail_usage(&rep, "--server needs a hostname or address"); goto out; }
            if (strlen(server_arg) >= sizeof server) { rc = fail_usage(&rep, "--server is too long"); goto out; }
            snprintf(server, sizeof server, "%s", server_arg);
        } else if (read_config_ntp(server, sizeof server, err, sizeof err) != 0) {
            rc = fail_run(&rep, err, 1);
            goto out;
        }
        rep.has_server = 1;
        snprintf(rep.server, sizeof rep.server, "%s", server);
        if (!*server) { rc = fail_run(&rep, "the NTP server is empty: set it in the panel or tg config clock ntp_server=HOST", 1); goto out; }
        if (!have_offset) {
            if (clock_current_offset(&offset, err, sizeof err) != 0) { rc = fail_run(&rep, err, 1); goto out; }
        }
        uint64_t prev = (uint64_t)time(NULL);
        uint64_t epoch = 0;
        long rtt_ms = 0;
        int stratum = 0;
        if (clock_ntp_query(server, &epoch, &rtt_ms, &stratum, err, sizeof err) != 0) { rc = fail_run(&rep, err, 1); goto out; }
        uint8_t payload[9];
        if (clock_payload(epoch, offset, payload, err, sizeof err) != 0) { rc = fail_run(&rep, err, 1); goto out; }
        if (clock_duss_set_date(payload, err, sizeof err) != 0) { rc = fail_run(&rep, err, 1); goto out; }
        rep.ok = 1;
        rep.has_epoch = 1;
        rep.epoch = epoch;
        rep.has_offset = 1;
        rep.offset_minutes = offset;
        rep.has_prev = 1;
        rep.prev_epoch = prev;
        rep.has_source = 1;
        snprintf(rep.source, sizeof rep.source, "ntp");
        rep.has_rtt = 1;
        rep.rtt_ms = rtt_ms;
        rep.has_stratum = 1;
        rep.stratum = stratum;
        home_update(1, "ntp", epoch, offset, NULL);
    }

out:
    report_emit(&rep);
    /* A launch request waits for ready_pid to name a running process; keep this one alive long
     * enough for core.link to see it, even for a status answer that took milliseconds. The run
     * lock stays held until exit so a waiting run cannot overwrite the result while a panel reads it. */
    if (run_dir()) usleep(TG_CLOCK_READY_HOLD_MS * 1000);
    if (lock_fd >= 0) close(lock_fd);
    return rc;
}
