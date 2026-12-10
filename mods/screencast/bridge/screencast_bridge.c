// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * screencast_bridge — goggles side of Screen Cast: the drone's video to PCs over USB or the network,
 * several viewers at once from one source subscription (fanout.c).
 *
 *   dji_media_server ── liveview channel (MDC, H.264) ──► liveview.c ──┐
 *   dji_media_server ── wireless-decoder channel (NV12) ─► drone.c ────┴─► fanout.c ring
 *                                                                             │ one thread per
 *                                     USB video interface / TCP connections ──┘ viewer
 *
 * Started by a launch request (tg screencast, the web panel): USB; with --network (tg screencast
 * --serve) the network's link, or nothing; with --stop only stops a running bridge; by a press in
 * More → Tinkerglass → Apps ($TG_LAUNCHED_BY=menu): stops a running bridge, else serves the
 * network when the link is up, else USB. A bridge holds $TG_RUN_DIR/bridge.lock for its lifetime;
 * one that starts asks the holder to exit first.
 *
 * A network bridge serves one thread per connection (client_slots of them) and, on a `usb` request
 * file in its run directory, takes the video interface and serves that PC as one more viewer
 * without ending the others; it leaves the interface to the PC it serves and stays while it serves
 * the network. Wire format: bridge.h.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <net/if.h>
#include <dirent.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bridge.h"
#include "fanout.h"
#include "http.h"
#include "net.h"
#include "net_ask.h"
#include "tg_contract.h"
#include "tg_status.h"

#define FIRST_CLIENT_S TG_LIMIT_SCREENCAST_FIRST_CLIENT_S      /* a PC says HELO within this, else the interface goes back */
#define TAKEOVER_S TG_LIMIT_SCREENCAST_TAKEOVER_S              /* an older Screen Cast bridge has this long to exit */
#define SEND_STALL_MS TG_LIMIT_SCREENCAST_SEND_STALL_MS        /* the PC stopped reading: the session ends */
#define CONFIG_MAX 4096
#define NET_EXIT_MS (TG_NETWORK_HOLD_POLL_MS + TG_NETWORK_STOP_WAIT_MS)
_Static_assert(NET_EXIT_MS + TG_LIMIT_SCREENCAST_TAKEOVER_S * 1000 <= TG_LIMIT_LINK_READY_MAX_MS, "a USB launch outwaits a network bridge");
#define CLOSE_MS (TG_CAST_NET_STOP_MS / 4)       /* a stopped session's DONE: within the stop's grace, with close_stream */
#define MAX_CONNS TG_CAST_NET_CLIENT_SLOTS

static FILE *g_log;
static char g_log_path[256];
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_exit;
static int g_lock = -1;
static int g_live_used;                /* DJI's client library ran in this process */
static int g_net_serving;              /* this bridge serves the network link */
static int g_usb_running;              /* the USB video interface is held by our thread */
static int g_helo_s = FIRST_CLIENT_S;
static char g_link_ip[INET_ADDRSTRLEN];/* the address the listeners are bound to */
static int g_net_port;                 /* the bound TCP port, for the waiting line */

uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

const char *tmp_path(const char *name) {
    static char p[4][256];
    static int i;
    const char *d = getenv("TG_RUN_DIR");
    char *out = p[i++ & 3];
    snprintf(out, sizeof p[0], "%s/%s", d && *d ? d : TG_PATH_RUN "/screencast", name);
    return out;
}

/* The bridge and its connection threads share the log. I7: the lines that reach /data are counted
 * across them, so a connection rate does not become a write rate. */
typedef struct { atomic_llong window_ms; atomic_int lines, left_out; } log_quota_t;
static log_quota_t *g_quota;

static int log_quota(void) {
    if (!g_quota) return -1;
    long long t = (long long)(now_us() / 1000), w = atomic_load(&g_quota->window_ms);
    int left = 0;
    if (t - w >= 60000 && atomic_compare_exchange_strong(&g_quota->window_ms, &w, t)) {
        atomic_store(&g_quota->lines, 0);
        left = atomic_exchange(&g_quota->left_out, 0);
    }
    if (atomic_fetch_add(&g_quota->lines, 1) < TG_CAST_NET_LOG_LINES_PER_MIN) return left;
    atomic_fetch_add(&g_quota->left_out, 1);
    return -1;
}

static int same_file(const struct stat *a, const struct stat *b) { return a->st_dev == b->st_dev && a->st_ino == b->st_ino; }

static void log_follow(void) {
    struct stat ours, cur;
    if (fstat(fileno(g_log), &ours) == 0 && lstat(g_log_path, &cur) == 0 && same_file(&ours, &cur)) return;
    int fd = open(g_log_path, O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "a");
    if (!f) {
        if (fd >= 0) close(fd);
        return;
    }
    fclose(g_log);
    g_log = f;
}

void vlog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_log_mu);
    fprintf(stderr, "[screencast] %s\n", buf);
    int left = g_log ? log_quota() : -1;
    if (left >= 0) {
        log_follow();
        unsigned long long t = now_us() / 1000;
        if (left) fprintf(g_log, "%llu (%d lines left out: over %d a minute)\n", t, left, TG_CAST_NET_LOG_LINES_PER_MIN);
        fprintf(g_log, "%llu %s\n", t, buf);
        fflush(g_log);
        struct stat ours, cur;
        int fd = fileno(g_log);
        struct flock lk = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
        if (fstat(fd, &ours) == 0 && ours.st_size > TG_LIMIT_LOG_BYTES) {
            if (fcntl(fd, F_SETLKW, &lk) == 0) {
                char prev[300];
                snprintf(prev, sizeof prev, "%s.1", g_log_path);
                if (lstat(g_log_path, &cur) == 0 && same_file(&ours, &cur)) rename(g_log_path, prev);
                lk.l_type = F_UNLCK;
                fcntl(fd, F_SETLK, &lk);
                log_follow();
            }
            if (fstat(fileno(g_log), &cur) != 0 || cur.st_size > TG_LIMIT_LOG_BYTES) {
                fclose(g_log);
                g_log = NULL;
            }
        }
    }
    pthread_mutex_unlock(&g_log_mu);
}

/* ---- Home's row and card -------------------------------------------------------------------- */

static char g_status[TG_HOME_STATUS_MAX];
static pthread_mutex_t g_status_mu = PTHREAD_MUTEX_INITIALIZER;

