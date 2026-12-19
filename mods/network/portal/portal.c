// SPDX-License-Identifier: AGPL-3.0-or-later
/* network_portal: the link's root and /api/services, /release, mDNS for the link's hostname, the
 * PIN-guarded goggle GUI (/gui, /control) and, in hotspot mode, DNS for the OS connectivity probes
 * (Screen Cast plan, section 3). One process, one poll loop; HTTP and DNS are bound to the link's
 * address only. Its config is written by the network program; the only files it writes are the GUI's
 * bounded requests and config saves, and it never answers 204 to an Android probe: a validated Wi-Fi
 * without a gateway would cut the phone's internet. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "control.h"
#include "dns.h"
#include "mdns.h"
#include "policy.h"
#include "portal.h"
#include "tg_contract.h"
#include "tg_network_contract.h"

#define PORTAL_REGS_MAX 8
#define PORTAL_CONNS_MAX 8              /* section 5: 8 connections, 2 KB and 2 s per request head */
#define PORTAL_HEAD_MAX 2048
#define PORTAL_HEAD_MS 2000
#define PORTAL_REQ_BODY_MAX TG_NETWORK_CONTROL_BODY_MAX
#define PORTAL_BODY_MAX 4096
#define PORTAL_OUT_MAX (CONTROL_BODY_MAX + 2048)
#define PORTAL_RELEASED_MAX TG_NETWORK_PORTAL_RELEASED_MAX

typedef struct {
    char id[24];                    /* the mod directory under the run root */
    char title[48];
    int port;
    char path[64];
} portal_reg_t;

typedef struct {
    char method[16], target[512], host[256], agent[128], origin[256], cookie[512], control[8], token[128];
    int have_host, have_length;
    long long content_length;
} request_t;

typedef struct {
    int fd;                         /* -1: free */
    long long deadline;
    size_t used;
    struct sockaddr_in peer;
    char head[PORTAL_HEAD_MAX];
    int head_done;
    request_t req;
    size_t body_target, body_have;
    char body[PORTAL_REQ_BODY_MAX + 1];
} conn_t;

/* The clients that called /release: the oldest entry makes room for a new one, so the table never grows
 * and a client that releases late still gets in. In RAM only, gone with the process. */
typedef struct {
    struct in_addr list[PORTAL_RELEASED_MAX];
    int count, next;
} released_t;

static volatile sig_atomic_t g_stop;
static void on_term(int sig) { (void)sig; g_stop = 1; }

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- registrations ------------------------------------------------------------------------ */

static int cfg_value(const char *text, const char *key, char *out, size_t n) {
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

static void copy_to(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static long long number(const char *s) {
    char *end;
    if (!*s) return -1;
    long long v = strtoll(s, &end, 10);
    return !*end ? v : -1;
}

/* The writer's start time (field 22 of /proc/<pid>/stat); 0 when it is gone or a zombie. */
static unsigned long long proc_start(const char *root, long pid) {
    char p[320], b[1024];
    snprintf(p, sizeof p, "%s/proc/%ld/stat", root, pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t r = read(fd, b, sizeof b - 1);
    close(fd);
    if (r <= 0) return 0;
    b[r] = 0;
    char *s = strrchr(b, ')');
    if (!s || s[1] != ' ' || s[2] == 'Z' || s[2] == 'X' || s[2] == 'x') return 0;
    s++;
    for (int field = 3; field < 22; field++) {
        s = strchr(s + 1, ' ');
        if (!s) return 0;
    }
    return strtoull(s, NULL, 10);
}

/* A regular file only, never a link or a FIFO: the run root is not trusted to hold what it should. */
static int read_file(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    ssize_t r = read(fd, buf, n - 1);
    int e = errno;
    close(fd);
    errno = e;
    if (r < 0) return -1;
    buf[r] = 0;
    return (int)r;
}

/* Text that is put into HTML, JSON or a header as it is: printable ASCII without the markup characters. A
 * registration is written by a mod, not a client, but the portal is the one that renders it. */
static int safe_text(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p >= 0x7f || *p == '"' || *p == '\\' || *p == '<' || *p == '>' || *p == '&' || *p == '\'') return 0;
    return 1;
}

/* A path for an href and a Location header: no spaces, quotes or markup. */
static int safe_path(const char *s) {
    if (s[0] != '/') return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("/_.~%-?=", *p))) return 0;
    return 1;
}

/* One registration file: pid/start prove the writer, title/port/path describe what it serves.
 * Anything incomplete or out of range is ignored, as is a file whose writer is gone. */
