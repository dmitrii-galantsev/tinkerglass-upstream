// SPDX-License-Identifier: AGPL-3.0-or-later
/* network_portal: port 80's landing page, /api/services, /release and, in hotspot mode, DNS for the OS
 * connectivity probes (Screen Cast plan, section 3). One process, one poll loop, two sockets; both bound
 * to the link's address only. It writes no file (its config is written by the network program) and never
 * answers 204 to an Android probe: a validated Wi-Fi without a gateway would cut the phone's internet. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "dns.h"
#include "policy.h"
#include "portal.h"
#include "tg_contract.h"

#define PORTAL_REQS_MAX 8
#define PORTAL_HEAD_MAX 2048
#define PORTAL_HEAD_MS 2000
#define PORTAL_BODY_MAX 4096
#define PORTAL_RELEASED_MAX TG_NETWORK_PORTAL_RELEASED_MAX

typedef struct {
    char id[24];                    /* the mod directory under the run root */
    char title[48];
    int port;
    char path[64];
} portal_reg_t;

static volatile sig_atomic_t g_stop;
static void on_term(int sig) { (void)sig; g_stop = 1; }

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

static long long number(const char *s) {
    char *end;
    long long v = strtoll(s, &end, 10);
    return *s && !*end ? v : -1;
}