static void status_put(int tone, const char *value, const char *detail, const char *shortv, int viewers, const char *peers) {
    static const char *const tones[] = { "grey", "green", "amber", "red", "blue" };
    char text[TG_HOME_STATUS_MAX], count[12] = "-";
    if (viewers > 0) snprintf(count, sizeof count, "%d", viewers);
    int self = tg_status_self(text, sizeof text);
    if (self < 0 || (size_t)self >= sizeof text) return;
    int n = snprintf(text + self, sizeof text - (size_t)self, "tone=%s\nvalue=%s\ndetail=%s\nshort=%s\npill=cast %s %s\n%s",
                     tones[tone], value, detail, shortv, tones[tone], count, peers);
    if (n < 0 || (size_t)n >= sizeof text - (size_t)self) return;
    n += self;
    pthread_mutex_lock(&g_status_mu);
    if (!strcmp(text, g_status)) {
        pthread_mutex_unlock(&g_status_mu);
        return;
    }
    if (tg_status_store(tmp_path(TG_HOME_STATUS), text) == 0) memcpy(g_status, text, (size_t)n + 1);
    else vlog("cannot write the status: %s", strerror(errno));
    pthread_mutex_unlock(&g_status_mu);
}

static void status_remove(void) {
    pthread_mutex_lock(&g_status_mu);
    if (g_status[0]) unlink(tmp_path(TG_HOME_STATUS));
    g_status[0] = 0;
    pthread_mutex_unlock(&g_status_mu);
}

/* value=USB, LAN or USB + LAN; one viewer line per viewer (plan, "USB and network at once") */
static void status_update(void) {
    cast_peer p[16];
    int n = cast_peers(p, (int)(sizeof p / sizeof p[0]));
    int usb = 0, net = 0;
    char peers[TG_HOME_PEERS * 96] = "";
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        int is_usb = !strcmp(p[i].kind, "USB");
        const char *label = is_usb ? "USB" : !strcmp(p[i].kind, "HTTP") ? "web" : "TCP";
        const char *fmt = p[i].pixfmt == SCREENCAST_PIXFMT_NV12 ? "NV12" : "H.264";
        usb |= is_usb;
        net |= !is_usb;
        if (i < TG_HOME_PEERS) {
            int k = snprintf(peers + at, sizeof peers - at, "viewer=%s\t%s %s\n", is_usb ? "USB" : p[i].addr, fmt, label);
            if (k > 0 && (size_t)k < sizeof peers - at) at += (size_t)k;
            else peers[at] = 0;
        }
    }
    char detail[TG_STATUS_TEXT];
    if (n) {
        snprintf(detail, sizeof detail, "%d watching", n);
        status_put(TG_TONE_GREEN, usb && net ? "USB + LAN" : usb ? "USB" : "LAN", detail, "Casting", n, peers);
    } else if (g_net_serving) {
        snprintf(detail, sizeof detail, "Waiting for a viewer on %s:%d", g_link_ip, g_net_port);
        status_put(TG_TONE_BLUE, "LAN", detail, "On", 0, "");
    } else {
        status_put(TG_TONE_BLUE, "USB", "Waiting for a PC", "On", 0, "");
    }
}

static void on_signal(int sig) { (void)sig; g_exit = 1; }
int stopping(void) { return g_exit; }

/* ---- io and records ------------------------------------------------------------------------- */

int io_write(io_t *io, const void *data, size_t n) {
    const uint8_t *p = data;
    uint64_t deadline = now_us() + SEND_STALL_MS * 1000ull;
    while (n) {
        if (io->fd < 0 || io->broken) return -1;
        ssize_t w = send(io->fd, p, n, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w > 0) { p += w; n -= (size_t)w; deadline = now_us() + SEND_STALL_MS * 1000ull; continue; }
        if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -1;
        uint64_t t = now_us(), end = io->close_by && io->close_by < deadline ? io->close_by : deadline;
        if (t >= end || (g_exit && !io->close_by)) return -1;
        struct pollfd pf = { io->fd, POLLOUT, 0 };
        poll(&pf, 1, (int)((end - t) / 1000) + 1);
    }
    return 0;
}

static void put32(uint8_t *p, uint32_t v) { v = htonl(v); memcpy(p, &v, 4); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return ntohl(v); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }

/* one record: tag, a fixed head, then data; a partial record is never followed by another */
static int send_record(io_t *io, const char tag[4], const uint8_t *head, size_t head_n, const uint8_t *data, size_t data_n) {
    if (io->broken) return -1;
    uint8_t pre[8];
    put32(pre, (uint32_t)(4 + head_n + data_n));
    memcpy(pre + 4, tag, 4);
    if (io_write(io, pre, sizeof pre) < 0 || (head_n && io_write(io, head, head_n) < 0) || (data_n && io_write(io, data, data_n) < 0)) {
        io->broken = 1;
        return -1;
    }
    return 0;
}

/* ---- a connection --------------------------------------------------------------------------- */

typedef struct {
    uint64_t due, in0, drop0;
    uint32_t sent, bytes, minb, maxb, keys;
    uint64_t lag;
    uint32_t wmax;
} acc_t;

typedef struct conn {
    io_t io;
    uint8_t rx[4096];
    size_t rx_n;
    char peer[INET_ADDRSTRLEN];
    const char *kind;           /* "USB", "TCP", "HTTP" */
    cast_viewer *cv;
    uint32_t nonce, pixfmt;
    int w, h, fps;
    int req_scale, req_fps;
    int quit;                   /* QUIT or a refused second HELO */
    int done_sent;
    uint32_t seq;
    acc_t acc;
} conn_t;

static atomic_int g_conn_count;

static void acc_reset(acc_t *a, uint64_t t, uint64_t in, uint64_t dropped) {
    memset(a, 0, sizeof *a);
    a->due = t + 1000000u;
    a->in0 = in;
    a->drop0 = dropped;
}

static void acc_frame(acc_t *a, size_t n, int key, uint64_t lag, uint64_t write_us) {
    a->minb = a->sent && a->minb < n ? a->minb : (uint32_t)n;
    if (n > a->maxb) a->maxb = (uint32_t)n;
    a->sent++;
    a->bytes += (uint32_t)n;
    a->keys += (uint32_t)key;
    a->lag += lag;
    if (write_us > a->wmax) a->wmax = (uint32_t)write_us;
}