static int reg_read(const char *path, const char *root, const char *id, portal_reg_t *reg) {
    char text[1024], v[64];
    if (!*id || strlen(id) >= sizeof reg->id || !safe_text(id)) return 0;
    if (read_file(path, text, sizeof text) < 0) return 0;
    memset(reg, 0, sizeof *reg);
    copy_to(reg->id, sizeof reg->id, id);
    if (!cfg_value(text, "pid", v, sizeof v)) return 0;
    long long pid = number(v);
    if (pid <= 1) return 0;
    if (!cfg_value(text, "start", v, sizeof v)) return 0;
    unsigned long long start = strtoull(v, NULL, 10);
    if (!start || proc_start(root, (long)pid) != start) return 0;
    if (!cfg_value(text, "title", v, sizeof v) || !*v || strlen(v) >= sizeof reg->title || !safe_text(v)) return 0;
    copy_to(reg->title, sizeof reg->title, v);
    if (!cfg_value(text, "port", v, sizeof v)) return 0;
    long long port = number(v);
    if (port < 1 || port > 65535) return 0;
    reg->port = (int)port;
    if (!cfg_value(text, "path", v, sizeof v) || strlen(v) >= sizeof reg->path || !safe_path(v)) return 0;
    copy_to(reg->path, sizeof reg->path, v);
    return 1;
}

static int reg_cmp(const void *a, const void *b) { return strcmp(((const portal_reg_t *)a)->id, ((const portal_reg_t *)b)->id); }

/* run/<mod>/portal of every live writer, by mod id. At most max: the rest of the directory is not read. */
static int regs_read(const char *run, const char *root, portal_reg_t *out, int max) {
    DIR *d = opendir(run);
    if (!d) return 0;
    int n = 0, seen = 0;
    struct dirent *e;
    while (n < max && seen++ < 256 && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[1024];
        if (snprintf(p, sizeof p, "%s/%s/" TG_NETWORK_PORTAL_ENTRY, run, e->d_name) >= (int)sizeof p) continue;
        portal_reg_t reg;
        if (reg_read(p, root, e->d_name, &reg)) out[n++] = reg;
    }
    closedir(d);
    qsort(out, (size_t)n, sizeof *out, reg_cmp);
    return n;
}

/* ---- HTTP --------------------------------------------------------------------------------- */

static int host_chars(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || c == '[' || c == ']' || c == ':'))
            return 0;
    }
    return n > 0;
}

/* The same rule as the cast bridge: a secure origin (https), or the machine's own page in development
 * (localhost and 127.0.0.1, any port). A page from http://localhost.evil.example is neither. */
static int origin_ok(const char *o) {
    size_t n = strlen(o);
    if (!n || n > 200) return 0;
    if (!strncmp(o, "https://", 8)) return host_chars(o + 8, n - 8);
    const char *rest = NULL;
    if (!strncmp(o, "http://localhost", 16)) rest = o + 16;
    else if (!strncmp(o, "http://127.0.0.1", 16)) rest = o + 16;
    if (!rest) return 0;
    if (!*rest) return 1;
    if (*rest++ != ':' || !*rest || strlen(rest) > 5) return 0;
    for (; *rest; rest++)
        if (*rest < '0' || *rest > '9') return 0;
    return 1;
}

/* A whole response in out: status line, headers, body. Every answer carries the CORS rule, so a page that may
 * read /api/services may read the others too. extra: header lines already ending in CRLF, or NULL. 0 when it
 * does not fit. */
static size_t build_response_extra(char *out, size_t cap, const char *status, const char *type, const char *location, const char *origin,
                                   const char *extra, const char *body, size_t len) {
    int n = snprintf(out, cap,
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\nConnection: close\r\nVary: Origin\r\n",
                     status, type, len);
    if (n < 0 || (size_t)n >= cap) return 0;
    if (location) {
        int k = snprintf(out + n, cap - (size_t)n, "Location: %s\r\n", location);
        if (k < 0 || (size_t)k >= cap - (size_t)n) return 0;
        n += k;
    }
    if (origin && origin_ok(origin)) {
        int k = snprintf(out + n, cap - (size_t)n, "Access-Control-Allow-Origin: %s\r\nAccess-Control-Allow-Private-Network: true\r\n", origin);
        if (k < 0 || (size_t)k >= cap - (size_t)n) return 0;
        n += k;
    }
    if (extra && *extra) {
        int k = snprintf(out + n, cap - (size_t)n, "%s", extra);
        if (k < 0 || (size_t)k >= cap - (size_t)n) return 0;
        n += k;
    }
    if ((size_t)n + 2 + len > cap) return 0;
    out[n++] = '\r';
    out[n++] = '\n';
    memcpy(out + n, body, len);
    return (size_t)n + len;
}

static size_t build_response(char *out, size_t cap, const char *status, const char *type, const char *location, const char *origin,
                             const char *body, size_t len) {
    return build_response_extra(out, cap, status, type, location, origin, NULL, body, len);
}

