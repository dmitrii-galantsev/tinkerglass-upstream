// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * fanout.c — one source subscription, one ring, a cursor per viewer (see fanout.h).
 *
 * First pass of the multi-viewer cast plan: the source thread here takes the frames from
 * liveview.c's or drone.c's queue and publishes them into the ring (one more copy than the plan's
 * "the callback copies out once" wants; the plan's shape is the target of a later pass).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fanout.h"
#include "tg_contract.h"

#define RING_FRAMES TG_LIMIT_LIVEVIEW_QUEUE_MAX
#define RING_BYTES  TG_LIMIT_LIVEVIEW_QUEUE_BYTES
#define DRONE_DEFAULT_SCALE 2
#define DRONE_DEFAULT_FPS 30

struct cast_viewer {
    char kind[8];
    char addr[INET_ADDRSTRLEN];
    int net;                    /* TCP or HTTP: counts toward viewers_max */
    uint32_t pixfmt;            /* served: H264 or NV12 */
    int scale, fps, w, h;
    uint32_t cursor;            /* last seq handed out */
    int has_cursor;
    int need_key;
    int alive;
    int ended;
    char why[200];
    unsigned long sent, dropped, keys;
    uint64_t lag_us;            /* sum of pts -> write delay the bridge reports */
    struct cast_viewer *next;
};

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static cast_frame *g_ring[RING_FRAMES];
static int g_head, g_count;
static size_t g_bytes;
static uint32_t g_seq;          /* last published seq */

static int g_src_open, g_src_opening, g_src_stop;
static uint32_t g_src_pixfmt;
static int g_src_scale, g_src_fps, g_src_w, g_src_h;
static int g_src_viewers;
static char g_src_why[200];     /* why the source ended, for cast_why */
static uint64_t g_linger_until;
static int g_linger_armed;
static pthread_t g_source_thread, g_reaper_thread;
static int g_threads_started;
static int g_reaper_started;
static cast_viewer *g_viewers;

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void *xmalloc(size_t n) { return malloc(n); }

static void frame_free(cast_frame *f) { free(f); }

void cast_unref(cast_frame *f) {
    if (!f) return;
    if (atomic_fetch_sub(&f->refs, 1) == 1) frame_free(f);
}

static void ring_evict_locked(void) {
    cast_frame *f = g_ring[g_head];
    g_head = (g_head + 1) % RING_FRAMES;
    g_count--;
    g_bytes -= f->n;
    cast_unref(f);
}

static void ring_flush_locked(void) {
    while (g_count) ring_evict_locked();
    g_bytes = 0;
}

static void set_why(cast_viewer *v, const char *why) {
    if (v->why[0]) return;
    snprintf(v->why, sizeof v->why, "%s", why);
    v->ended = 1;
}

void cast_publish(cast_frame *f) {
    if (!f) return;
    pthread_mutex_lock(&g_mu);
    if (!g_src_open) {
        pthread_mutex_unlock(&g_mu);
        cast_unref(f);
        return;
    }
    if (!f->seq) f->seq = ++g_seq;
    else g_seq = f->seq;
    /* the caps: the oldest frames go first; a frame larger than the whole ring is dropped */
    while (g_count && (g_count >= RING_FRAMES || g_bytes + f->n > RING_BYTES)) ring_evict_locked();
    if (f->n > RING_BYTES) {
        pthread_mutex_unlock(&g_mu);
        cast_unref(f);
        return;
    }
    if (!g_src_w && f->w > 0) { g_src_w = f->w; g_src_h = f->h; }
    g_ring[(g_head + g_count) % RING_FRAMES] = f;
    g_count++;
    g_bytes += f->n;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
}

/* ---- the source ------------------------------------------------------------------------- */

static void source_close_locked(void) {
    if (!g_src_open) return;
    g_src_open = 0;
    g_src_stop = 1;
    g_src_w = g_src_h = 0;
    g_src_viewers = 0;
    ring_flush_locked();
    pthread_cond_broadcast(&g_cv);
}

static void *source_thread(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (!g_src_open) {
            struct timespec wts;
            clock_gettime(CLOCK_REALTIME, &wts);
            wts.tv_nsec += 500 * 1000000L;
            if (wts.tv_nsec >= 1000000000L) { wts.tv_nsec -= 1000000000L; wts.tv_sec++; }
            pthread_cond_timedwait(&g_cv, &g_mu, &wts);
        }
        uint32_t pixfmt = g_src_pixfmt;
        pthread_mutex_unlock(&g_mu);
        while (1) {
            pthread_mutex_lock(&g_mu);
            int stop = !g_src_open;
            pthread_mutex_unlock(&g_mu);
            if (stop) break;
            if (pixfmt == SCREENCAST_PIXFMT_NV12) {
                dframe_t fr;
                int r = drone_next(&fr, 20);
                if (r < 0) {
                    pthread_mutex_lock(&g_mu);
                    if (g_src_open) { snprintf(g_src_why, sizeof g_src_why, "drone: the media data service died"); source_close_locked(); }
                    pthread_mutex_unlock(&g_mu);
                    break;
                }
                if (r == 0) continue;
                cast_frame *f = xmalloc(sizeof *f + fr.n);
                if (f) {
                    atomic_store(&f->refs, 1);
                    f->pts_us = fr.pts_us;
                    f->seq = 0;
                    f->key = 1;
                    f->w = fr.w;
                    f->h = fr.h;
                    f->n = fr.n;
                    memcpy(f->data, fr.data, fr.n);
                }
                free(fr.data);
                cast_publish(f);
            } else {
                au_t au;
                int r = liveview_next(&au, 20);
                if (r < 0) {
                    pthread_mutex_lock(&g_mu);
                    if (g_src_open) { snprintf(g_src_why, sizeof g_src_why, "liveview: the media data service died"); source_close_locked(); }
                    pthread_mutex_unlock(&g_mu);
                    break;
                }
                if (r == 0) continue;
                cast_frame *f = xmalloc(sizeof *f + au.n);
                if (f) {
                    atomic_store(&f->refs, 1);
                    f->pts_us = au.pts_us;
                    f->seq = 0;
                    f->key = au.key;
                    f->w = 0;
                    f->h = 0;
                    f->n = au.n;
                    memcpy(f->data, au.data, au.n);
                }
                free(au.data);
                cast_publish(f);
            }
        }
        /* the source's queues and the DJI subscription go with it; the ring's frames stay for the
         * viewers that still hold a reference */
        if (pixfmt == SCREENCAST_PIXFMT_NV12) drone_close();
        else liveview_close();
    }
    return NULL;
}