static int stat_send(conn_t *c, const lv_counters_t *src) {
    uint64_t t = src->t, in = src->callbacks, dropped = src->dropped;
    uint32_t queue = src->queue;
    if (t < c->acc.due) return 0;
    uint8_t b[SCREENCAST_STAT_BODY];
    uint32_t ms = (uint32_t)((t - (c->acc.due - 1000000u)) / 1000u);
    put64(b, t);
    put32(b + 8, ms);
    put32(b + 12, (uint32_t)(in - c->acc.in0));
    put32(b + 16, c->acc.sent);
    put32(b + 20, (uint32_t)(dropped - c->acc.drop0));
    put32(b + 24, queue);
    put32(b + 28, c->acc.bytes);
    put32(b + 32, c->acc.minb);
    put32(b + 36, c->acc.maxb);
    put32(b + 40, c->acc.keys);
    put32(b + 44, c->acc.sent ? (uint32_t)(c->acc.lag / c->acc.sent) : 0);
    put32(b + 48, c->acc.wmax);
    int r = send_record(&c->io, "STAT", b, sizeof b, NULL, 0);
    acc_reset(&c->acc, t, in, dropped);
    return r;
}

static int send_info(conn_t *c, uint32_t nonce) {
    uint8_t info[SCREENCAST_INFO_BODY];
    put32(info, SCREENCAST_VERSION);
    put32(info + 4, nonce);
    put32(info + 8, (uint32_t)c->w);
    put32(info + 12, (uint32_t)c->h);
    put32(info + 16, (uint32_t)c->fps);
    put32(info + 20, c->pixfmt);
    return send_record(&c->io, "INFO", info, sizeof info, NULL, 0);
}

static void send_done(conn_t *c, const char *why) {
    send_record(&c->io, "DONE", (const uint8_t *)why, strlen(why), NULL, 0);
}

/* bytes from the PC, buffered: 1 added, 0 nothing within ms, -1 the stream ended */
static int rx_more(conn_t *c, int ms) {
    if (c->rx_n == sizeof c->rx) return -1;
    struct pollfd pf = { c->io.fd, POLLIN, 0 };
    int r = poll(&pf, 1, ms);
    if (r < 0) return errno == EINTR ? 0 : -1;
    if (r == 0) return 0;
    ssize_t n = recv(c->io.fd, c->rx + c->rx_n, sizeof c->rx - c->rx_n, 0);
    if (n < 0) return errno == EINTR || errno == EAGAIN ? 0 : -1;
    if (n == 0) return -1;
    c->rx_n += (size_t)n;
    return 1;
}

static void rx_drop(conn_t *c, size_t n) {
    memmove(c->rx, c->rx + n, c->rx_n - n);
    c->rx_n -= n;
}

/* Skip the bytes before a HELO (an earlier session's leftovers); its body, or -1. */
static int await_hello(conn_t *c, uint8_t body[SCREENCAST_HELO_BODY], uint64_t deadline) {
    static const uint8_t magic[8] = { 0, 0, 0, 4 + SCREENCAST_HELO_BODY, 'H', 'E', 'L', 'O' };
    size_t skipped = 0;
    while (!g_exit) {
        size_t at = 0;
        while (at + sizeof magic <= c->rx_n && memcmp(c->rx + at, magic, sizeof magic)) at++;
        if (at + sizeof magic <= c->rx_n) {
            if (at) { skipped += at; rx_drop(c, at); }
            if (sizeof magic + SCREENCAST_HELO_BODY <= c->rx_n) {
                memcpy(body, c->rx + sizeof magic, SCREENCAST_HELO_BODY);
                rx_drop(c, sizeof magic + SCREENCAST_HELO_BODY);
                if (skipped) vlog("skipped %zu bytes before HELO", skipped);
                return 0;
            }
        } else if (c->rx_n >= sizeof magic) {
            size_t keep = sizeof magic - 1;
            skipped += c->rx_n - keep;
            rx_drop(c, c->rx_n - keep);
        }
        uint64_t t = now_us();
        if (t >= deadline) return -1;
        if (rx_more(c, (int)((deadline - t) / 1000) + 1) < 0) return -1;
    }
    return -1;
}

static int rx_record(conn_t *c, char tag[4], uint8_t *body, size_t cap, size_t *len) {
    if (c->rx_n < 8) return 0;
    uint32_t n = get32(c->rx);
    if (n < 4 || n - 4 > cap) return -1;
    if (c->rx_n < 4 + (size_t)n) return 0;
    memcpy(tag, c->rx + 4, 4);
    *len = n - 4;
    memcpy(body, c->rx + 8, *len);
    rx_drop(c, 4 + n);
    return 1;
}

/* A HELO after the accepted one: same request -> its own INFO, the stream resuming at a key frame;
 * another request ends the session (the plan's rule: one source, one shape). */
/* 1: this connection is over (its DONE went out here) */
static int second_hello(conn_t *c, const uint8_t *body) {
    uint32_t pixfmt = get32(body + 8) ? get32(body + 8) : SCREENCAST_PIXFMT_H264, scale = get32(body + 12), fps = get32(body + 16);
    uint32_t run_scale = c->w ? (uint32_t)(TG_SCREEN_W / c->w) : (uint32_t)(c->pixfmt == SCREENCAST_PIXFMT_NV12 ? 1 : 0);
    int same = get32(body) == SCREENCAST_VERSION && pixfmt == c->pixfmt &&
               (pixfmt == SCREENCAST_PIXFMT_H264 ? !scale && !fps
                : (!scale || scale == run_scale) && (!fps || fps == (uint32_t)c->fps));
    if (!same) {
        send_info(c, get32(body + 4));
        vlog("the PC asked again with other settings: ending its session");
        send_done(c, "the PC asked again with other settings: start the cast again");
        c->done_sent = 1;
        return 1;
    }
    vlog("a new HELO with the same request: answering it");
    cast_restart(c->cv);
    if (send_info(c, get32(body + 4)) < 0) {
        send_done(c, "the PC stopped reading");
        c->done_sent = 1;
        return 1;
    }
    return 0;
}