/* One non-blocking send: a client that does not read its answer is dropped, never waited for. */
static void send_out(int fd, const char *out, size_t len) {
    while (len) {
        ssize_t w = send(fd, out, len, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        out += w;
        len -= (size_t)w;
    }
}

static void respond(int fd, const char *status, const char *type, const char *origin, const char *body, size_t len) {
    char out[PORTAL_OUT_MAX];
    size_t n = build_response(out, sizeof out, status, type, NULL, origin, body, len);
    if (n) send_out(fd, out, n);
}

static void redirect(int fd, const char *address, int port, const char *path, const char *origin) {
    char body[256], loc[320];
    if (port == TG_NETWORK_PORTAL_PORT || port <= 0) snprintf(loc, sizeof loc, "http://%s%s", address, path);
    else snprintf(loc, sizeof loc, "http://%s:%d%s", address, port, path);
    int n = snprintf(body, sizeof body, "Moved to <a href=\"%s\">%s</a>\n", loc, loc);
    if (n < 0 || (size_t)n >= sizeof body) return;
    char out[PORTAL_OUT_MAX];
    size_t len = build_response(out, sizeof out, "302 Found", "text/html; charset=utf-8", loc, origin, body, (size_t)n);
    if (len) send_out(fd, out, len);
}

static const char APPLE_PAGE[] =
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>Success</title></head>"
    "<body style=\"font-family:sans-serif;text-align:center;margin-top:20vh\"><h1>Success</h1>"
    "<p>You may close this window.</p></body></html>\n";

static size_t services_json(char *buf, size_t n, const portal_opts_t *o, const portal_reg_t *regs, int count) {
    int k = snprintf(buf, n, "{\"name\":\"tinkerglass\",\"id\":\"%s\",\"hostname\":\"%s\",\"address\":\"%s\",\"mode\":\"%s\",\"services\":[",
                     o->id, o->hostname, o->address, o->mode_ap ? "ap" : "join");
    if (k < 0 || (size_t)k >= n) return 0;
    size_t at = (size_t)k;
    for (int i = 0; i < count; i++) {
        k = snprintf(buf + at, n - at, "{\"id\":\"%s\",\"title\":\"%s\",\"port\":%d,\"path\":\"%s\"},", regs[i].id, regs[i].title,
                     regs[i].port, regs[i].path);
        if (k < 0 || (size_t)k >= n - at) return 0;
        at += (size_t)k;
    }
    k = snprintf(buf + at, n - at, "{\"id\":\"control\",\"title\":\"Goggle GUI\",\"port\":%d,\"path\":\"/gui\"}]}\n", TG_NETWORK_PORTAL_PORT);
    if (k < 0 || (size_t)k >= n - at) return 0;
    return at + (size_t)k;
}

static int released_has(const released_t *r, const struct in_addr *a) {
    for (int i = 0; i < r->count; i++)
        if (r->list[i].s_addr == a->s_addr) return 1;
    return 0;
}

static void released_add(released_t *r, const struct in_addr *a) {
    if (released_has(r, a)) return;
    if (r->count < PORTAL_RELEASED_MAX) {
        r->list[r->count++] = *a;
        return;
    }
    r->list[r->next] = *a;
    r->next = (r->next + 1) % PORTAL_RELEASED_MAX;
}

/* a header value: leading and trailing blanks dropped; -1 when it does not fit */
static int header_value(const char *v, const char *end, char *out, size_t cap) {
    while (v < end && (*v == ' ' || *v == '\t')) v++;
    while (end > v && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) end--;
    size_t len = (size_t)(end - v);
    if (len >= cap) return -1;
    memcpy(out, v, len);
    out[len] = 0;
    return 0;
}

/* The request head (head[0..len), without its terminating blank line) into r. Header names are case-blind;
 * only the headers up to the blank line count. -1 for a malformed head or a second Host. */
static int parse_head(const char *head, size_t len, request_t *r) {
    memset(r, 0, sizeof *r);
    const char *end = head + len;
    const char *eol = memchr(head, '\n', len);
    if (!eol) return -1;
    const char *sp = memchr(head, ' ', (size_t)(eol - head));
    if (!sp || sp == head || (size_t)(sp - head) >= sizeof r->method) return -1;
    memcpy(r->method, head, (size_t)(sp - head));
    const char *t = sp + 1;
    const char *sp2 = memchr(t, ' ', (size_t)(eol - t));
    if (!sp2 || sp2 == t || (size_t)(sp2 - t) >= sizeof r->target) return -1;
    memcpy(r->target, t, (size_t)(sp2 - t));
    const char *ver = sp2 + 1;
    if ((size_t)(eol - ver) < 8 || strncmp(ver, "HTTP/1.", 7)) return -1;
    for (const char *line = eol + 1; line < end;) {
        const char *le = memchr(line, '\n', (size_t)(end - line));
        if (!le) le = end;
        if (le == line || (le == line + 1 && *line == '\r')) break;
        const char *colon = memchr(line, ':', (size_t)(le - line));
        if (colon) {
            size_t nl = (size_t)(colon - line);
            if (nl == 4 && !strncasecmp(line, "host", 4)) {
                if (r->have_host || header_value(colon + 1, le, r->host, sizeof r->host)) return -1;
                r->have_host = 1;
            } else if (nl == 10 && !strncasecmp(line, "user-agent", 10)) {
                char tmp[1024];
                if (header_value(colon + 1, le, tmp, sizeof tmp) == 0) copy_to(r->agent, sizeof r->agent, tmp);
            } else if (nl == 6 && !strncasecmp(line, "origin", 6)) {
                if (header_value(colon + 1, le, r->origin, sizeof r->origin)) r->origin[0] = 0;
            } else if (nl == 6 && !strncasecmp(line, "cookie", 6)) {
                if (header_value(colon + 1, le, r->cookie, sizeof r->cookie)) r->cookie[0] = 0;
            } else if (nl == 21 && !strncasecmp(line, "x-tinkerglass-control", 21)) {
                if (header_value(colon + 1, le, r->control, sizeof r->control)) r->control[0] = 0;
            } else if (nl == 27 && !strncasecmp(line, "x-tinkerglass-control-token", 27)) {
                if (header_value(colon + 1, le, r->token, sizeof r->token)) r->token[0] = 0;
            } else if (nl == 14 && !strncasecmp(line, "content-length", 14)) {
                char tmp[24];
                if (r->have_length || header_value(colon + 1, le, tmp, sizeof tmp)) return -1;
                if (!*tmp) return -1;
                long long v = 0;
                for (const char *p = tmp; *p; p++) {
                    if (*p < '0' || *p > '9') return -1;
                    v = v * 10 + (*p - '0');
                    if (v > 1000000) return -1;
                }
                r->have_length = 1;
                r->content_length = v;
            }
        }
        line = le + 1;
    }
    return 0;
}

/* One parsed request. peer: who asked, for /release and control sessions. */
static void serve_request(int fd, const request_t *r, const char *body, size_t body_len, const struct sockaddr_in *peer,
                          const portal_opts_t *o, released_t *released, control_state_t *control) {
    portal_reg_t regs[PORTAL_REGS_MAX];
    int count = regs_read(o->run, o->root, regs, PORTAL_REGS_MAX);
    int is_released = released_has(released, &peer->sin_addr);
    portal_answer_t a;
    portal_policy(r->method, r->host, r->agent, r->target, o->address, is_released, count, &a);
    const char *origin = a.kind == PORTAL_ANSWER_CONTROL_PAGE || a.kind == PORTAL_ANSWER_CONTROL_API ? NULL : r->origin;
    switch (a.kind) {
    case PORTAL_ANSWER_METHOD:
        respond(fd, "405 Method Not Allowed", "text/plain", origin, "only GET\n", 9);
        break;
    case PORTAL_ANSWER_APPLE:
        respond(fd, "200 OK", "text/html; charset=utf-8", origin, APPLE_PAGE, sizeof APPLE_PAGE - 1);
        break;
    case PORTAL_ANSWER_REDIRECT:
        redirect(fd, o->address, TG_NETWORK_PORTAL_PORT, "/", origin);
        break;
    case PORTAL_ANSWER_GUI:
        redirect(fd, o->address, TG_NETWORK_PORTAL_PORT, "/gui", origin);
        break;
    case PORTAL_ANSWER_SERVICES: {
        char services[PORTAL_BODY_MAX];
        size_t n = services_json(services, sizeof services, o, regs, count);
        if (n) respond(fd, "200 OK", "application/json", origin, services, n);
        else respond(fd, "500 Internal Server Error", "text/plain", origin, "too long\n", 9);
        break;
    }
    case PORTAL_ANSWER_PREFLIGHT: {
        const char *extra = "Access-Control-Allow-Methods: GET, OPTIONS\r\n"
                            "Access-Control-Allow-Headers: *\r\nAccess-Control-Max-Age: 600\r\n";
        char out[PORTAL_OUT_MAX];
        size_t n = build_response_extra(out, sizeof out, "200 OK", "text/plain", NULL, origin, extra, "", 0);
        if (n) send_out(fd, out, n);
        else respond(fd, "500 Internal Server Error", "text/plain", origin, "too long\n", 9);
        break;
    }
    case PORTAL_ANSWER_RELEASE:
        released_add(released, &peer->sin_addr);
        respond(fd, "204 No Content", "text/plain", origin, "", 0);
        break;
    case PORTAL_ANSWER_CONTROL_PAGE:
    case PORTAL_ANSWER_CONTROL_API: {
        int hosted = !strcmp(r->origin, TG_NETWORK_CONTROL_HOSTED_ORIGIN) &&
                     (!strcmp(r->target, "/control/api/login") || !strcmp(r->target, "/control/api/logout") ||
                      !strcmp(r->target, "/control/api/state") || !strcmp(r->target, "/control/api/action") ||
                      !strcmp(r->target, "/control/api/config"));
        if (!strcmp(r->method, "OPTIONS")) {
            if (!hosted) {
                respond(fd, "403 Forbidden", "text/plain", NULL, "Forbidden\n", 10);
                break;
            }
            const char *extra = "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                                "Access-Control-Allow-Headers: Content-Type, X-Tinkerglass-Control, X-Tinkerglass-Control-Token\r\n"
                                "Access-Control-Max-Age: 600\r\n";
            char out[PORTAL_OUT_MAX];
            size_t n = build_response_extra(out, sizeof out, "200 OK", "text/plain", NULL, r->origin, extra, "", 0);
            if (n) send_out(fd, out, n);
            break;
        }
        control_request_t cr = {
            .method = r->method, .target = r->target, .origin = r->origin, .hosted = hosted, .cookie = hosted ? NULL : r->cookie,
            .control_header = r->control, .token_header = r->token, .body = body, .body_len = body_len,
            .declared_length = r->content_length, .peer = peer->sin_addr, .o = o,
        };
        control_reply_t reply;
        control_handle(control, &cr, &reply);
        if (reply.len && reply.status && reply.type) {
            char out[PORTAL_OUT_MAX];
            size_t n = build_response_extra(out, sizeof out, reply.status, reply.type, NULL, hosted ? r->origin : NULL,
                                            hosted ? NULL : reply.extra, reply.body, reply.len);
            if (n) send_out(fd, out, n);
            else respond(fd, "500 Internal Server Error", "text/plain", NULL, "too long\n", 9);
        } else {
            respond(fd, "500 Internal Server Error", "text/plain", NULL, "too long\n", 9);
        }
        break;
    }
    case PORTAL_ANSWER_NOT_FOUND:
    default:
        respond(fd, "404 Not Found", "text/plain", origin, "not found\n", 10);
        break;
    }
}

/* ---- connections -------------------------------------------------------------------------- */

static void conn_close(conn_t *c) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
}

