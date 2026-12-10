// SPDX-License-Identifier: AGPL-3.0-or-later
/* http_driver — the bridge's HTTP listener (../bridge/http.c) on loopback, against a fake fan-out:
 * the plan's endpoint table, the CORS rule, the Host check, the head limits, the two streams as
 * wire records and as Annex B, the refusals, the connection slots and the portal registration. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define main http_main
#include "../bridge/http.c"
#undef main

#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* ---- what the bridge provides --------------------------------------------------------------- */

uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static volatile int g_stop;
int stopping(void) { return g_stop; }

const char *tmp_path(const char *name) {
    static char buf[512];
    const char *d = getenv("TG_RUN_DIR");
    snprintf(buf, sizeof buf, "%s/%s", d && *d ? d : TG_PATH_RUN, name);
    return buf;
}

int io_write(io_t *io, const void *data, size_t n) {
    const uint8_t *p = data;
    while (n) {
        if (io->fd < 0 || io->broken) return -1;
        ssize_t w = send(io->fd, p, n, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w > 0) { p += w; n -= (size_t)w; continue; }
        if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -1;
        struct pollfd pf = { io->fd, POLLOUT, 0 };
        if (poll(&pf, 1, 2000) <= 0) return -1;
    }
    return 0;
}

static int g_test_port;

typedef struct { int fd; conn_fn fn; } listen_arg_t;

static void *listen_thread(void *p) {
    listen_arg_t *a = p;
    for (;;) {
        struct pollfd pf = { a->fd, POLLIN, 0 };
        if (poll(&pf, 1, 500) < 0 && errno != EINTR) break;
        if (!(pf.revents & POLLIN)) continue;
        int fd = net_accept(a->fd);
        if (fd < 0) continue;
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        char addr[INET_ADDRSTRLEN] = "";
        if (getpeername(fd, (struct sockaddr *)&peer, &plen) == 0 && peer.sin_family == AF_INET)
            inet_ntop(AF_INET, &peer.sin_addr, addr, sizeof addr);
        a->fn(fd, addr);
    }
    return NULL;
}

void bridge_listen(const char *conf_key, int default_port, conn_fn fn) {
    (void)conf_key;
    (void)default_port;
    char why[200];
    int fd = net_listen("127.0.0.1", g_test_port, why, sizeof why);
    if (fd < 0) {
        printf("FAILED bridge_listen: %s\n", why);
        exit(1);
    }
    static listen_arg_t arg;
    arg.fd = fd;
    arg.fn = fn;
    static pthread_t t;
    pthread_create(&t, NULL, listen_thread, &arg);
    pthread_detach(t);
}

/* ---- the fake fan-out ------------------------------------------------------------------------ */

struct cast_viewer { int unused; };

static int g_refuse;
static char g_refuse_why[200];
static cast_peer g_peers[8];
static int g_peer_n;
static int g_frames;            /* frames still to hand out; then cast_next idles */
static uint32_t g_seq;
static int g_end;
static char g_end_why[100] = "the bridge was stopped";
static uint64_t g_callbacks;

cast_viewer *cast_join(const char *kind, const char *addr, uint32_t pixfmt, int scale, int fps, char *why, size_t n) {
    (void)kind;
    (void)addr;
    (void)pixfmt;
    (void)scale;
    (void)fps;
    if (g_refuse) {
        snprintf(why, n, "%s", g_refuse_why);
        return NULL;
    }
    cast_viewer *v = calloc(1, sizeof *v);
    g_seq = 0;
    return v;
}

int cast_next(cast_viewer *v, cast_frame **out, int ms) {
    (void)v;
    *out = NULL;
    if (g_end) return -1;
    if (g_frames <= 0) {
        usleep((useconds_t)(ms < 20 ? ms : 20) * 1000);
        return 0;
    }
    g_frames--;
    usleep(5000);
    static const uint8_t key[] = { 0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1f };
    static const uint8_t slice[] = { 0, 0, 0, 1, 0x41, 1, 2, 3 };
    int is_key = g_seq == 0;
    size_t n = is_key ? sizeof key : sizeof slice;
    cast_frame *f = malloc(sizeof *f + n);
    if (!f) return -1;
    atomic_store(&f->refs, 1);
    f->pts_us = now_us();
    f->seq = g_seq++;
    f->key = is_key;
    f->w = 0;
    f->h = 0;
    f->n = n;
    memcpy(f->data, is_key ? key : slice, n);
    *out = f;
    return 1;
}