/* PING, QUIT and a later HELO, without waiting. 1: the session is over (a DONE went out). */
static int handle_pc(conn_t *c) {
    char tag[4];
    uint8_t body[64];
    size_t len;
    int r;
    while (rx_more(c, 0) > 0) {}
    while ((r = rx_record(c, tag, body, sizeof body, &len)) == 1) {
        if (!memcmp(tag, "PING", 4) && len >= 8) {
            uint8_t pong[16];
            memcpy(pong, body, 8);
            put64(pong + 8, now_us());
            if (send_record(&c->io, "PONG", pong, sizeof pong, NULL, 0) < 0) {
                send_done(c, "the PC stopped reading");
                c->done_sent = 1;
                return 1;
            }
        } else if (!memcmp(tag, "QUIT", 4)) {
            /* a QUIT followed by a HELO in what has arrived is an earlier session's: the
             * later PC's cast goes on */
            c->quit = 1;
        } else if (!memcmp(tag, "HELO", 4) && len == SCREENCAST_HELO_BODY) {
            c->quit = 0;
            if (second_hello(c, body)) return 1;
        }
    }
    if (c->quit) {
        send_done(c, "the PC quit");
        c->done_sent = 1;
        return 1;
    }
    if (r < 0) {
        send_done(c, "malformed record from the PC");
        c->done_sent = 1;
        return 1;
    }
    struct pollfd pf = { c->io.fd, POLLIN, 0 };
    if (poll(&pf, 1, 0) == 1 && rx_more(c, 0) < 0) {
        send_done(c, "the PC is gone");
        c->done_sent = 1;
        return 1;
    }
    return 0;
}

/* One viewer on one connection (USB video interface or TCP). The caller closes the fd. */
static void session(conn_t *c) {
    uint8_t h[SCREENCAST_HELO_BODY];
    c->quit = 0;
    if (await_hello(c, h, now_us() + (uint64_t)g_helo_s * 1000000ull) < 0) {
        vlog(g_exit ? "stopped" : "no PC within %d s", g_helo_s);
        return;
    }
    uint32_t version = get32(h), nonce = get32(h + 4), pixfmt = get32(h + 8), scale = get32(h + 12), fps = get32(h + 16);
    if (!pixfmt) pixfmt = SCREENCAST_PIXFMT_H264;
    char why[200] = "";
    if (version != SCREENCAST_VERSION) {
        snprintf(why, sizeof why, "the PC speaks protocol %u, this bridge %u: update the mods or the PC side",
                 version, SCREENCAST_VERSION);
    } else if (pixfmt == SCREENCAST_PIXFMT_H264 && (scale || fps)) {
        snprintf(why, sizeof why, "the liveview stream has the size and rate the goggles encode it at: scale and fps must be 0");
    } else if (pixfmt != SCREENCAST_PIXFMT_H264 && pixfmt != SCREENCAST_PIXFMT_NV12) {
        snprintf(why, sizeof why, "unsupported request: format %u, scale %u, %u fps", pixfmt, scale, fps);
    }
    c->nonce = nonce;
    c->pixfmt = pixfmt;
    c->req_scale = (int)scale;
    c->req_fps = (int)fps;
    if (!why[0]) c->cv = cast_join(c->kind, c->peer, pixfmt, (int)scale, (int)fps, why, sizeof why);
    if (c->cv) {
        cast_info(c->cv, &c->w, &c->h, &c->fps);
    } else {
        c->w = c->h = 0;
        c->fps = pixfmt == SCREENCAST_PIXFMT_NV12 ? (fps ? (int)fps : 30) : TG_LIVEVIEW_FPS_HINT;
    }
    if (send_info(c, nonce) < 0) {
        vlog("the PC is not reading");
        if (c->cv) cast_leave(c->cv);
        c->cv = NULL;
        return;
    }
    if (!c->cv) {
        vlog("%s", why);
        send_done(c, why);
        return;
    }
    g_live_used = 1;
    if (!strcmp(c->kind, "USB")) status_update();
    if (c->pixfmt == SCREENCAST_PIXFMT_H264) vlog("casting the liveview stream, H.264 %dx%d", c->w, c->h);
    else vlog("casting the drone's picture, NV12 %dx%d at up to %d fps", c->w, c->h, c->fps);

    lv_counters_t cnt;
    cast_counters(c->cv, &cnt);
    acc_reset(&c->acc, cnt.t, cnt.callbacks, cnt.dropped);
    unsigned long sent = 0, dropped = cnt.dropped;
    uint64_t bytes = 0, delay = 0, report = now_us() + 5000000u;
    uint32_t seq = 0;
    const char *end = "stopped";
    while (!g_exit) {
        if (handle_pc(c)) break;
        cast_counters(c->cv, &cnt);
        if (stat_send(c, &cnt) < 0) { end = "the PC stopped reading"; break; }
        cast_frame *f = NULL;
        int r = cast_next(c->cv, &f, 20);
        if (r < 0) { end = cast_why(c->cv); break; }
        if (r == 0) continue;
        uint8_t head[12];
        put64(head, f->pts_us);
        put32(head + 8, seq++);
        uint64_t w0 = now_us();
        int bad = send_record(&c->io, "FRAM", head, sizeof head, f->data, f->n) < 0;
        acc_frame(&c->acc, f->n, f->key, now_us() - f->pts_us, now_us() - w0);
        delay += now_us() - f->pts_us;
        bytes += f->n;
        sent++;
        cast_unref(f);
        if (bad) { end = "the PC stopped reading"; break; }
        if (now_us() >= report) {
            unsigned long d = cnt.dropped;
            vlog("%lu frames, %.1f Mbit/s in 5 s, %.1f ms from the source to the write, %lu dropped", sent,
                 (double)bytes * 8 / 5e6, sent ? (double)delay / (double)sent / 1000.0 : 0.0, d - dropped);
            dropped = d;
            sent = 0;
            bytes = delay = 0;
            report = now_us() + 5000000u;
        }
    }
    if (c->done_sent) {
        vlog("session ended: %s", end);
        cast_leave(c->cv);
        c->cv = NULL;
        if (!strcmp(c->kind, "USB")) status_update();
        return;
    }
    if (g_exit) end = "the bridge was stopped";
    vlog("session ended: %s", end);
    if (g_exit) c->io.close_by = now_us() + CLOSE_MS * 1000ull;
    send_done(c, end);
    cast_leave(c->cv);
    c->cv = NULL;
    if (!strcmp(c->kind, "USB")) status_update();
}

/* A connection thread: it owns the fd and closes it. */
static void close_stream(int fd) {
    shutdown(fd, SHUT_WR);
    uint64_t end = now_us() + 500000u;
    char b[512];
    for (uint64_t t = now_us(); t < end; t = now_us()) {
        struct pollfd pf = { fd, POLLIN, 0 };
        if (poll(&pf, 1, (int)((end - t) / 1000) + 1) <= 0 || recv(fd, b, sizeof b, 0) <= 0) break;
    }
}