/* the end of the request head's blank line, or 0 while it is incomplete */
static size_t head_end(const char *head, size_t used) {
    for (size_t i = 0; i + 1 < used; i++) {
        if (head[i] == '\n' && head[i + 1] == '\n') return i + 2;
        if (head[i] == '\n' && i + 2 < used && head[i + 1] == '\r' && head[i + 2] == '\n') return i + 3;
    }
    return 0;
}

static void serve_conn(conn_t *c, const char *body, size_t body_len, const portal_opts_t *o, released_t *released,
                       control_state_t *control) {
    serve_request(c->fd, &c->req, body, body_len, &c->peer, o, released, control);
    shutdown(c->fd, SHUT_WR);
    char drain[256];
    if (read(c->fd, drain, sizeof drain) < 0) {}
    conn_close(c);
}

/* Reads what is there; answers once the head (and a control API's small body) is whole. A head over
 * PORTAL_HEAD_MAX, a client that stops (conn_t.deadline) or one that hangs up is closed with no answer. */
static void conn_read(conn_t *c, const portal_opts_t *o, released_t *released, control_state_t *control) {
    if (c->head_done) {
        size_t want = c->body_target - c->body_have;
        ssize_t r = read(c->fd, c->body + c->body_have, want);
        if (r < 0 && (errno == EINTR || errno == EAGAIN)) return;
        if (r <= 0) { conn_close(c); return; }
        c->body_have += (size_t)r;
        if (c->body_have >= c->body_target) {
            c->body_have = c->body_target;
            c->body[c->body_have] = 0;
            serve_conn(c, c->body, c->body_have, o, released, control);
        }
        return;
    }
    ssize_t r = read(c->fd, c->head + c->used, sizeof c->head - c->used);
    if (r < 0 && (errno == EINTR || errno == EAGAIN)) return;
    if (r <= 0) {
        conn_close(c);
        return;
    }
    c->used += (size_t)r;
    size_t end = head_end(c->head, c->used);
    if (!end) {
        if (c->used >= sizeof c->head) conn_close(c);
        return;
    }
    if (memchr(c->head, 0, end) || parse_head(c->head, end, &c->req)) {
        respond(c->fd, "400 Bad Request", "text/plain", NULL, "bad request\n", 12);
        shutdown(c->fd, SHUT_WR);
        conn_close(c);
        return;
    }
    if (!c->req.have_host) copy_to(c->req.host, sizeof c->req.host, o->address);
    int want_body = !strcmp(c->req.method, "POST") && !strncmp(c->req.target, "/control/api/", 13) &&
                    c->req.content_length > 0 && c->req.content_length <= PORTAL_REQ_BODY_MAX;
    if (!want_body) {
        serve_conn(c, NULL, 0, o, released, control);
        return;
    }
    c->head_done = 1;
    c->body_target = (size_t)c->req.content_length;
    c->body_have = 0;
    size_t extra = c->used > end ? c->used - end : 0;
    if (extra > c->body_target) extra = c->body_target;
    if (extra) {
        memcpy(c->body, c->head + end, extra);
        c->body_have = extra;
    }
    if (c->body_have >= c->body_target) {
        c->body[c->body_have] = 0;
        serve_conn(c, c->body, c->body_have, o, released, control);
    }
}