static void *reaper_thread(void *unused) {
    (void)unused;
    pthread_mutex_lock(&g_mu);
    for (;;) {
        if (g_linger_armed) {
            uint64_t t = now_ms();
            if (t >= g_linger_until && g_src_viewers == 0 && g_src_open && !g_src_stop) {
                g_linger_armed = 0;
                source_close_locked();
            }
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 100 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_nsec -= 1000000000L; ts.tv_sec++; }
        pthread_cond_timedwait(&g_cv, &g_mu, &ts);
    }
    return NULL;
}

/* MemAvailable of /proc/meminfo in MB; TG_TEST_MEMINFO names another file (the host tests). */
static long mem_available_mb(void) {
    const char *path = getenv("TG_TEST_MEMINFO");
    char def[] = "/proc/meminfo", line[256];
    int fd = open(path && *path ? path : def, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, line, sizeof line - 1);
    close(fd);
    if (n <= 0) return 0;
    line[n] = 0;
    char *p = strstr(line, "MemAvailable:");
    if (!p) p = strstr(line, "MemFree:");
    if (!p) return 0;
    p += strchr(p, ':') - p + 1;
    long kb = strtol(p, NULL, 10);
    return kb / 1024;
}

static int source_open(const char *kind, uint32_t pixfmt, int *scale, int *fps, char *why, size_t n) {
    (void)kind;
    if (pixfmt == SCREENCAST_PIXFMT_H264) {
        if (liveview_open(why, n) < 0) return -1;
        g_src_pixfmt = SCREENCAST_PIXFMT_H264;
        g_src_scale = 1;
        g_src_fps = TG_LIVEVIEW_FPS_HINT;
        g_src_w = TG_SCREEN_W;
        g_src_h = TG_SCREEN_H;
        return 0;
    }
    if (drone_open(*scale, *fps, why, n) < 0) return -1;
    g_src_pixfmt = SCREENCAST_PIXFMT_NV12;
    g_src_scale = *scale;
    g_src_fps = *fps;
    g_src_w = g_src_h = 0;
    return 0;
}

/* NV12: the first frame fixes the size INFO carries; the publisher learns it from that frame */
static int wait_shape(int ms) {
    uint64_t end = now_ms() + (uint64_t)ms;
    pthread_mutex_lock(&g_mu);
    while (g_src_w == 0 && g_src_open && !g_src_stop && now_ms() < end) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_nsec -= 1000000000L; ts.tv_sec++; }
        pthread_cond_timedwait(&g_cv, &g_mu, &ts);
    }
    int ok = g_src_w > 0;
    pthread_mutex_unlock(&g_mu);
    return ok ? 0 : -1;
}