/* The writer's start time (field 22 of /proc/<pid>/stat); 0 when it is gone or a zombie. */
static unsigned long long proc_start(const char *root, long pid) {
    char p[320], b[1024];
    snprintf(p, sizeof p, "%s/proc/%ld/stat", root, pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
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

static int read_file(const char *path, char *buf, size_t n) {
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

/* Text that is put into HTML or JSON as it is: printable ASCII without the markup characters. A
 * registration is written by a mod, not a client, but the portal is the one that renders it. */
static int safe_text(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7f || *p == '"' || *p == '\\' || *p == '<' || *p == '>' || *p == '&') return 0;
    return 1;
}

/* One registration file: pid/start prove the writer, title/port/path describe what it serves.
 * Anything incomplete or out of range is ignored, as is a file whose writer is gone. */
static int reg_read(const char *path, const char *root, const char *id, portal_reg_t *reg) {
    char text[1024], v[64];
    if (read_file(path, text, sizeof text) < 0) return 0;
    memset(reg, 0, sizeof *reg);
    snprintf(reg->id, sizeof reg->id, "%.*s", (int)sizeof reg->id - 1, id);
    if (!cfg_value(text, "pid", v, sizeof v)) return 0;
    long long pid = number(v);
    if (pid <= 1) return 0;
    if (!cfg_value(text, "start", v, sizeof v)) return 0;
    unsigned long long start = strtoull(v, NULL, 10);
    if (!start || proc_start(root, (long)pid) != start) return 0;
    if (!cfg_value(text, "title", v, sizeof v) || !*v || !safe_text(v)) return 0;
    snprintf(reg->title, sizeof reg->title, "%.*s", (int)sizeof reg->title - 1, v);
    if (!cfg_value(text, "port", v, sizeof v)) return 0;
    long long port = number(v);
    if (port < 1 || port > 65535) return 0;
    reg->port = (int)port;
    if (!cfg_value(text, "path", v, sizeof v) || v[0] != '/' || !safe_text(v)) return 0;
    snprintf(reg->path, sizeof reg->path, "%.*s", (int)sizeof reg->path - 1, v);
    return 1;
}

/* run/<mod>/portal of every live writer, in directory order. */
static int regs_read(const char *run, const char *root, portal_reg_t *out, int max) {
    DIR *d = opendir(run);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while (n < max && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[1024];
        snprintf(p, sizeof p, "%s/%s/" TG_FILE_PORTAL_ENTRY, run, e->d_name);
        portal_reg_t reg;
        if (reg_read(p, root, e->d_name, &reg)) out[n++] = reg;
    }
    closedir(d);
    return n;
}

/* ---- HTTP --------------------------------------------------------------------------------- */

static int write_all(int fd, const void *data, size_t n) {
    const char *p = data;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int header(const char *origin) {
    if (!origin || !*origin) return 0;
    if (!strncmp(origin, "https://", 8)) return 1;
    if (!strncmp(origin, "http://localhost", 16) || !strncmp(origin, "http://127.0.0.1", 17)) return 1;
    return 0;
}

static int send_response(int fd, const char *status, const char *type, const char *origin, const char *body, size_t len) {
    char head[1024];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\nConnection: close\r\n",
                     status, type, len);
    if (n < 0 || (size_t)n >= sizeof head) return -1;
    if (header(origin)) {
        int k = snprintf(head + n, sizeof head - (size_t)n, "Access-Control-Allow-Origin: %s\r\nVary: Origin\r\n", origin);
        if (k < 0 || (size_t)k >= sizeof head - (size_t)n) return -1;
        n += k;
    }
    int k = snprintf(head + n, sizeof head - (size_t)n, "\r\n");
    if (k < 0) return -1;
    n += k;
    return write_all(fd, head, (size_t)n) || write_all(fd, body, len);
}

static int send_redirect(int fd, const char *address, int port, const char *path) {
    char body[256], loc[320];
    if (port == TG_NETWORK_PORTAL_PORT || port <= 0) snprintf(loc, sizeof loc, "http://%s%s", address, path);
    else snprintf(loc, sizeof loc, "http://%s:%d%s", address, port, path);
    int n = snprintf(body, sizeof body, "Moved to <a href=\"%s\">%s</a>\n", loc, loc);
    char head[1024];
    int h = snprintf(head, sizeof head,
                     "HTTP/1.1 302 Found\r\nLocation: %s\r\nContent-Type: text/html; charset=utf-8\r\n"
                     "Content-Length: %d\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", loc, n);
    if (h < 0 || (size_t)h >= sizeof head) return -1;
    return write_all(fd, head, (size_t)h) || write_all(fd, body, (size_t)n);
}

static const char APPLE_PAGE[] =
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>Success</title></head>"
    "<body style=\"font-family:sans-serif;text-align:center;margin-top:20vh\"><h1>Success</h1>"
    "<p>You may close this window.</p></body></html>\n";

static const char LANDING_PAGE[] =
    "<!doctype html><html><head><meta charset=\"utf-8\"><meta http-equiv=\"refresh\" content=\"3\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>Tinkerglass</title>"
    "<style>body{background:#111;color:#eee;font-family:sans-serif;text-align:center;margin-top:20vh}"
    "a{color:#8cf}</style></head><body>"
    "<h1>Tinkerglass</h1><p>Nothing is on yet. Switch an app on: More, Tinkerglass, Apps.</p>"
    "<p style=\"font-size:small;color:#888\">This page reloads every 3 seconds.</p></body></html>\n";

/* The list page: the landing text, then one link per live registration. */
static size_t list_page(char *buf, size_t n, const char *address, const portal_reg_t *regs, int count) {
    size_t at = 0;
    int k = snprintf(buf, n,
                     "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                     "<title>Tinkerglass</title><style>body{background:#111;color:#eee;font-family:sans-serif;text-align:center;margin-top:15vh}"
                     "a{color:#8cf;display:block;margin:12px}</style></head><body><h1>Tinkerglass</h1>");
    if (k < 0) return 0;
    at = (size_t)k;
    for (int i = 0; i < count && at < n; i++) {
        k = snprintf(buf + at, n - at, "<a href=\"http://%s:%d%s\">%s</a>", address, regs[i].port, regs[i].path, regs[i].title);
        if (k < 0 || (size_t)k >= n - at) break;
        at += (size_t)k;
    }
    if (at < n) {
        k = snprintf(buf + at, n - at, "</body></html>\n");
        if (k > 0) at += (size_t)k;
    }
    return at < n ? at : 0;
}

static size_t services_json(char *buf, size_t n, const portal_opts_t *o, const portal_reg_t *regs, int count) {
    size_t at = 0;
    int k = snprintf(buf, n, "{\"name\":\"tinkerglass\",\"address\":\"%s\",\"mode\":\"%s\",\"services\":[",
                     o->address, o->mode_ap ? "ap" : "join");
    if (k < 0) return 0;
    at = (size_t)k;
    for (int i = 0; i < count && at < n; i++) {
        k = snprintf(buf + at, n - at,
                     "%s{\"id\":\"%s\",\"title\":\"%s\",\"port\":%d,\"path\":\"%s\"}",
                     i ? "," : "", regs[i].id, regs[i].title, regs[i].port, regs[i].path);
        if (k < 0 || (size_t)k >= n - at) return 0;
        at += (size_t)k;
    }
    if (at < n) {
        k = snprintf(buf + at, n - at, "]}\n");
        if (k <= 0) return 0;
        at += (size_t)k;
    }
    return at < n ? at : 0;
}

static int released_has(const struct in_addr *list, int n, const struct in_addr *a) {
    for (int i = 0; i < n; i++)
        if (list[i].s_addr == a->s_addr) return 1;
    return 0;
}

/* One request. peer: who asked, for /release. */
static void serve_request(int fd, const struct sockaddr_in *peer, const portal_opts_t *o) {
    char head[PORTAL_HEAD_MAX];
    size_t used = 0;
    while (used + 1 < sizeof head) {
        ssize_t r = read(fd, head + used, sizeof head - 1 - used);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return;
        used += (size_t)r;
        head[used] = 0;
        if (strstr(head, "\r\n\r\n") || strstr(head, "\n\n")) break;
    }
    head[used] = 0;
    char method[16] = "", target[512] = "", host[256] = "", agent[128] = "", origin[256] = "";
    if (sscanf(head, "%15s %511s", method, target) != 2) return;
    const char *p = strstr(head, "\r\n");
    while (p) {
        p += 2;
        if (!strncmp(p, "Host:", 5)) {
            const char *v = p + 5;
            while (*v == ' ') v++;
            snprintf(host, sizeof host, "%.*s", (int)strcspn(v, "\r\n"), v);
        } else if (!strncmp(p, "User-Agent:", 11)) {
            const char *v = p + 11;
            while (*v == ' ') v++;
            snprintf(agent, sizeof agent, "%.*s", (int)strcspn(v, "\r\n"), v);
        } else if (!strncmp(p, "Origin:", 7)) {
            const char *v = p + 7;
            while (*v == ' ') v++;
            snprintf(origin, sizeof origin, "%.*s", (int)strcspn(v, "\r\n"), v);
        }
        p = strstr(p, "\r\n");
    }
    if (!host[0]) snprintf(host, sizeof host, "%s", o->address);

    portal_reg_t regs[PORTAL_REQS_MAX];
    int count = regs_read(o->run, o->root, regs, PORTAL_REQS_MAX);
    static struct in_addr released[PORTAL_RELEASED_MAX];
    static int nreleased;
    int is_released = released_has(released, nreleased, &peer->sin_addr);
    portal_answer_t a;
    portal_policy(method, host, agent, target, o->address, is_released, count, &a);
    switch (a.kind) {
    case PORTAL_ANSWER_METHOD:
        send_response(fd, "405 Method Not Allowed", "text/plain", NULL, "only GET\n", 9);
        break;
    case PORTAL_ANSWER_APPLE:
        send_response(fd, "200 OK", "text/html; charset=utf-8", NULL, APPLE_PAGE, sizeof APPLE_PAGE - 1);
        break;
    case PORTAL_ANSWER_REDIRECT:
        send_redirect(fd, o->address, TG_NETWORK_PORTAL_PORT, "/");
        break;
    case PORTAL_ANSWER_SERVICE:
        send_redirect(fd, o->address, regs[a.registration].port, regs[a.registration].path);
        break;
    case PORTAL_ANSWER_LIST: {
        char body[PORTAL_BODY_MAX];
        size_t n = list_page(body, sizeof body, o->address, regs, count);
        send_response(fd, "200 OK", "text/html; charset=utf-8", NULL, body, n);
        break;
    }
    case PORTAL_ANSWER_LANDING:
        send_response(fd, "200 OK", "text/html; charset=utf-8", NULL, LANDING_PAGE, sizeof LANDING_PAGE - 1);
        break;
    case PORTAL_ANSWER_SERVICES: {
        char body[PORTAL_BODY_MAX];
        size_t n = services_json(body, sizeof body, o, regs, count);
        send_response(fd, "200 OK", "application/json", origin, body, n);
        break;
    }
    case PORTAL_ANSWER_RELEASE:
        if (!is_released && nreleased < PORTAL_RELEASED_MAX) released[nreleased++] = peer->sin_addr;
        send_response(fd, "204 No Content", "text/plain", NULL, "", 0);
        break;
    case PORTAL_ANSWER_NOT_FOUND:
    default:
        send_response(fd, "404 Not Found", "text/plain", NULL, "not found\n", 10);
        break;
    }
}

/* ---- DNS ---------------------------------------------------------------------------------- */

/* A per-second rate limit: wifi.portal_dns_per_s answers in any one second. More is dropped. */
static int dns_allowed(void) {
    static long long win;
    static int count;
    long long now = (long long)time(NULL);
    if (now != win) {
        win = now;
        count = 0;
    }
    return ++count <= TG_NETWORK_PORTAL_DNS_PER_S;
}

static void serve_dns(int fd, const unsigned char ip[4]) {
    unsigned char in[4096], out[512];
    struct sockaddr_in peer;
    socklen_t plen = sizeof peer;
    ssize_t n = recvfrom(fd, in, sizeof in, 0, (struct sockaddr *)&peer, &plen);
    if (n <= 0 || n > 512 || !dns_allowed()) return;
    size_t olen = 0;
    if (dns_handle(in, (size_t)n, ip, out, sizeof out, &olen) && olen)
        sendto(fd, out, olen, 0, (struct sockaddr *)&peer, plen);
}

/* ---- the loop ----------------------------------------------------------------------------- */

static int bind_udp(const char *address, int port) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    if (inet_pton(AF_INET, address, &a.sin_addr) != 1 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int bind_tcp(const char *address, int port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    if (inet_pton(AF_INET, address, &a.sin_addr) != 1 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 8) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Serves until SIGTERM/SIGINT; -1 when neither socket could be bound. A failed bind alone is not
 * fatal: the network program keeps its link up and the log says why. */
int portal_run(const portal_opts_t *o) {
    unsigned char ip[4];
    if (inet_pton(AF_INET, o->address, ip) != 1) {
        fprintf(stderr, "portal: %s is not an IPv4 address\n", o->address);
        return -1;
    }
    int udp = o->dns_port > 0 ? bind_udp(o->address, o->dns_port) : -1;
    if (o->dns_port > 0 && udp < 0) fprintf(stderr, "portal: cannot bind UDP %d on %s: %s\n", o->dns_port, o->address, strerror(errno));
    int tcp = o->http_port > 0 ? bind_tcp(o->address, o->http_port) : -1;
    if (o->http_port > 0 && tcp < 0) fprintf(stderr, "portal: cannot bind TCP %d on %s: %s\n", o->http_port, o->address, strerror(errno));
    if (udp < 0 && tcp < 0) return -1;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    fprintf(stderr, "portal: ready on %s (http %d, dns %d)\n", o->address, o->http_port, o->dns_port);
    fflush(stderr);

    while (!g_stop) {
        struct pollfd fds[2];
        int n = 0;
        if (udp >= 0) fds[n++] = (struct pollfd){ .fd = udp, .events = POLLIN };
        if (tcp >= 0) fds[n++] = (struct pollfd){ .fd = tcp, .events = POLLIN };
        int r = poll(fds, (nfds_t)n, 500);
        if (r < 0 && errno != EINTR) break;
        if (r <= 0) continue;
        for (int i = 0; i < n; i++) {
            if (!(fds[i].revents & POLLIN)) continue;
            if (fds[i].fd == udp) serve_dns(udp, ip);
            else {
                struct sockaddr_in peer;
                socklen_t plen = sizeof peer;
                int c = accept(tcp, (struct sockaddr *)&peer, &plen);
                if (c < 0) continue;
                struct timeval tv = { PORTAL_HEAD_MS / 1000, (PORTAL_HEAD_MS % 1000) * 1000 };
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
                setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
                serve_request(c, &peer, o);
                close(c);
            }
        }
    }
    if (udp >= 0) close(udp);
    if (tcp >= 0) close(tcp);
    return 0;
}

/* ---- start-up ----------------------------------------------------------------------------- */

/* address=, mode=ap|join, port=, dns=0|1, run=, root= (host tests only) */
#ifndef TG_PORTAL_HOST_TEST
static int opts_read(const char *path, portal_opts_t *o) {
    char text[1024], v[64];
    memset(o, 0, sizeof *o);
    snprintf(o->address, sizeof o->address, "%s", TG_WIFI_AP_ADDRESS);
    o->http_port = TG_NETWORK_PORTAL_PORT;
    snprintf(o->run, sizeof o->run, "%s", TG_PATH_RUN);
    if (read_file(path, text, sizeof text) < 0) return -1;
    if (cfg_value(text, "address", v, sizeof v)) snprintf(o->address, sizeof o->address, "%s", v);
    if (cfg_value(text, "mode", v, sizeof v)) o->mode_ap = strcmp(v, "join") != 0;
    else o->mode_ap = 1;
    if (cfg_value(text, "port", v, sizeof v)) {
        long long port = number(v);
        o->http_port = port >= 1 && port <= 65535 ? (int)port : 0;
    }
    if (cfg_value(text, "dns", v, sizeof v)) o->dns_port = !strcmp(v, "0") || !strcmp(v, "off") ? 0 : 53;
    else o->dns_port = o->mode_ap ? 53 : 0;
    if (cfg_value(text, "run", v, sizeof v)) snprintf(o->run, sizeof o->run, "%s", v);
    if (cfg_value(text, "root", v, sizeof v)) snprintf(o->root, sizeof o->root, "%s", v);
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