void cast_unref(cast_frame *f) { free(f); }
void cast_restart(cast_viewer *v) { (void)v; }
void cast_leave(cast_viewer *v) { free(v); }
void cast_info(const cast_viewer *v, int *w, int *h, int *fps) {
    (void)v;
    if (w) *w = 1920;
    if (h) *h = 1080;
    if (fps) *fps = 60;
}
const char *cast_why(const cast_viewer *v) {
    (void)v;
    return g_end_why;
}
void cast_counters(cast_viewer *v, lv_counters_t *c) {
    (void)v;
    memset(c, 0, sizeof *c);
    c->callbacks = ++g_callbacks;
    c->queue = 0;
    c->t = now_us();
}
int cast_peers(cast_peer *out, int max) {
    int n = g_peer_n < max ? g_peer_n : max;
    memcpy(out, g_peers, (size_t)n * sizeof *out);
    return n;
}

/* ---- the client side ------------------------------------------------------------------------- */

static int free_port(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(s, (struct sockaddr *)&a, sizeof a) == 0);
    socklen_t n = sizeof a;
    CHECK(getsockname(s, (struct sockaddr *)&a, &n) == 0);
    close(s);
    return ntohs(a.sin_port);
}

static int client(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)g_test_port);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        printf("FAILED connect: %s\n", strerror(errno));
        exit(1);
    }
    return fd;
}

static void send_all(int fd, const void *p, size_t n) {
    const char *c = p;
    while (n) {
        ssize_t w = send(fd, c, n, MSG_NOSIGNAL);
        CHECK(w > 0);
        c += w;
        n -= (size_t)w;
    }
}

/* what arrived within ms, from now until the server closes or ms passes without a byte */
static size_t drain(int fd, char *b, size_t cap, int ms) {
    size_t n = 0;
    int wait = ms;
    while (n < cap - 1) {
        struct pollfd pf = { fd, POLLIN, 0 };
        int r = poll(&pf, 1, wait);
        if (r <= 0) break;
        ssize_t got = recv(fd, b + n, cap - 1 - n, 0);
        if (got <= 0) break;
        n += (size_t)got;
        wait = 150;
    }
    b[n] = 0;
    return n;
}

/* one request/answer; the client closes after the server's answer */
static size_t ask(const char *request, char *out, size_t cap) {
    int fd = client();
    send_all(fd, request, strlen(request));
    size_t n = drain(fd, out, cap, 3000);
    close(fd);
    return n;
}

static const char *body_of(const char *resp) {
    const char *b = strstr(resp, "\r\n\r\n");
    return b ? b + 4 : "";
}

static int status_of(const char *resp) {
    int code = 0;
    return sscanf(resp, "HTTP/1.1 %d", &code) == 1 ? code : 0;
}

static char *request(const char *method, const char *target) {
    static char buf[512];
    snprintf(buf, sizeof buf, "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n\r\n", method, target, g_test_port);
    return buf;
}

/* ---- the records ----------------------------------------------------------------------------- */

static uint32_t be32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return ntohl(v);
}

typedef struct {
    int records, frames, keys, done;
    int first_key;
    char done_text[200];
    int info_w, info_h, info_fps, info_nonce;
} parsed_t;

static int parse_wire(const char *body, size_t n, parsed_t *p) {
    memset(p, 0, sizeof *p);
    size_t at = 0;
    while (at + 8 <= n) {
        const uint8_t *r = (const uint8_t *)body + at;
        uint32_t len = be32(r);
        if (len < 4 || at + 4 + len > n) return -1;
        const char *tag = body + at + 4;
        const uint8_t *d = r + 8;
        size_t dn = len - 4;
        p->records++;
        if (!memcmp(tag, "INFO", 4) && dn >= 24) {
            p->info_nonce = (int)be32(d + 4);
            p->info_w = (int)be32(d + 8);
            p->info_h = (int)be32(d + 12);
            p->info_fps = (int)be32(d + 16);
        } else if (!memcmp(tag, "FRAM", 4) && dn > 12) {
            if (!p->frames) {
                const uint8_t *au = d + 12;
                p->first_key = dn >= 16 && au[0] == 0 && au[1] == 0 && au[2] == 0 && au[3] == 1 && au[4] == 0x67;
            }
            p->frames++;
        } else if (!memcmp(tag, "STAT", 4) && dn >= 52) {
            /* counters only */
        } else if (!memcmp(tag, "DONE", 4)) {
            size_t k = dn < sizeof p->done_text - 1 ? dn : sizeof p->done_text - 1;
            memcpy(p->done_text, d, k);
            p->done_text[k] = 0;
            p->done = 1;
        }
        at += 4 + len;
    }
    return 0;
}