static void accept_all(int tcp, conn_t *conns) {
    for (int guard = 0; guard < PORTAL_CONNS_MAX; guard++) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        int fd = accept4(tcp, (struct sockaddr *)&peer, &plen, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) return;
        conn_t *slot = NULL;
        for (int i = 0; i < PORTAL_CONNS_MAX && !slot; i++)
            if (conns[i].fd < 0) slot = &conns[i];
        if (!slot) {
            close(fd);
            continue;
        }
        slot->fd = fd;
        slot->used = 0;
        slot->head_done = 0;
        slot->body_target = slot->body_have = 0;
        slot->peer = peer;
        slot->deadline = now_ms() + PORTAL_HEAD_MS;
    }
}

/* ---- DNS ---------------------------------------------------------------------------------- */

/* A per-second limit on answers: portal_dns_per_s in any one second, more are dropped. */
static int dns_allowed(void) {
    static long long win;
    static int count;
    long long now = now_ms() / 1000;
    if (now != win) {
        win = now;
        count = 0;
    }
    return count < TG_NETWORK_PORTAL_DNS_PER_S && ++count;
}

static void serve_dns(int fd, const unsigned char ip[4]) {
    unsigned char in[4096], out[512];
    struct sockaddr_in peer;
    socklen_t plen = sizeof peer;
    ssize_t n = recvfrom(fd, in, sizeof in, MSG_DONTWAIT, (struct sockaddr *)&peer, &plen);
    if (n <= 0 || n > 512) return;
    size_t olen = 0;
    if (dns_handle(in, (size_t)n, ip, out, sizeof out, &olen) && olen && dns_allowed())
        sendto(fd, out, olen, MSG_DONTWAIT, (struct sockaddr *)&peer, plen);
}