/* join is called on a connection thread; source opening happens outside the lock (drone_open waits
 * for its first frame, the publisher needs the lock to hand it over). */
cast_viewer *cast_join(const char *kind, const char *addr, uint32_t pixfmt, int scale, int fps, char *why, size_t n) {
    if (!pixfmt) pixfmt = SCREENCAST_PIXFMT_H264;
    int net = strcmp(kind, "TCP") == 0 || strcmp(kind, "HTTP") == 0;
    if (pixfmt == SCREENCAST_PIXFMT_H264) {
        if (scale || fps) {
            snprintf(why, n, "the liveview stream has the size and rate the goggles encode it at: scale and fps must be 0");
            return NULL;
        }
    } else if (pixfmt != SCREENCAST_PIXFMT_NV12) {
        snprintf(why, n, "unsupported request: format %u, scale %d, %d fps", pixfmt, scale, fps);
        return NULL;
    }

    pthread_mutex_lock(&g_mu);
    while (g_src_opening) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_nsec -= 1000000000L; ts.tv_sec++; }
        pthread_cond_timedwait(&g_cv, &g_mu, &ts);
    }
    int n_net = 0, n_nv12 = 0, n_h264 = 0;
    for (cast_viewer *v = g_viewers; v; v = v->next) {
        if (!v->alive) continue;
        n_net += v->net;
        n_nv12 += v->pixfmt == SCREENCAST_PIXFMT_NV12;
        n_h264 += v->pixfmt == SCREENCAST_PIXFMT_H264;
    }
    long mem_mb = mem_available_mb();
    if (mem_mb && mem_mb < TG_CAST_NET_MEM_FLOOR_MB) {
        snprintf(why, n, "low memory: %ld MB available, a viewer needs %d MB", mem_mb, TG_CAST_NET_MEM_FLOOR_MB);
        pthread_mutex_unlock(&g_mu);
        return NULL;
    }
    if (net && n_net >= TG_CAST_NET_VIEWERS_MAX) {
        snprintf(why, n, "%d viewers already watch: the network allows %d", n_net, TG_CAST_NET_VIEWERS_MAX);
        pthread_mutex_unlock(&g_mu);
        return NULL;
    }
    uint32_t wanted_pixfmt = pixfmt;
    if (g_src_open) {
        /* one source at a time, one shape */
        if (wanted_pixfmt != g_src_pixfmt) {
            snprintf(why, n, "the cast runs the %s for %d viewers: ask for that, or stop them",
                     g_src_pixfmt == SCREENCAST_PIXFMT_NV12 ? "drone source" : "liveview",
                     g_src_pixfmt == SCREENCAST_PIXFMT_NV12 ? n_nv12 : n_h264);
            pthread_mutex_unlock(&g_mu);
            return NULL;
        }
        if (wanted_pixfmt == SCREENCAST_PIXFMT_NV12) {
            if (scale && scale != g_src_scale) {
                snprintf(why, n, "the drone source runs at %dx%d, %d fps for another viewer: ask for that",
                         g_src_w, g_src_h, g_src_fps);
                pthread_mutex_unlock(&g_mu);
                return NULL;
            }
            if (fps && fps != g_src_fps) {
                snprintf(why, n, "the drone source runs at %dx%d, %d fps for another viewer: ask for that",
                         g_src_w, g_src_h, g_src_fps);
                pthread_mutex_unlock(&g_mu);
                return NULL;
            }
        }
    } else {
        if (wanted_pixfmt == SCREENCAST_PIXFMT_NV12) {
            if (net && scale && scale != 4) {
                snprintf(why, n, "NV12 over the network needs --scale=4");
                pthread_mutex_unlock(&g_mu);
                return NULL;
            }
            scale = scale ? scale : net ? 4 : DRONE_DEFAULT_SCALE;
            fps = fps ? fps : DRONE_DEFAULT_FPS;
            static const int ok[] = TG_LIMIT_SCREENCAP_SCALES;
            int valid = 0;
            for (int i = 0; i < TG_LIMIT_SCREENCAP_SCALES_COUNT; i++) valid |= ok[i] == scale;
            if (!valid || fps < 1 || fps > TG_LIMIT_SCREENCAST_FPS_MAX) {
                snprintf(why, n, "unsupported request: scale %d, %d fps", scale, fps);
                pthread_mutex_unlock(&g_mu);
                return NULL;
            }
        }
    }
    if (wanted_pixfmt == SCREENCAST_PIXFMT_NV12 && n_nv12 >= TG_CAST_NET_NV12_VIEWERS_MAX) {
        snprintf(why, n, "%d viewers already watch the drone source: at most %d", n_nv12, TG_CAST_NET_NV12_VIEWERS_MAX);
        pthread_mutex_unlock(&g_mu);
        return NULL;
    }
    int first = !g_src_open && !g_src_opening;
    if (first) g_src_opening = 1;
    pthread_mutex_unlock(&g_mu);

    if (first) {
        char owhy[200] = "";
        int rc = source_open(kind, wanted_pixfmt, &scale, &fps, owhy, sizeof owhy);
        pthread_mutex_lock(&g_mu);
        g_src_opening = 0;
        if (rc == 0) {
            g_src_open = 1;
            g_src_stop = 0;
            g_src_pixfmt = wanted_pixfmt;
            g_src_scale = wanted_pixfmt == SCREENCAST_PIXFMT_NV12 ? scale : 1;
            g_src_fps = wanted_pixfmt == SCREENCAST_PIXFMT_NV12 ? fps : TG_LIVEVIEW_FPS_HINT;
            g_seq = 0;
            g_src_why[0] = 0;
            g_linger_armed = 0;
            ring_flush_locked();
            if (!g_threads_started) {
                pthread_create(&g_source_thread, NULL, source_thread, NULL);
                g_threads_started = 1;
            }
            if (!g_reaper_started) {
                pthread_create(&g_reaper_thread, NULL, reaper_thread, NULL);
                g_reaper_started = 1;
            }
        }
        pthread_cond_broadcast(&g_cv);
        pthread_mutex_unlock(&g_mu);
        if (rc < 0) {
            snprintf(why, n, "%s", owhy);
            return NULL;
        }
        if (wanted_pixfmt == SCREENCAST_PIXFMT_NV12 && wait_shape(TG_LIVEVIEW_CLEAN_FIRST_FRAME_MS + 1000) < 0) {
            snprintf(why, n, "drone: the first frame went away");
            return NULL;
        }
    }

    cast_viewer *v = calloc(1, sizeof *v);
    if (!v) {
        snprintf(why, n, "out of memory");
        return NULL;
    }
    snprintf(v->kind, sizeof v->kind, "%s", kind);
    snprintf(v->addr, sizeof v->addr, "%s", addr ? addr : "");
    v->net = net;
    v->pixfmt = wanted_pixfmt;
    pthread_mutex_lock(&g_mu);
    if (g_src_open) {
        v->w = g_src_w;
        v->h = g_src_h;
        v->fps = g_src_fps;
        v->scale = g_src_scale;
    } else {
        /* the source ended between the open and now */
        free(v);
        snprintf(why, n, "the source is gone");
        pthread_mutex_unlock(&g_mu);
        return NULL;
    }
    /* a new viewer starts at the next key frame */
    v->cursor = g_seq;
    v->has_cursor = 1;
    v->need_key = 1;
    v->alive = 1;
    v->next = g_viewers;
    g_viewers = v;
    g_src_viewers++;
    g_linger_armed = 0;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return v;
}