/* ---- the tests ------------------------------------------------------------------------------- */

static void t_basic(void) {
    char resp[8192];
    size_t n;
    CHECK(ask(request("GET", "/api/ping?t=42"), resp, sizeof resp) > 0);
    CHECK(status_of(resp) == 200);
    CHECK(strstr(resp, "Content-Type: application/json\r\n"));
    CHECK(strstr(resp, "Cache-Control: no-store\r\n"));
    CHECK(strstr(resp, "X-Content-Type-Options: nosniff\r\n"));
    CHECK(strstr(resp, "Connection: close\r\n"));
    CHECK(!strstr(resp, "Access-Control-Allow-Origin"));
    const char *b = body_of(resp);
    CHECK(!strncmp(b, "{\"t\":42,\"device_us\":", 20));
    CHECK(b[strlen(b) - 1] == '}');
    printf("ping: 200 json with the plan's headers and no CORS\n");

    g_peer_n = 0;
    n = ask(request("GET", "/api/cast"), resp, sizeof resp);
    CHECK(n > 0 && status_of(resp) == 200);
    CHECK(strstr(resp, "Content-Type: application/json\r\n"));
    CHECK(!strcmp(body_of(resp),
                  "{\"app\":\"screencast\",\"version\":\"0.5.0\",\"wire\":5,\"state\":\"idle\",\"source\":null,"
                  "\"w\":0,\"h\":0,\"fps\":0,\"viewers\":0,\"viewers_max\":4,\"usb\":false,"
                  "\"stream\":\"/cast/stream\",\"raw\":\"/cast/live.h264\"}"));
    printf("api/cast idle: the plan's JSON\n");

    g_peer_n = 2;
    memset(g_peers, 0, sizeof g_peers);
    snprintf(g_peers[0].kind, sizeof g_peers[0].kind, "HTTP");
    snprintf(g_peers[0].addr, sizeof g_peers[0].addr, "192.168.4.7");
    g_peers[0].pixfmt = 1;
    snprintf(g_peers[1].kind, sizeof g_peers[1].kind, "USB");
    snprintf(g_peers[1].addr, sizeof g_peers[1].addr, "USB");
    g_peers[1].pixfmt = 2;
    CHECK(ask(request("GET", "/api/cast"), resp, sizeof resp) > 0);
    CHECK(!strcmp(body_of(resp),
                  "{\"app\":\"screencast\",\"version\":\"0.5.0\",\"wire\":5,\"state\":\"live\",\"source\":\"nv12\","
                  "\"w\":0,\"h\":0,\"fps\":0,\"viewers\":2,\"viewers_max\":4,\"usb\":true,"
                  "\"stream\":\"/cast/stream\",\"raw\":\"/cast/live.h264\"}"));
    g_peer_n = 0;
    printf("api/cast live: the viewers and the USB viewer\n");
}

static void t_codes(void) {
    char resp[4096];
    static const char *hosts[] = {
        "GET /api/ping?t=1 HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n",
        "GET /api/ping?t=1 HTTP/1.1\r\nHost: 127.0.0.1:9\r\n\r\n",
    };
    for (size_t i = 0; i < sizeof hosts / sizeof *hosts; i++) {
        CHECK(ask(hosts[i], resp, sizeof resp) > 0);
        CHECK(status_of(resp) == 200);
    }
    static const char *wrong[] = {
        "GET /api/ping?t=1 HTTP/1.1\r\nHost: evil.example\r\n\r\n",
        "GET /api/ping?t=1 HTTP/1.1\r\nHost: 127.0.0.1.evil.example\r\n\r\n",
        "GET /api/ping?t=1 HTTP/1.1\r\n\r\n",
    };
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        CHECK(ask(wrong[i], resp, sizeof resp) > 0);
        CHECK(status_of(resp) == 421);
    }
    printf("Host: the link's address with or without a port; anything else 421\n");

    CHECK(ask(request("POST", "/api/ping?t=1"), resp, sizeof resp) > 0);
    CHECK(status_of(resp) == 405);
    CHECK(ask(request("HEAD", "/"), resp, sizeof resp) > 0);
    CHECK(status_of(resp) == 405);
    printf("not GET: 405\n");

    CHECK(ask(request("GET", "/nope"), resp, sizeof resp) > 0);
    CHECK(status_of(resp) == 404);
    CHECK(ask(request("GET", "/api"), resp, sizeof resp) > 0);
    CHECK(status_of(resp) == 404);
    printf("unknown path: 404\n");
}