/* mDNS answers for the link's hostname: a multicast query gets a multicast answer on 224.0.0.251:port,
 * a QU (unicast response requested) query gets its answer back to the sender. */
static void serve_mdns(int fd, const unsigned char ip[4], int port, const char *hostname) {
    unsigned char in[1500], out[256];
    struct sockaddr_in peer;
    socklen_t plen = sizeof peer;
    ssize_t n = recvfrom(fd, in, sizeof in, MSG_DONTWAIT, (struct sockaddr *)&peer, &plen);
    if (n <= 0) return;
    size_t olen = 0;
    int unicast = 0;
    int legacy = ntohs(peer.sin_port) != port;
    int ok = mdns_handle_name(in, (size_t)n, ip, hostname, out, sizeof out, &olen, &unicast, legacy);
    if (!ok && strcmp(hostname, TG_NETWORK_PORTAL_MDNS_NAME))
        ok = mdns_handle_name(in, (size_t)n, ip, TG_NETWORK_PORTAL_MDNS_NAME, out, sizeof out, &olen, &unicast, legacy);
    if (!ok || !olen) return;
    if (unicast) {
        sendto(fd, out, olen, MSG_DONTWAIT, (struct sockaddr *)&peer, plen);
        return;
    }
    struct sockaddr_in multi = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                                 .sin_addr = { .s_addr = htonl(0xE00000FB) } };
    sendto(fd, out, olen, MSG_DONTWAIT, (struct sockaddr *)&multi, sizeof multi);
}

/* ---- the loop ----------------------------------------------------------------------------- */

static int bind_udp(const struct in_addr *address, int port) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr = *address };
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int bind_mdns(const struct in_addr *address, int port) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
#endif
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                             .sin_addr = { .s_addr = htonl(INADDR_ANY) } };
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof mreq);
    mreq.imr_multiaddr.s_addr = htonl(0xE00000FB);
    mreq.imr_interface = *address;
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof mreq) < 0 ||
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, address, sizeof *address) < 0) {
        close(fd);
        return -1;
    }
    unsigned char ttl = 255;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    return fd;
}