static void *conn_thread(void *arg) {
    conn_t *c = arg;
    session(c);
    close_stream(c->io.fd);
    close(c->io.fd);
    free(c);
    atomic_fetch_sub(&g_conn_count, 1);
    status_update();
    return NULL;
}

static void spawn_conn(int fd, const char *kind, const char *peer) {
    if (atomic_load(&g_conn_count) >= MAX_CONNS) {
        vlog("too many connections: dropped one");
        close(fd);
        return;
    }
    conn_t *c = calloc(1, sizeof *c);
    if (!c) {
        close(fd);
        return;
    }
    c->io.fd = fd;
    c->kind = kind;
    snprintf(c->peer, sizeof c->peer, "%s", peer ? peer : "");
    atomic_fetch_add(&g_conn_count, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, conn_thread, c) != 0) {
        vlog("cannot start a connection thread: %s", strerror(errno));
        atomic_fetch_sub(&g_conn_count, 1);
        close(fd);
        free(c);
        return;
    }
    pthread_detach(t);
}

/* ---- the USB video interface ---------------------------------------------------------------- */

static char g_ready[300];

static pid_t read_pid(const char *path) {
    char b[16] = "";
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    (void)!read(fd, b, sizeof b - 1);
    close(fd);
    return (pid_t)atoi(b);
}

static int pid_write(char *path, size_t n, const char *name) {
    snprintf(path, n, "%s", tmp_path(name));
    char tmp[310], b[16];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int len = snprintf(b, sizeof b, "%d\n", (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int ok = fd >= 0 && write(fd, b, (size_t)len) == len;
    if (fd >= 0 && close(fd) < 0) ok = 0;
    if (!ok || rename(tmp, path) < 0) {
        vlog("cannot write %s: %s", path, strerror(errno));
        unlink(tmp);
        path[0] = 0;
        return -1;
    }
    return 0;
}

static void pid_remove(const char *path) {
    if (path[0] && read_pid(path) == getpid()) unlink(path);
}

static int ready_write(void) { return pid_write(g_ready, sizeof g_ready, TG_FILE_APP_READY); }
static void ready_remove(void) { pid_remove(g_ready); }

/* The video interface for this bridge: an older Screen Cast bridge is asked to exit; anyone
 * else keeps it. The fd, or -1 (logged). */
static int take_interface(void) {
    for (int i = 0; i < 50 && !bulk_ready() && !g_exit; i++) usleep(100000);
    if (!bulk_ready()) {
        vlog("the USB video interface is not there: the goggles are not in the tinkerglass USB mode");
        return -1;
    }
    uint64_t deadline = 0;
    char asked[96] = "";
    int unverified = 0, unnamed = 0;
    while (!g_exit) {
        char holder[96];
        int fd = bulk_open("screencast", holder, sizeof holder);
        if (fd >= 0) {
            if (asked[0]) vlog("took the USB video interface from the Screen Cast bridge %s, signalled through its pidfd", asked);
            return fd;
        }
        if (errno != EBUSY) { vlog("cannot open the USB video interface: %s", strerror(errno)); return -1; }
        if (asked[0] && strcmp(asked, holder)) asked[0] = 0;
        if (!asked[0]) {
            if (bulk_signal_holder("screencast", holder, SIGTERM)) {
                vlog("asking the running Screen Cast bridge (%s) to exit", holder);
                snprintf(asked, sizeof asked, "%s", holder);
                deadline = now_us() + TAKEOVER_S * 1000000ull;
            } else if (!holder[0] && ++unnamed < 10) {
                /* the holder took the lock and has not written its name yet: up to a second for it */
            } else if (unverified++) {
                vlog("the USB video interface is in use by %s: close it first", holder[0] ? holder : "another program");
                return -1;
            } else {
                continue;              /* the holder may have just exited: the lock once more */
            }
        } else if (now_us() >= deadline) {
            if (now_us() >= deadline + 3000000u) { vlog("the running Screen Cast bridge does not exit"); return -1; }
            bulk_signal_holder("screencast", asked, SIGKILL);
        }
        usleep(100000);
    }
    return -1;
}

static pid_t bridge_owner(void) {
    struct flock f = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    if (fcntl(g_lock, F_GETLK, &f) < 0) return -1;
    return f.l_type == F_UNLCK ? 0 : f.l_pid;
}

static int owner_serves_usb(void) {
    char m[10] = "";
    ssize_t r = pread(g_lock, m, sizeof m - 1, 0);
    return r > 0 && !strncmp(m, "usb", 3);
}

static int signal_owner(int pfd, pid_t pid, int sig) {
#ifdef SYS_pidfd_send_signal
    if (pfd >= 0) return syscall(SYS_pidfd_send_signal, pfd, sig, NULL, 0) == 0;
#endif
    (void)pfd;
    return kill(pid, sig) == 0;
}

static unsigned long long start_of(pid_t pid) {
    char p[48], b[512];
    snprintf(p, sizeof p, "/proc/%d/stat", (int)pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
    if (fd >= 0) close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    unsigned long long t = 0;
    const char *rp = strrchr(b, ')');
    if (!rp || sscanf(rp + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &t) != 1) return 0;
    return t;
}

static void exe_name(pid_t pid, char *out, size_t n) {
    char p[48], path[256];
    snprintf(p, sizeof p, "/proc/%d/exe", (int)pid);
    ssize_t r = readlink(p, path, sizeof path - 1);
    out[0] = 0;
    if (r <= 0) return;
    path[r] = 0;
    char *del = strstr(path, " (deleted)");
    if (del) *del = 0;
    const char *base = strrchr(path, '/');
    snprintf(out, n, "%s", base ? base + 1 : path);
}

static int same_program(pid_t pid) {
    char ours[256], theirs[256];
    exe_name(getpid(), ours, sizeof ours);
    exe_name(pid, theirs, sizeof theirs);
    return ours[0] && !strcmp(ours, theirs);
}

static int take_over(void) {
    pid_t pid = bridge_owner();
    if (pid <= 1) return pid == 0 ? 0 : -1;
    int pfd = -1;
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
    pfd = (int)syscall(SYS_pidfd_open, pid, 0);
    if (pfd < 0 && errno != ENOSYS) return errno == ESRCH ? 0 : -1;
#endif
    unsigned long long started = start_of(pid);
    if (!same_program(pid) || bridge_owner() != pid || !signal_owner(pfd, pid, SIGTERM)) {
        if (pfd >= 0) close(pfd);
        return bridge_owner() == pid ? -1 : 0;
    }
    int usb = owner_serves_usb();
    uint64_t deadline = now_us() + (usb ? TAKEOVER_S * 1000ull : NET_EXIT_MS) * 1000ull;
    while (bridge_owner() == pid && now_us() < deadline && !g_exit) usleep(50000);
    int still = bridge_owner() == pid && (pfd >= 0 || (started && start_of(pid) == started && same_program(pid) &&
                bridge_owner() == pid));
    if (usb && still && !g_exit && signal_owner(pfd, pid, SIGKILL)) {
        fprintf(stderr, "[screencast] the running Screen Cast bridge did not exit: killed it\n");
        deadline = now_us() + 3000000u;
        while (bridge_owner() == pid && now_us() < deadline) usleep(50000);
    }
    if (pfd >= 0) close(pfd);
    return bridge_owner() == pid ? -1 : 1;
}

static int usb_session(void) {
    int fd = take_interface();
    if (fd < 0) return 1;
    g_live_used = 1;
    if (ready_write() < 0) {
        bulk_close();
        return 1;
    }
    status_update();
    vlog("waiting for a PC (%d s)", FIRST_CLIENT_S);
    conn_t c;
    memset(&c, 0, sizeof c);
    c.io.fd = fd;
    c.kind = "USB";
    snprintf(c.peer, sizeof c.peer, "USB");
    session(&c);
    ready_remove();
    bulk_drain(g_exit ? CLOSE_MS : SEND_STALL_MS);
    bulk_close();
    return 0;
}

static void *usb_thread(void *unused) {
    (void)unused;
    usb_session();
    pthread_mutex_lock(&g_status_mu);
    g_usb_running = 0;
    pthread_mutex_unlock(&g_status_mu);
    if (g_net_serving && !g_exit) {
        if (pwrite(g_lock, "net\n", 4, 0) != 4) vlog("cannot write %s: %s", TG_FILE_SCREENCAST_LOCK, strerror(errno));
        status_update();
    }
    return NULL;
}

static int usb_start(void) {
    pthread_mutex_lock(&g_status_mu);
    if (g_usb_running) {
        pthread_mutex_unlock(&g_status_mu);
        return 0;
    }
    g_usb_running = 1;
    pthread_mutex_unlock(&g_status_mu);
    pthread_t t;
    if (pthread_create(&t, NULL, usb_thread, NULL) != 0) {
        vlog("cannot start the USB session thread: %s", strerror(errno));
        pthread_mutex_lock(&g_status_mu);
        g_usb_running = 0;
        pthread_mutex_unlock(&g_status_mu);
        return -1;
    }
    pthread_detach(t);
    if (g_net_serving) {
        if (pwrite(g_lock, "usb+net\n", 8, 0) != 8) vlog("cannot write %s: %s", TG_FILE_SCREENCAST_LOCK, strerror(errno));
    }
    return 0;
}

/* ---- request files -------------------------------------------------------------------------- */

/* `run/screencast/req-<writer>-<pid>-<n>`, one line: usb or net. Read, then renamed away: a writer
 * never sees half a request and a request is taken once. */
static void handle_request(const char *name, int *asked_usb, int *asked_net) {
    char path[400], line[32] = "";
    snprintf(path, sizeof path, "%s/%s", getenv("TG_RUN_DIR") && *getenv("TG_RUN_DIR") ?
             getenv("TG_RUN_DIR") : TG_PATH_RUN "/screencast", name);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, line, sizeof line - 1);
    close(fd);
    if (n <= 0) return;   /* the writer has not written it yet: leave it for the next pass */
    line[n] = 0;
    char *nl = strchr(line, '\n');
    if (nl) *nl = 0;
    char gone[420];
    snprintf(gone, sizeof gone, "%s.taken", path);
    if (rename(path, gone) < 0) unlink(path);
    else unlink(gone);
    if (!strcmp(line, "usb")) *asked_usb = 1;
    else if (!strcmp(line, "net")) *asked_net = 1;
    else vlog("ignored a request file: %s", line);
}

static void take_requests(int *asked_usb, int *asked_net) {
    const char *dir = getenv("TG_RUN_DIR") && *getenv("TG_RUN_DIR") ? getenv("TG_RUN_DIR") : TG_PATH_RUN "/screencast";
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, TG_FILE_SCREENCAST_REQ, strlen(TG_FILE_SCREENCAST_REQ)))
            handle_request(e->d_name, asked_usb, asked_net);
    closedir(d);
}

