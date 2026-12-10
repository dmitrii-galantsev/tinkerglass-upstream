// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * http.c — one request per connection, read-only, on the link's address (see http.h).
 *
 * The plan's endpoint table is the specification (HANDOFF-20261209.md, "Screen Cast for many
 * viewers", section 2): GET / (the viewer page), GET /api/cast, GET /api/ping?t=, GET
 * /cast/stream?nonce= (wire records), GET /cast/live.h264 (raw Annex B), 404 for anything else,
 * 405 for anything but GET, 421 for a Host that is not the link's address.
 *
 * First pass: the listener comes from bridge_listen, which does not report the bound port and does
 * not rebind on a config change yet, so the portal file is written from the configured port.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "bridge.h"
#include "fanout.h"
#include "http.h"
#include "net.h"
#include "tg_status.h"

#define HEAD_MAX TG_CAST_NET_HTTP_HEAD_BYTES
#define MAX_HTTP_CONNS TG_CAST_NET_CLIENT_SLOTS

static char g_ip[INET_ADDRSTRLEN];
static int g_port = TG_CAST_NET_HTTP_PORT;
static atomic_int g_conns;

/* ---- the config and the registration -------------------------------------------------------- */

/* the bridge's config file, one key=value per line; the first match wins */
static int conf_get(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *l = text; *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') {
            size_t len = strcspn(l + kl + 1, "\r\n");
            if (len >= n) len = n - 1;
            memcpy(out, l + kl + 1, len);
            out[len] = 0;
            return 1;
        }
        const char *nl = strchr(l, '\n');
        if (!nl) break;
        l = nl + 1;
    }
    return 0;
}

static int conf_port(const char *key, int def) {
    char path[300], text[2048], v[32];
    const char *env = getenv("TG_CONFIG_FILE");
    snprintf(path, sizeof path, "%s", env && *env ? env : TG_PATH_CONFIG "/screencast.conf");
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, text, sizeof text - 1);
    if (fd >= 0) close(fd);
    if (n <= 0) return def;
    text[n] = 0;
    if (!conf_get(text, key, v, sizeof v)) return def;
    char *end;
    errno = 0;
    long p = strtol(v, &end, 10);
    return *v && !*end && !errno && p >= 1 && p <= 65535 ? (int)p : def;
}

static void portal_write(void) {
    char self[160], text[320];
    tg_status_self(self, sizeof self);
    snprintf(text, sizeof text, "%stitle=Screen Cast\nport=%d\npath=/\n", self, g_port);
    if (tg_status_store(tmp_path(TG_FILE_PORTAL_ENTRY), text) < 0)
        fprintf(stderr, "[screencast] cannot write the portal registration: %s\n", strerror(errno));
}

static void portal_remove(void) { (void)unlink(tmp_path(TG_FILE_PORTAL_ENTRY)); }

int http_serve(const char *ip, char *why, size_t n) {
    if (!ip || !*ip) {
        snprintf(why, n, "the link has no address");
        return -1;
    }
    snprintf(g_ip, sizeof g_ip, "%s", ip);
    g_port = conf_port(TG_HTTP_CONF_KEY, TG_CAST_NET_HTTP_PORT);
    bridge_listen(TG_HTTP_CONF_KEY, TG_CAST_NET_HTTP_PORT, http_conn);
    portal_write();
    return 0;
}

void http_stop(void) { portal_remove(); }

/* ---- answers --------------------------------------------------------------------------------- */