static void seek_cursor_locked(cast_viewer *v) {
    /* the viewer fell out of the ring: count what it missed and start over at a key frame */
    if (!g_count) return;
    uint32_t oldest = g_ring[g_head]->seq, newest = g_ring[(g_head + g_count - 1) % RING_FRAMES]->seq;
    if (!v->has_cursor) {
        v->cursor = newest;
        v->has_cursor = 1;
        v->need_key = 1;
        return;
    }
    if (v->cursor + 1 < oldest) {
        v->dropped += oldest - 1 - v->cursor;
        v->cursor = oldest - 1;
        v->need_key = 1;
    }
    (void)newest;
}

int cast_next(cast_viewer *v, cast_frame **out, int ms) {
    *out = NULL;
    uint64_t end = now_ms() + (uint64_t)(ms < 0 ? 0 : ms);
    pthread_mutex_lock(&g_mu);
    for (;;) {
        if (!v->alive) {
            set_why(v, v->why[0] ? v->why : "the bridge was stopped");
            pthread_mutex_unlock(&g_mu);
            return -1;
        }
        if (!g_src_open && g_src_why[0]) {
            set_why(v, g_src_why);
            pthread_mutex_unlock(&g_mu);
            return -1;
        }
        int choose = -1;
        int newest_i = g_count ? (g_head + g_count - 1) % RING_FRAMES : -1;
        seek_cursor_locked(v);
        for (int i = 0; i < g_count; i++) {
            int idx = (g_head + i) % RING_FRAMES;
            if (g_ring[idx]->seq > v->cursor) { choose = idx; break; }
        }
        if (choose >= 0 && v->need_key) {
            /* the first key frame at or after the cursor; the non-key frames before it are dropped */
            int key = -1;
            unsigned skipped = 0;
            for (int i = 0; i < g_count; i++) {
                int idx = (g_head + i) % RING_FRAMES;
                if (g_ring[idx]->seq <= v->cursor) continue;
                if (g_ring[idx]->key) { key = idx; break; }
                skipped++;
            }
            if (key < 0) {
                choose = -1;    /* wait for a key frame; the non-key ones are counted when it comes */
            } else {
                choose = key;
                v->dropped += skipped;
            }
        }
        if (choose >= 0 && !v->need_key && newest_i >= 0) {
            cast_frame *newest = g_ring[newest_i];
            cast_frame *cur = g_ring[choose];
            if (newest->pts_us > cur->pts_us && newest->pts_us - cur->pts_us > (uint64_t)TG_CAST_NET_VIEWER_LAG_MS * 1000u) {
                /* more than viewer_lag_ms behind a newer key frame: jump to it, count the skip */
                int key = -1;
                for (int i = g_count - 1; i >= 0; i--) {
                    int idx = (g_head + i) % RING_FRAMES;
                    if (g_ring[idx]->seq > v->cursor && g_ring[idx]->key) { key = idx; break; }
                }
                if (key >= 0 && key != choose) {
                    v->dropped += g_ring[key]->seq - v->cursor - 1;
                    choose = key;
                }
            }
        }
        if (choose >= 0) {
            cast_frame *f = g_ring[choose];
            atomic_fetch_add(&f->refs, 1);
            v->cursor = f->seq;
            v->has_cursor = 1;
            v->need_key = 0;
            v->sent++;
            if (f->key) v->keys++;
            *out = f;
            pthread_mutex_unlock(&g_mu);
            return 1;
        }
        uint64_t t = now_ms();
        if (t >= end) {
            pthread_mutex_unlock(&g_mu);
            return 0;
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t wait = end - t > 100 ? 100 : end - t;
        ts.tv_nsec += (long)wait * 1000000L;
        while (ts.tv_nsec >= 1000000000L) { ts.tv_nsec -= 1000000000L; ts.tv_sec++; }
        pthread_cond_timedwait(&g_cv, &g_mu, &ts);
    }
}

void cast_restart(cast_viewer *v) {
    pthread_mutex_lock(&g_mu);
    v->need_key = 1;
    pthread_mutex_unlock(&g_mu);
}

void cast_counters(cast_viewer *v, lv_counters_t *c) {
    lv_counters_t src;
    memset(&src, 0, sizeof src);
    if (g_src_pixfmt == SCREENCAST_PIXFMT_NV12) drone_counters(&src);
    else liveview_counters(&src);
    pthread_mutex_lock(&g_mu);
    c->callbacks = src.callbacks;
    c->dropped = src.dropped + v->dropped;
    c->queue = (unsigned)g_count;
    c->t = src.t ? src.t : now_us();
    pthread_mutex_unlock(&g_mu);
}

void cast_info(const cast_viewer *v, int *w, int *h, int *fps) {
    if (w) *w = v->w;
    if (h) *h = v->h;
    if (fps) *fps = v->fps;
}

const char *cast_why(const cast_viewer *v) { return v->why; }

void cast_leave(cast_viewer *v) {
    if (!v) return;
    pthread_mutex_lock(&g_mu);
    if (v->alive) {
        v->alive = 0;
        g_src_viewers--;
        for (cast_viewer **pp = &g_viewers; *pp; pp = &(*pp)->next) {
            if (*pp == v) { *pp = v->next; break; }
        }
        if (g_src_viewers == 0 && g_src_open) {
            g_linger_armed = 1;
            g_linger_until = now_ms() + TG_CAST_NET_LINGER_MS;
        }
        pthread_cond_broadcast(&g_cv);
    }
    pthread_mutex_unlock(&g_mu);
    free(v);
}

int cast_peers(cast_peer *out, int max) {
    int n = 0;
    pthread_mutex_lock(&g_mu);
    for (cast_viewer *v = g_viewers; v && n < max; v = v->next) {
        if (!v->alive) continue;
        memset(&out[n], 0, sizeof out[n]);
        snprintf(out[n].kind, sizeof out[n].kind, "%s", v->kind);
        snprintf(out[n].addr, sizeof out[n].addr, "%s", v->addr);
        out[n].pixfmt = v->pixfmt;
        n++;
    }
    pthread_mutex_unlock(&g_mu);
    return n;
}