/* ---- the network ---------------------------------------------------------------------------- */

static int g_inotify = -1;

static int watch_run_dir(void) {
    const char *dir = getenv("TG_RUN_DIR") && *getenv("TG_RUN_DIR") ? getenv("TG_RUN_DIR") : TG_PATH_RUN "/screencast";
    g_inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_inotify < 0) return -1;
    if (inotify_add_watch(g_inotify, dir, IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE) < 0) {
        close(g_inotify);
        g_inotify = -1;
        return -1;
    }
    return 0;
}

typedef struct {
    int port;
    int discovery;
    int discovery_port;
} cast_cfg_t;

static int port_or(const char *key, const char *s, int def, char *bad, size_t n) {
    char *end;
    if (!*s) return def;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (*s && !*end && !errno && v >= 1 && v <= 65535) return (int)v;
    size_t l = strlen(bad);
    snprintf(bad + l, n - l, "%s%s=%.20s", l ? ", " : "", key, s);
    return def;
}

static void cast_config(cast_cfg_t *c) {
    static char reported[100];
    *c = (cast_cfg_t){ TG_CAST_NET_PORT, 1, TG_CAST_NET_DISCOVERY_PORT };
    char path[300], text[CONFIG_MAX], v[32], bad[100] = "";
    const char *env = getenv("TG_CONFIG_FILE");
    snprintf(path, sizeof path, "%s", env && *env ? env : TG_PATH_CONFIG "/screencast.conf");
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, text, sizeof text - 1);
    if (fd >= 0) close(fd);
    if (n > 0) {
        text[n] = 0;
        if (conf_value(text, "port", v, sizeof v)) c->port = port_or("port", v, c->port, bad, sizeof bad);
        if (conf_value(text, "discovery", v, sizeof v)) c->discovery = strcmp(v, "0") != 0;
        if (conf_value(text, "discovery_port", v, sizeof v))
            c->discovery_port = port_or("discovery_port", v, c->discovery_port, bad, sizeof bad);
    }
    if (strcmp(bad, reported) && bad[0]) vlog("not a port from 1 to 65535: %s (the default is used)", bad);
    snprintf(reported, sizeof reported, "%s", bad);
}