static const char *reason(int code) {
    switch (code) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 421: return "Misdirected Request";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

/* The plan's headers on every answer. len < 0: a stream, no length; origin: the CORS header. */
static int answer_head(int fd, int code, const char *ctype, long long len, const char *origin, const char *extra) {
    char head[768];
    int k = snprintf(head, sizeof head, "HTTP/1.1 %d %s\r\n", code, reason(code));
    if (len >= 0) k += snprintf(head + k, sizeof head - (size_t)k, "Content-Length: %lld\r\n", len);
    k += snprintf(head + k, sizeof head - (size_t)k, "Content-Type: %s\r\n", ctype);
    if (origin) k += snprintf(head + k, sizeof head - (size_t)k, "Access-Control-Allow-Origin: %s\r\nVary: Origin\r\n", origin);
    if (extra) k += snprintf(head + k, sizeof head - (size_t)k, "%s", extra);
    k += snprintf(head + k, sizeof head - (size_t)k,
                  "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n");
    if (k <= 0 || (size_t)k >= sizeof head) return -1;
    io_t io = { fd, 0, 0 };
    return io_write(&io, head, (size_t)k);
}

static int answer_text(int fd, int code, const char *origin, const char *text) {
    if (answer_head(fd, code, "text/plain; charset=utf-8", (long long)strlen(text), origin, NULL) < 0) return -1;
    io_t io = { fd, 0, 0 };
    return io_write(&io, text, strlen(text));
}

/* ---- the request head ------------------------------------------------------------------------ */

typedef struct {
    char method[8];
    char target[256];
    const char *host;
    size_t host_n;
    const char *origin;
    size_t origin_n;
} req_t;

static int head_end(const char *b, size_t n) {
    for (size_t i = 0; i + 3 < n; i++)
        if (!memcmp(b + i, "\r\n\r\n", 4)) return (int)i;
    return -1;
}

/* The head, or -1: larger than http_head_bytes or slower than http_head_ms, or the peer is gone. */
static int read_head(int fd, char *buf, size_t cap) {
    size_t n = 0;
    uint64_t deadline = now_us() + (uint64_t)TG_CAST_NET_HTTP_HEAD_MS * 1000u;
    for (;;) {
        if (n >= cap) return -1;
        uint64_t t = now_us();
        if (t >= deadline) return -1;
        struct pollfd pf = { fd, POLLIN, 0 };
        int r = poll(&pf, 1, (int)((deadline - t) / 1000) + 1);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        ssize_t got = recv(fd, buf + n, cap - n, 0);
        if (got <= 0) return -1;
        n += (size_t)got;
        if (head_end(buf, n) >= 0) return (int)n;
    }
}

static int name_is(const char *l, size_t n, const char *name) {
    size_t nl = strlen(name);
    if (n < nl || l[nl] != ':') return 0;
    return !strncasecmp(l, name, nl);
}

static void skip_space(const char **p, size_t *n) {
    while (*n && (**p == ' ' || **p == '\t')) { (*p)++; (*n)--; }
}

static void trim_end(const char **p, size_t *n) {
    while (*n && ((*p)[*n - 1] == ' ' || (*p)[*n - 1] == '\t' || (*p)[*n - 1] == '\r')) (*n)--;
}

/* 0, or -1 when the first line is not "METHOD TARGET HTTP/x.y" */
static int req_parse(char *head, size_t n, req_t *r) {
    memset(r, 0, sizeof *r);
    char *sp = memchr(head, ' ', n);
    if (!sp) return -1;
    size_t ml = (size_t)(sp - head);
    if (ml == 0 || ml >= sizeof r->method) return -1;
    memcpy(r->method, head, ml);
    char *t = sp + 1;
    size_t left = n - (size_t)(t - head);
    char *sp2 = memchr(t, ' ', left);
    if (!sp2) return -1;
    size_t tl = (size_t)(sp2 - t);
    if (tl == 0 || tl >= sizeof r->target) return -1;
    memcpy(r->target, t, tl);
    for (size_t i = 0; i < tl; i++)
        if ((unsigned char)r->target[i] < 0x21 || r->target[i] == 0x7f) return -1;
    const char *l = sp2 + 2;      /* past "\r\n" */
    const char *end = head + n;
    while (l < end) {
        const char *nl = NULL;
        for (const char *q = l; q + 1 < end; q++)
            if (q[0] == '\r' && q[1] == '\n') { nl = q; break; }
        if (!nl) break;
        size_t ln = (size_t)(nl - l);
        if (!ln) break;
        if (name_is(l, ln, "Host")) {
            const char *v = l + 5;
            size_t vn = ln - 5;
            skip_space(&v, &vn);
            trim_end(&v, &vn);
            r->host = v;
            r->host_n = vn;
        } else if (name_is(l, ln, "Origin")) {
            const char *v = l + 7;
            size_t vn = ln - 7;
            skip_space(&v, &vn);
            trim_end(&v, &vn);
            r->origin = v;
            r->origin_n = vn;
        }
        l = nl + 2;
    }
    return 0;
}

/* The plan's rule: only the link's address, with or without a port. Anything else is 421. */
static int host_ok(const char *h, size_t n) {
    size_t ipl = strlen(g_ip);
    if (!h || n < ipl || strncasecmp(h, g_ip, ipl)) return 0;
    if (n == ipl) return 1;
    if (h[ipl] != ':') return 0;
    if (n == ipl + 1) return 0;
    for (size_t i = ipl + 1; i < n; i++)
        if (h[i] < '0' || h[i] > '9') return 0;
    return 1;
}

/* https://<anything>, or http://localhost[:port] / http://127.0.0.1[:port]. */
static int cors_ok(const char *o, size_t n) {
    if (n > 8 && !strncmp(o, "https://", 8)) return 1;
    static const char local[] = "http://localhost", loop[] = "http://127.0.0.1";
    size_t at;
    if (n >= sizeof local - 1 && !strncasecmp(o, local, sizeof local - 1)) at = sizeof local - 1;
    else if (n >= sizeof loop - 1 && !strncasecmp(o, loop, sizeof loop - 1)) at = sizeof loop - 1;
    else return 0;
    if (n == at) return 1;
    if (o[at] != ':' || n == at + 1) return 0;
    for (size_t i = at + 1; i < n; i++)
        if (o[i] < '0' || o[i] > '9') return 0;
    return 1;
}

/* ---- the wire records (the plan: the same records as on USB and TCP) ------------------------- */

static void put32(uint8_t *p, uint32_t v) { v = htonl(v); memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }

static int record(io_t *io, const char tag[4], const uint8_t *h, size_t hn, const uint8_t *d, size_t dn) {
    uint8_t pre[8];
    put32(pre, (uint32_t)(4 + hn + dn));
    memcpy(pre + 4, tag, 4);
    if (io_write(io, pre, sizeof pre) < 0 || (hn && io_write(io, h, hn) < 0) || (dn && io_write(io, d, dn) < 0)) {
        io->broken = 1;
        return -1;
    }
    return 0;
}

static long long query_num(const char *target, const char *key) {
    const char *q = strchr(target, '?');
    size_t kl = strlen(key);
    while (q && q[0]) {
        q++;
        if (!strncmp(q, key, kl) && q[kl] == '=') {
            char *end;
            errno = 0;
            long long v = strtoll(q + kl + 1, &end, 10);
            return errno ? 0 : v;
        }
        const char *amp = strchr(q, '&');
        if (!amp) break;
        q = amp;
    }
    return 0;
}

/* ---- the endpoints --------------------------------------------------------------------------- */

static void api_cast(int fd, const char *origin) {
    cast_peer p[16];
    int n = cast_peers(p, (int)(sizeof p / sizeof p[0]));
    int usb = 0, nv12 = 0, h264 = 0;
    for (int i = 0; i < n; i++) {
        usb |= !strcmp(p[i].kind, "USB") ? 1 : 0;
        nv12 |= p[i].pixfmt == SCREENCAST_PIXFMT_NV12 ? 1 : 0;
        h264 |= p[i].pixfmt == SCREENCAST_PIXFMT_H264 ? 1 : 0;
    }
    /* a shape needs a viewer until the fan-out tells the state without one (see the report) */
    char body[512];
    int k = snprintf(body, sizeof body,
                     "{\"app\":\"screencast\",\"version\":\"%s\",\"wire\":%u,\"state\":\"%s\",\"source\":%s,"
                     "\"w\":0,\"h\":0,\"fps\":0,\"viewers\":%d,\"viewers_max\":%d,\"usb\":%s,"
                     "\"stream\":\"/cast/stream\",\"raw\":\"/cast/live.h264\"}",
                     TG_HTTP_APP_VERSION, (unsigned)SCREENCAST_VERSION, nv12 || h264 ? "live" : "idle",
                     nv12 ? "\"nv12\"" : h264 ? "\"h264\"" : "null", n, TG_CAST_NET_VIEWERS_MAX,
                     usb ? "true" : "false");
    if (k <= 0 || (size_t)k >= sizeof body) return;
    if (answer_head(fd, 200, "application/json", k, origin, NULL) < 0) return;
    io_t io = { fd, 0, 0 };
    (void)io_write(&io, body, (size_t)k);
}

static void api_ping(int fd, const char *target, const char *origin) {
    long long t = query_num(target, "t");
    char body[96];
    int k = snprintf(body, sizeof body, "{\"t\":%lld,\"device_us\":%llu}", t, (unsigned long long)now_us());
    if (k <= 0 || (size_t)k >= sizeof body) return;
    if (answer_head(fd, 200, "application/json", k, origin, NULL) < 0) return;
    io_t io = { fd, 0, 0 };
    (void)io_write(&io, body, (size_t)k);
}

static void viewer_page(int fd, const char *origin) {
    char def[256];
    const char *path = getenv("TG_TEST_VIEWER");
    if (!path || !*path) {
        snprintf(def, sizeof def, "%s/mods/screencast/assets/viewer.html", TG_PATH_CURRENT);
        path = def;
    }
    int f = open(path, O_RDONLY | O_CLOEXEC);
    if (f < 0) {
        answer_text(fd, 404, origin, "the viewer page is not installed\n");
        return;
    }
    static const size_t cap = TG_LIMIT_SCREENCAST_VIEWER_BYTES;
    char *page = malloc(cap);
    ssize_t n = page ? read(f, page, cap) : -1;
    close(f);
    if (n < 0) {
        free(page);
        answer_text(fd, 404, origin, "the viewer page is not installed\n");
        return;
    }
    if (answer_head(fd, 200, "text/html; charset=utf-8", n, origin, NULL) == 0) {
        io_t io = { fd, 0, 0 };
        (void)io_write(&io, page, (size_t)n);
    }
    free(page);
}

/* GET /cast/stream: INFO, the same FRAM/STAT records as the wire, DONE when this viewer ends. */
static void stream_session(int fd, const char *peer, uint32_t nonce, const char *origin) {
    if (answer_head(fd, 200, "application/octet-stream", -1, origin, NULL) < 0) return;
    io_t io = { fd, 0, 0 };
    char why[200] = "";
    cast_viewer *v = cast_join("HTTP", peer, SCREENCAST_PIXFMT_H264, 0, 0, why, sizeof why);
    int w = 0, h = 0, fps = 0;
    if (v) cast_info(v, &w, &h, &fps);
    uint8_t info[SCREENCAST_INFO_BODY];
    put32(info, SCREENCAST_VERSION);
    put32(info + 4, nonce);
    put32(info + 8, (uint32_t)w);
    put32(info + 12, (uint32_t)h);
    put32(info + 16, (uint32_t)fps);
    put32(info + 20, SCREENCAST_PIXFMT_H264);
    if (record(&io, "INFO", info, sizeof info, NULL, 0) < 0) {
        if (v) cast_leave(v);
        return;
    }
    if (!v) {
        (void)record(&io, "DONE", (const uint8_t *)why, strlen(why), NULL, 0);
        return;
    }
    lv_counters_t cnt;
    cast_counters(v, &cnt);
    uint64_t due = cnt.t + 1000000u, in0 = cnt.callbacks, drop0 = cnt.dropped;
    uint32_t sent = 0, bytes = 0, keys = 0;
    uint32_t seq = 0;
    const char *end = "stopped";
    while (!stopping()) {
        cast_counters(v, &cnt);
        if (cnt.t >= due) {
            uint8_t b[SCREENCAST_STAT_BODY];
            put64(b, cnt.t);
            put32(b + 8, (uint32_t)((cnt.t - (due - 1000000u)) / 1000u));
            put32(b + 12, (uint32_t)(cnt.callbacks - in0));
            put32(b + 16, sent);
            put32(b + 20, (uint32_t)(cnt.dropped - drop0));
            put32(b + 24, cnt.queue);
            put32(b + 28, bytes);
            put32(b + 32, 0);
            put32(b + 36, 0);
            put32(b + 40, keys);
            put32(b + 44, 0);
            put32(b + 48, 0);
            if (record(&io, "STAT", b, sizeof b, NULL, 0) < 0) { end = "the viewer stopped reading"; break; }
            due = cnt.t + 1000000u;
            in0 = cnt.callbacks;
            drop0 = cnt.dropped;
            sent = bytes = keys = 0;
        }
        cast_frame *fr = NULL;
        int r = cast_next(v, &fr, 20);
        if (r < 0) { end = cast_why(v); break; }
        if (r == 0) continue;
        uint8_t head[12];
        put64(head, fr->pts_us);
        put32(head + 8, seq++);
        int bad = record(&io, "FRAM", head, sizeof head, fr->data, fr->n) < 0;
        sent++;
        bytes += (uint32_t)fr->n;
        keys += (uint32_t)fr->key;
        cast_unref(fr);
        if (bad) { end = "the viewer stopped reading"; break; }
    }
    if (!end[0] || !strcmp(end, "stopped")) end = stopping() ? "the bridge was stopped" : "stopped";
    (void)record(&io, "DONE", (const uint8_t *)end, strlen(end), NULL, 0);
    cast_leave(v);
}

/* GET /cast/live.h264: Annex B bytes from the next key frame; a refusal is 503 with its reason. */
static void live_session(int fd, const char *peer, const char *origin) {
    char why[200] = "";
    cast_viewer *v = cast_join("HTTP", peer, SCREENCAST_PIXFMT_H264, 0, 0, why, sizeof why);
    if (!v) {
        answer_text(fd, 503, origin, why);
        return;
    }
    if (answer_head(fd, 200, "video/h264", -1, origin, NULL) < 0) {
        cast_leave(v);
        return;
    }
    io_t io = { fd, 0, 0 };
    while (!stopping()) {
        cast_frame *fr = NULL;
        int r = cast_next(v, &fr, 20);
        if (r < 0) break;
        if (r == 0) continue;
        int bad = io_write(&io, fr->data, fr->n) < 0;
        cast_unref(fr);
        if (bad) break;
    }
    cast_leave(v);
}

static void serve_one(int fd, const char *peer) {
    char head[HEAD_MAX + 1];
    int n = read_head(fd, head, HEAD_MAX);
    if (n <= 0) return;
    head[n] = 0;
    req_t rq;
    if (req_parse(head, (size_t)n, &rq) < 0) {
        answer_text(fd, 400, NULL, "bad request\n");
        return;
    }
    char origin[256];
    const char *cors = NULL;
    if (rq.origin && cors_ok(rq.origin, rq.origin_n) && rq.origin_n < sizeof origin) {
        memcpy(origin, rq.origin, rq.origin_n);
        origin[rq.origin_n] = 0;
        cors = origin;
    }
    if (!host_ok(rq.host, rq.host_n)) {
        answer_text(fd, 421, cors, "this bridge answers only on the link's address\n");
        return;
    }
    if (strcmp(rq.method, "GET")) {
        answer_text(fd, 405, cors, "this bridge is read-only: GET only\n");
        return;
    }
    char path[sizeof rq.target];
    size_t pl = strcspn(rq.target, "?");
    memcpy(path, rq.target, pl);
    path[pl] = 0;
    if (!strcmp(path, "/")) viewer_page(fd, cors);
    else if (!strcmp(path, "/api/cast")) api_cast(fd, cors);
    else if (!strcmp(path, "/api/ping")) api_ping(fd, rq.target, cors);
    else if (!strcmp(path, "/cast/stream")) stream_session(fd, peer, (uint32_t)query_num(rq.target, "nonce"), cors);
    else if (!strcmp(path, "/cast/live.h264")) live_session(fd, peer, cors);
    else answer_text(fd, 404, cors, "no such resource\n");
}

/* ---- a connection ---------------------------------------------------------------------------- */

typedef struct {
    int fd;
    char peer[INET_ADDRSTRLEN];
} http_arg_t;

static void *http_thread(void *p) {
    http_arg_t *a = p;
    serve_one(a->fd, a->peer);
    shutdown(a->fd, SHUT_WR);
    uint64_t end = now_us() + 200000u;
    char b[256];
    for (uint64_t t = now_us(); t < end; t = now_us()) {
        struct pollfd pf = { a->fd, POLLIN, 0 };
        if (poll(&pf, 1, (int)((end - t) / 1000) + 1) <= 0 || recv(a->fd, b, sizeof b, 0) <= 0) break;
    }
    close(a->fd);
    free(a);
    atomic_fetch_sub(&g_conns, 1);
    return NULL;
}

/* bridge_listen's conn_fn: one thread per connection, so a watching viewer does not hold the
 * accept loop; over client_slots the connection is dropped. */
void http_conn(int fd, const char *peer) {
    if (atomic_load(&g_conns) >= MAX_HTTP_CONNS) {
        fprintf(stderr, "[screencast] too many HTTP connections: dropped one\n");
        close(fd);
        return;
    }
    http_arg_t *a = calloc(1, sizeof *a);
    if (!a) {
        close(fd);
        return;
    }
    a->fd = fd;
    snprintf(a->peer, sizeof a->peer, "%s", peer ? peer : "");
    atomic_fetch_add(&g_conns, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, http_thread, a) != 0) {
        fprintf(stderr, "[screencast] cannot start an HTTP thread: %s\n", strerror(errno));
        atomic_fetch_sub(&g_conns, 1);
        close(fd);
        free(a);
        return;
    }
    pthread_detach(t);
}