static void t_cors(void) {
    char resp[4096], req[512];
    static const struct { const char *origin; int echoed; } cases[] = {
        { "https://x.example", 1 },
        { "https://app.example:443", 1 },
        { "http://localhost:5173", 1 },
        { "http://localhost", 1 },
        { "http://127.0.0.1:8080", 1 },
        { "http://evil.example", 0 },
        { "http://localhost.evil.example", 0 },
        { "https://", 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        snprintf(req, sizeof req, "GET /api/ping?t=1 HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nOrigin: %s\r\n\r\n",
                 g_test_port, cases[i].origin);
        CHECK(ask(req, resp, sizeof resp) > 0);
        CHECK(status_of(resp) == 200);
        char want[128];
        snprintf(want, sizeof want, "Access-Control-Allow-Origin: %s\r\n", cases[i].origin);
        CHECK(!!strstr(resp, want) == cases[i].echoed);
        CHECK(!!strstr(resp, "Vary: Origin\r\n") == cases[i].echoed);
        if (!cases[i].echoed) CHECK(!strstr(resp, "Access-Control-Allow-Origin"));
    }
    printf("CORS: secure origins echoed with Vary, http origins other than localhost not\n");
}

static void t_head_limits(void) {
    int fd = client();
    char big[3000];
    memset(big, 'A', sizeof big);
    memcpy(big, "GET /", 5);
    CHECK(send(fd, big, sizeof big, MSG_NOSIGNAL) == (ssize_t)sizeof big);
    char b[256];
    CHECK(drain(fd, b, sizeof b, 1500) == 0);
    close(fd);
    printf("a head over http_head_bytes: closed without an answer\n");

    fd = client();
    char part[128];
    int k = snprintf(part, sizeof part, "GET / HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n", g_test_port);
    send_all(fd, part, (size_t)k);
    usleep(2300000);
    send_all(fd, "\r\n\r\n", 4);
    CHECK(drain(fd, b, sizeof b, 1500) == 0);
    close(fd);
    printf("a head slower than http_head_ms: closed without an answer\n");
}

static void t_stream(void) {
    g_end = 0;
    g_refuse = 0;
    g_frames = 4;
    g_callbacks = 0;
    char resp[16384];
    int fd = client();
    send_all(fd, request("GET", "/cast/stream?nonce=1234"), strlen(request("GET", "/cast/stream?nonce=1234")));
    size_t n = drain(fd, resp, sizeof resp, 600);
    CHECK(n > 0 && status_of(resp) == 200);
    CHECK(strstr(resp, "Content-Type: application/octet-stream\r\n"));
    CHECK(!strstr(resp, "Content-Length:"));
    g_end = 1;
    size_t more = drain(fd, resp + n, sizeof resp - n, 1500);
    close(fd);
    n += more;
    const char *b = body_of(resp);
    size_t off = (size_t)(b - resp);
    CHECK(n > off);
    parsed_t p;
    CHECK(parse_wire(resp + off, n - off, &p) == 0);
    CHECK(p.records >= 3);
    CHECK(p.info_nonce == 1234);
    CHECK(p.info_w == 1920 && p.info_h == 1080 && p.info_fps == 60);
    CHECK(p.frames >= 1 && p.first_key == 1);
    CHECK(p.done == 1 && !strcmp(p.done_text, "the bridge was stopped"));
    char dump[512];
    snprintf(dump, sizeof dump, "%s/stream.bin", getenv("TG_RUN_DIR") ? getenv("TG_RUN_DIR") : ".");
    FILE *f = fopen(dump, "wb");
    CHECK(f != NULL);
    CHECK(fwrite(resp + off, 1, n - off, f) == n - off);
    fclose(f);
    printf("cast/stream: INFO with the nonce, the first frame a key frame, DONE at the end\n");
}

static void t_live(void) {
    g_end = 0;
    g_refuse = 0;
    g_frames = 3;
    char resp[8192];
    int fd = client();
    const char *req = request("GET", "/cast/live.h264");
    send_all(fd, req, strlen(req));
    size_t n = drain(fd, resp, sizeof resp, 600);
    CHECK(n > 0 && status_of(resp) == 200);
    CHECK(strstr(resp, "Content-Type: video/h264\r\n"));
    g_end = 1;
    n += drain(fd, resp + n, sizeof resp - n, 800);
    close(fd);
    const char *b = body_of(resp);
    size_t off = (size_t)(b - resp);
    CHECK(n - off >= 9);
    CHECK(b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 1 && b[4] == 0x67);
    uint32_t framed;
    memcpy(&framed, b, 4);
    CHECK(ntohl(framed) != 4 + 8);    /* no record length before the Annex B bytes */
    printf("cast/live.h264: Annex B from the first key frame, no record framing\n");
}

static void t_refusal(void) {
    g_refuse = 1;
    snprintf(g_refuse_why, sizeof g_refuse_why, "4 viewers already watch: the network allows 4");
    char resp[8192];
    int fd = client();
    const char *req = request("GET", "/cast/stream?nonce=7");
    send_all(fd, req, strlen(req));
    size_t n = drain(fd, resp, sizeof resp, 800);
    close(fd);
    CHECK(status_of(resp) == 200);
    parsed_t p;
    size_t off = (size_t)(body_of(resp) - resp);
    CHECK(parse_wire(resp + off, n - off, &p) == 0);
    CHECK(p.info_nonce == 7);
    CHECK(p.done == 1 && !strcmp(p.done_text, "4 viewers already watch: the network allows 4"));
    CHECK(p.frames == 0);
    CHECK(n > 0);

    CHECK(ask(request("GET", "/cast/live.h264"), resp, sizeof resp) > 0);
    CHECK(status_of(resp) == 503);
    CHECK(strstr(body_of(resp), "4 viewers already watch"));
    g_refuse = 0;
    printf("refused: INFO then DONE on the stream, 503 with the reason for raw\n");
}

static void t_slots(void) {
    char b[256];
    for (int i = 0; i < 20; i++) {
        int fd = client();
        send_all(fd, "GARBAGE\r\n", 9);
        drain(fd, b, sizeof b, 300);
        close(fd);
    }
    char resp[4096];
    CHECK(ask(request("GET", "/api/ping?t=5"), resp, sizeof resp) > 0);
    CHECK(status_of(resp) == 200);
    printf("20 garbage connections: the listener still serves\n");
}

static void t_portal(void) {
    char text[512] = "";
    int fd = open(tmp_path("portal"), O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    CHECK(n > 0);
    text[n] = 0;
    CHECK(!strncmp(text, "pid=", 4));
    CHECK(strstr(text, "\nstart="));
    CHECK(strstr(text, "title=Screen Cast\n"));
    char port[32];
    snprintf(port, sizeof port, "port=%d\n", g_test_port);
    CHECK(strstr(text, port));
    CHECK(strstr(text, "path=/\n"));
    http_stop();
    CHECK(access(tmp_path("portal"), F_OK) != 0);
    portal_write();      /* back for the rest of the run, as a serving bridge keeps it */
    printf("portal: written while the listener is bound, gone after a stop\n");
}

static void t_viewer(void) {
    char resp[4096];
    CHECK(ask(request("GET", "/"), resp, sizeof resp) > 0);
    CHECK(status_of(resp) == 200);
    CHECK(strstr(resp, "Content-Type: text/html; charset=utf-8\r\n"));
    CHECK(!strcmp(body_of(resp), "<!doctype html><title>stand-in</title>\n"));
    printf("GET /: the viewer asset\n");
}

int main(void) {
    char dir[512] = "/tmp/screencast-http-XXXXXX";
    const char *given = getenv("TG_RUN_DIR");
    if (given && *given) snprintf(dir, sizeof dir, "%s", given);
    else CHECK(mkdtemp(dir) != NULL);
    setenv("TG_RUN_DIR", dir, 1);
    char conf[600], viewer[600];
    snprintf(conf, sizeof conf, "%s/screencast.conf", dir);
    g_test_port = free_port();
    FILE *f = fopen(conf, "w");
    CHECK(f != NULL);
    fprintf(f, "http_port=%d\n", g_test_port);
    fclose(f);
    setenv("TG_CONFIG_FILE", conf, 1);
    snprintf(viewer, sizeof viewer, "%s/viewer.html", dir);
    f = fopen(viewer, "w");
    CHECK(f != NULL);
    fputs("<!doctype html><title>stand-in</title>\n", f);
    fclose(f);
    setenv("TG_TEST_VIEWER", viewer, 1);

    char why[200] = "";
    CHECK(http_serve("127.0.0.1", why, sizeof why) == 0);
    usleep(100000);

    t_portal();
    t_viewer();
    t_basic();
    t_codes();
    t_cors();
    t_head_limits();
    t_stream();
    t_live();
    t_refusal();
    t_slots();
    printf("done\n");
    g_stop = 1;
    return 0;
}