typedef struct {
    int tcp, port, udp, udp_port;
    char tcp_why[200], udp_why[200];
} listeners_t;

static void bind_failed(char *last, size_t n, const char *why) {
    if (strcmp(last, why)) vlog("%s", why);
    snprintf(last, n, "%s", why);
}

static void listeners_apply(listeners_t *l, const char *ip, const cast_cfg_t *cfg) {
    char why[200];
    if (l->tcp < 0 || cfg->port != l->port) {
        int fd = net_listen(ip, cfg->port, why, sizeof why);
        if (fd >= 0) {
            if (l->tcp >= 0) close(l->tcp);
            l->tcp = fd;
            l->port = cfg->port;
            l->tcp_why[0] = 0;
            vlog("listening on %s TCP %d", ip, l->port);
        } else bind_failed(l->tcp_why, sizeof l->tcp_why, why);
    }
    if (l->tcp < 0) return;
    if (!cfg->discovery) {
        if (l->udp >= 0) { close(l->udp); l->udp = -1; }
    } else if (l->udp < 0 || cfg->discovery_port != l->udp_port) {
        int fd = net_discovery_open(cfg->discovery_port, why, sizeof why);
        if (fd >= 0) {
            if (l->udp >= 0) close(l->udp);
            l->udp = fd;
            l->udp_port = cfg->discovery_port;
            l->udp_why[0] = 0;
            vlog("discovery on UDP %d", cfg->discovery_port);
        } else bind_failed(l->udp_why, sizeof l->udp_why, why);
    }
}

static int probe_answer(net_link_t *link, listeners_t *l, cast_cfg_t *cfg, net_probe_t *probe) {
    int held = probe->pid ? net_probe_step(probe, link) : -1;
    if (held == 0) {
        vlog("the network mod does not confirm the link this bridge got (holder %s): stopping", link->holder);
        return 1;
    }
    if (held == 1) {
        cast_config(cfg);
        listeners_apply(l, link->ip, cfg);
    }
    return 0;
}

/* ---- bridge_listen: one more listener on the link, for a package that codes against it (WP2) --- */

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
    int port = default_port;
    char path[300], text[CONFIG_MAX], v[32], bad[100] = "";
    const char *env = getenv("TG_CONFIG_FILE");
    snprintf(path, sizeof path, "%s", env && *env ? env : TG_PATH_CONFIG "/screencast.conf");
    int cfd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = cfd < 0 ? -1 : read(cfd, text, sizeof text - 1);
    if (cfd >= 0) close(cfd);
    if (n > 0) {
        text[n] = 0;
        if (conf_value(text, conf_key, v, sizeof v)) port = port_or(conf_key, v, port, bad, sizeof bad);
    }
    char why[200];
    int fd = net_listen(g_link_ip, port, why, sizeof why);
    if (fd < 0) { vlog("%s", why); return; }
    vlog("listening on %s TCP %d", g_link_ip, port);
    static listen_arg_t arg;
    arg.fd = fd;
    arg.fn = fn;
    static pthread_t t;
    pthread_create(&t, NULL, listen_thread, &arg);
    pthread_detach(t);
}