static int bind_tcp(const struct in_addr *address, int port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr = *address };
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, PORTAL_CONNS_MAX) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Serves until SIGTERM/SIGINT; -1 when a requested socket could not be bound (nothing is served then: the
 * network program keeps its link up, publishes no portal= and the stderr line says why). With o->detach the
 * sockets are bound first, then the process forks into the background and the parent exits 0: the exit is
 * the readiness signal the network program's runner waits for. */
int portal_run(const portal_opts_t *o) {
    struct in_addr bound;
    if (inet_pton(AF_INET, o->address, &bound) != 1 || bound.s_addr == htonl(INADDR_ANY)) {
        fprintf(stderr, "portal: %s is not a usable IPv4 address\n", o->address);
        return -1;
    }
    unsigned char ip[4];
    memcpy(ip, &bound, 4);
    int udp = -1, tcp = -1, mdns = -1;
    if (o->dns_port > 0 && (udp = bind_udp(&bound, o->dns_port)) < 0)
        fprintf(stderr, "portal: cannot bind UDP %d on %s: %s\n", o->dns_port, o->address, strerror(errno));
    if (o->http_port > 0 && (tcp = bind_tcp(&bound, o->http_port)) < 0)
        fprintf(stderr, "portal: cannot bind TCP %d on %s: %s\n", o->http_port, o->address, strerror(errno));
    if (o->mdns_port > 0 && (mdns = bind_mdns(&bound, o->mdns_port)) < 0)
        fprintf(stderr, "portal: mdns UDP %d on %s: %s\n", o->mdns_port, o->address, strerror(errno));
    if ((o->dns_port > 0 && udp < 0) || (o->http_port > 0 && tcp < 0) || (udp < 0 && tcp < 0)) {
        if (udp >= 0) close(udp);
        if (tcp >= 0) close(tcp);
        if (mdns >= 0) close(mdns);
        return -1;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    fprintf(stderr, "portal: ready on %s (http %d, dns %d)\n", o->address, o->http_port, o->dns_port);
    fflush(stderr);
    if (o->detach) {
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "portal: cannot detach: %s\n", strerror(errno));
            return -1;
        }
        if (pid > 0) _exit(0);
        setsid();
        if (chdir("/")) {}
    }

    conn_t conns[PORTAL_CONNS_MAX];
    for (int i = 0; i < PORTAL_CONNS_MAX; i++) conns[i].fd = -1;
    released_t released;
    memset(&released, 0, sizeof released);
    control_state_t control;
    control_init(&control);

    while (!g_stop) {
        struct pollfd fds[3 + PORTAL_CONNS_MAX];
        int idx[3 + PORTAL_CONNS_MAX];
        int n = 0;
        long long now = now_ms(), soonest = now + 500;
        if (udp >= 0) {
            idx[n] = -1;
            fds[n++] = (struct pollfd){ .fd = udp, .events = POLLIN };
        }
        if (tcp >= 0) {
            idx[n] = -2;
            fds[n++] = (struct pollfd){ .fd = tcp, .events = POLLIN };
        }
        if (mdns >= 0) {
            idx[n] = -3;
            fds[n++] = (struct pollfd){ .fd = mdns, .events = POLLIN };
        }
        for (int i = 0; i < PORTAL_CONNS_MAX; i++) {
            if (conns[i].fd < 0) continue;
            if (conns[i].deadline < soonest) soonest = conns[i].deadline;
            idx[n] = i;
            fds[n++] = (struct pollfd){ .fd = conns[i].fd, .events = POLLIN };
        }
        int wait = soonest > now ? (int)(soonest - now) : 0;
        int r = poll(fds, (nfds_t)n, wait);
        if (r < 0 && errno != EINTR) break;
        if (r > 0)
            for (int i = 0; i < n; i++) {
                if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                if (idx[i] == -1) serve_dns(udp, ip);
                else if (idx[i] == -2) accept_all(tcp, conns);
                else if (idx[i] == -3) serve_mdns(mdns, ip, o->mdns_port, o->hostname);
                else conn_read(&conns[idx[i]], o, &released, &control);
            }
        now = now_ms();
        for (int i = 0; i < PORTAL_CONNS_MAX; i++)
            if (conns[i].fd >= 0 && conns[i].deadline <= now) conn_close(&conns[i]);
#ifdef TG_PORTAL_HOST_TEST
        if (!getenv("TG_PORTAL_TICK_OFF"))
#endif
            control_tick(&control, o);
    }
    for (int i = 0; i < PORTAL_CONNS_MAX; i++) conn_close(&conns[i]);
    if (udp >= 0) close(udp);
    if (tcp >= 0) close(tcp);
    if (mdns >= 0) close(mdns);
    return 0;
}

/* ---- start-up ----------------------------------------------------------------------------- */

/* address=, mode=ap|join, port=, dns=<udp port>|0, run= (the run root, run/<mod>/portal),
 * config= (the network mod's config file the control PIN is read from), data= (its data dir: the
 * remembered browsers' file) */