static int serve_net(net_link_t link) {
    cast_cfg_t cfg;
    vlog("%s %s, interface %s, address %s", link.link, link.mode, link.ifname, link.ip);
    cast_config(&cfg);
    unsigned ifindex = if_nametoindex(link.ifname);
    struct in_addr ip;
    snprintf(g_link_ip, sizeof g_link_ip, "%s", link.ip);
    g_net_serving = 1;
    listeners_t l = { .tcp = -1, .udp = -1 };
    if (!g_exit && ifindex && inet_pton(AF_INET, link.ip, &ip) == 1) listeners_apply(&l, link.ip, &cfg);
    if (l.tcp < 0) {
        g_net_serving = 0;
        if (!ifindex) vlog("the network's interface is gone");
        return g_exit ? 0 : 1;
    }
    g_net_port = l.port;
    char hwhy[200] = "";
    if (http_serve(g_link_ip, hwhy, sizeof hwhy) < 0) vlog("HTTP: %s", hwhy);
    ready_write();
    watch_run_dir();
    int asked_usb = 0, asked_net = 0;
    take_requests(&asked_usb, &asked_net);
    if (asked_usb) usb_start();

    /* SIGCHLD stays its default: the probe is reaped with waitpid (SIG_IGN would auto-reap it) */
    net_probe_t probe = { 0 };
    uint64_t active = now_us(), check = 0;
    int rc = 0;
    while (!g_exit) {
        uint64_t now = now_us();
        if (probe_answer(&link, &l, &cfg, &probe)) break;
        if (now >= check && !probe.pid) {
            if (!net_link_matches(l.tcp, link.ifname, ifindex, ip)) {
                vlog("%s no longer has %s: restart Screen Cast on the new link", link.ifname, link.ip);
                break;
            }
            if (net_probe_start(&probe) < 0) {
                vlog("cannot run the network program: stopping");
                break;
            }
            check = now + TG_NETWORK_HOLD_POLL_MS * 1000ull;
        }
        status_update();
        if (atomic_load(&g_conn_count) > 0 || g_usb_running || asked_usb) active = now;
        take_requests(&asked_usb, &asked_net);
        if (asked_usb) { asked_usb = 0; usb_start(); active = now; }
        if (asked_net) { asked_net = 0; vlog("net: this bridge already serves the network"); }
        if (now - active >= TG_CAST_NET_IDLE_S * 1000000ull) {
            vlog("no viewer for %d s: leaving", TG_CAST_NET_IDLE_S);
            break;
        }
        struct pollfd pf[4] = { { l.tcp, POLLIN, 0 }, { l.udp, POLLIN, 0 },
                                { probe.pid ? net_probe_fd(&probe) : -1, POLLIN, 0 }, { g_inotify, POLLIN, 0 } };
        int wait_ms = probe.pid ? net_probe_wait_ms(&probe) : 1000;
        struct timespec ts = { wait_ms / 1000, wait_ms % 1000 * 1000000L };
        int r = ppoll(pf, 4, &ts, NULL);
        if (r < 0 && errno != EINTR) { vlog("poll: %s", strerror(errno)); rc = 1; break; }
        if (r <= 0) continue;
        if (probe_answer(&link, &l, &cfg, &probe)) break;
        if (pf[0].revents & (POLLERR | POLLHUP | POLLNVAL)) { vlog("the TCP listener failed"); rc = 1; break; }
        if (pf[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            vlog("discovery stopped: the UDP socket failed");
            close(l.udp);
            l.udp = -1;
        } else if (pf[1].revents & POLLIN) {
            if (net_discovery_handle(l.udp, l.port, ifindex, ip) > 0) active = now_us();
        }
        if (pf[3].revents & POLLIN) {
            char ev[4096];
            while (read(g_inotify, ev, sizeof ev) > 0) {}
            take_requests(&asked_usb, &asked_net);
        }
        if (pf[0].revents & POLLIN) {
            int fd = net_accept(l.tcp);
            if (fd >= 0) {
                struct sockaddr_in peer;
                socklen_t plen = sizeof peer;
                char addr[INET_ADDRSTRLEN] = "";
                if (getpeername(fd, (struct sockaddr *)&peer, &plen) == 0 && peer.sin_family == AF_INET)
                    inet_ntop(AF_INET, &peer.sin_addr, addr, sizeof addr);
                vlog("PC connected: a viewer thread for %s", addr);
                spawn_conn(fd, "TCP", addr);
            } else if (errno != EAGAIN && errno != EINTR && errno != ECONNABORTED && errno != EPROTO) {
                vlog("accept: %s", strerror(errno));
                usleep(200000);
            }
        }
    }
    vlog("stopping");
    g_exit = 1;              /* every viewer thread gets its DONE within stop_ms */
    ready_remove();
    http_stop();
    status_remove();
    if (l.udp >= 0) close(l.udp);
    close(l.tcp);
    if (g_inotify >= 0) close(g_inotify);
    net_probe_kill(&probe);
    /* the viewers get their DONE within stop_ms, then the threads are gone */
    uint64_t end = now_us() + TG_CAST_NET_STOP_MS * 1000ull;
    while (atomic_load(&g_conn_count) > 0 && now_us() < end) usleep(20000);
    if (atomic_load(&g_conn_count) > 0) vlog("%d connection thread(s) still running", atomic_load(&g_conn_count));
    if (!net_probe_reap(&probe, 200)) vlog("the network check %d does not exit", (int)probe.pid);
    /* DJI's library keeps binder threads that outlive disconnect and touch its statics */
    return rc;
}

/* ---- main ----------------------------------------------------------------------------------- */

static int launch_failed(const char *fmt, ...) {
    char why[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[screencast] %s\n", why);
    int fd = open(tmp_path(TG_FILE_BRIDGE_LOG), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd >= 0) {
        dprintf(fd, "%llu not serving: %s\n", (unsigned long long)(now_us() / 1000), why);
        close(fd);
    }
    return 1;
}

/* The DJI library: leaving without running exit handlers (it keeps binder threads). */
static int finish(int rc) {
    status_remove();
    if (g_log) fclose(g_log);
    if (g_live_used) _exit(rc);
    return rc;
}

int main(int argc, char **argv) {
    int only_net = argc == 2 && !strcmp(argv[1], "--network");
    int stop = argc == 2 && !strcmp(argv[1], "--stop");
    if (argc > 2 || (argc == 2 && !only_net && !stop)) {
        fprintf(stderr, "usage: %s [--network | --stop] (the PC chooses the source, size and rate in its HELO)\n", argv[0]);
        return 2;
    }
    const char *by = getenv("TG_LAUNCHED_BY");
    int tap = by && !strcmp(by, "menu");
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    g_lock = open(tmp_path(TG_FILE_SCREENCAST_LOCK), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    struct stat ls;
    if (g_lock < 0 || fstat(g_lock, &ls) < 0 || !S_ISREG(ls.st_mode) || ls.st_nlink != 1) {
        return launch_failed("cannot use %s: %s", tmp_path(TG_FILE_SCREENCAST_LOCK),
                             g_lock < 0 ? strerror(errno) : "not a regular file of its own");
    }
    uint64_t deadline = now_us() + 2 * NET_EXIT_MS * 1000ull;
    struct flock claim = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    while (fcntl(g_lock, F_SETLK, &claim) < 0) {
        if (errno != EAGAIN && errno != EACCES && errno != EINTR) {
            return launch_failed("cannot lock %s: %s", TG_FILE_SCREENCAST_LOCK, strerror(errno));
        }
        if (g_exit) return 0;
        int prev = take_over();
        if (prev < 0 || now_us() >= deadline) {
            return launch_failed("the running Screen Cast bridge does not exit");
        }
        if ((tap || stop) && prev > 0) {
            fprintf(stderr, "[screencast] stopped the running Screen Cast bridge\n");
            return 0;
        }
        if (!prev) usleep(50000);
    }
    if (stop) return 0;
    if (ftruncate(g_lock, 0) < 0) {
        return launch_failed("cannot write %s: %s", TG_FILE_SCREENCAST_LOCK, strerror(errno));
    }
    snprintf(g_log_path, sizeof g_log_path, "%s", tmp_path(TG_FILE_BRIDGE_LOG));
    char prevlog[300];
    snprintf(prevlog, sizeof prevlog, "%s.1", g_log_path);
    rename(g_log_path, prevlog);
    g_log = fopen(g_log_path, "we");
    void *quota = mmap(NULL, sizeof *g_quota, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    g_quota = quota == MAP_FAILED ? NULL : quota;

    net_link_t link;
    int net = 0;
    if (tap || only_net) net = net_current(&g_exit, &link);
    if (g_exit) return 0;
    if (only_net && !net) {
        vlog("not serving: the network mod has no link to give (switch Network on and wait for it to join)");
        if (g_log) fclose(g_log);
        return 1;
    }
    const char *mode = net ? "net\n" : "usb\n";
    if (pwrite(g_lock, mode, strlen(mode), 0) != (ssize_t)strlen(mode)) {
        vlog("cannot write %s: %s", TG_FILE_SCREENCAST_LOCK, strerror(errno));
        if (g_log) fclose(g_log);
        return 1;
    }
    vlog("mode %s", net ? (tap ? "network" : "network (asked)") : !tap ? "usb (asked)" : "usb (the network mod has no link to give)");
    status_put(TG_TONE_AMBER, "Starting…", net ? "Opening the network listener" : "Opening the USB video interface", "Starting", 0, "");
    int rc;
    if (net) {
        g_helo_s = TG_CAST_NET_HELLO_S;
        rc = serve_net(link);
    } else {
        rc = usb_session();
    }
    return finish(rc);
}