#ifndef TG_PORTAL_HOST_TEST
#define PORTAL_DNS_PORT 53

static int opts_read(const char *path, portal_opts_t *o) {
    char text[1024], v[64];
    memset(o, 0, sizeof *o);
    copy_to(o->address, sizeof o->address, TG_WIFI_AP_ADDRESS);
    o->http_port = TG_NETWORK_PORTAL_PORT;
    copy_to(o->run, sizeof o->run, TG_PATH_RUN);
    copy_to(o->config, sizeof o->config, TG_PATH_CONFIG "/" TG_NETWORK_MOD ".conf");
    copy_to(o->menu, sizeof o->menu, TG_PATH_CURRENT "/" TG_FILE_MENU);
    copy_to(o->input_dir, sizeof o->input_dir, TG_PATH_INPUT_DIR);
    copy_to(o->settings, sizeof o->settings, TG_PATH_CURRENT "/" TG_FILE_SETTINGS);
    copy_to(o->system_log, sizeof o->system_log, TG_PATH_BLACKBOX_LOG);
    copy_to(o->gui, sizeof o->gui, TG_PATH_CURRENT "/" TG_NETWORK_GUI_ASSET);
    copy_to(o->data, sizeof o->data, TG_PATH_DATA "/" TG_NETWORK_MOD);
    copy_to(o->index, sizeof o->index, TG_PATH_CURRENT "/" TG_FILE_INDEX);
    copy_to(o->hostname, sizeof o->hostname, TG_NETWORK_PORTAL_MDNS_NAME);
    if (read_file(path, text, sizeof text) < 0) return -1;
    if (cfg_value(text, "address", v, sizeof v) && strlen(v) < sizeof o->address) copy_to(o->address, sizeof o->address, v);
    o->mode_ap = !cfg_value(text, "mode", v, sizeof v) || strcmp(v, "join") != 0;
    if (cfg_value(text, "port", v, sizeof v)) {
        long long port = number(v);
        o->http_port = port >= 1 && port <= 65535 ? (int)port : 0;
    }
    o->dns_port = o->mode_ap ? PORTAL_DNS_PORT : 0;
    if (cfg_value(text, "dns", v, sizeof v)) {
        long long port = number(v);
        o->dns_port = port >= 1 && port <= 65535 && o->mode_ap ? (int)port : 0;
    }
    o->mdns_port = TG_NETWORK_PORTAL_MDNS_PORT;
    if (cfg_value(text, "mdns", v, sizeof v)) {
        long long port = number(v);
        o->mdns_port = port >= 1 && port <= 65535 ? (int)port : 0;
    }
    if (cfg_value(text, "run", v, sizeof v) && *v) copy_to(o->run, sizeof o->run, v);
    if (cfg_value(text, "config", v, sizeof v) && *v) {
        if (strlen(v) >= sizeof o->config) return -1;
        copy_to(o->config, sizeof o->config, v);
    }
    if (cfg_value(text, "menu", v, sizeof v) && *v) {
        if (strlen(v) >= sizeof o->menu) return -1;
        copy_to(o->menu, sizeof o->menu, v);
    }
    if (cfg_value(text, "input_dir", v, sizeof v) && *v) copy_to(o->input_dir, sizeof o->input_dir, v);
    if (cfg_value(text, "settings", v, sizeof v) && *v) copy_to(o->settings, sizeof o->settings, v);
    if (cfg_value(text, "system_log", v, sizeof v) && *v) copy_to(o->system_log, sizeof o->system_log, v);
    if (cfg_value(text, "gui", v, sizeof v) && *v) copy_to(o->gui, sizeof o->gui, v);
    if (cfg_value(text, "data", v, sizeof v) && *v) copy_to(o->data, sizeof o->data, v);
    if (cfg_value(text, "index", v, sizeof v) && *v) copy_to(o->index, sizeof o->index, v);
    if (cfg_value(text, "id", v, sizeof v) && *v) {
        size_t n = strlen(v);
        int ok = n >= 1 && n <= 16;
        for (size_t i = 0; ok && i < n; i++)
            if (!((v[i] >= 'a' && v[i] <= 'z') || (v[i] >= '0' && v[i] <= '9'))) ok = 0;
        if (ok) {
            copy_to(o->id, sizeof o->id, v);
            snprintf(o->hostname, sizeof o->hostname, "tinkerglass-%.16s.local", o->id);
        }
    }
    o->detach = 1;
    return 0;
}

int main(int argc, char **argv) {
    portal_opts_t o;
    if (argc != 2) {
        fprintf(stderr, "usage: network_portal <config>\n");
        return 2;
    }
    if (opts_read(argv[1], &o)) {
        fprintf(stderr, "portal: cannot read %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    return portal_run(&o) == 0 ? 0 : 1;
}
#endif
