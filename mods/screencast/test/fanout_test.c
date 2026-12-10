// SPDX-License-Identifier: AGPL-3.0-or-later
/* fanout.c (bridge/fanout.c) with fake sources: three viewers get the same frames from one open,
 * each starts at a key frame, a slow viewer skips alone, the caps and the source rules refuse with
 * their reasons, the source closes linger_ms after the last viewer and not before, and the ring
 * stays within its caps. */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../bridge/fanout.c"

/* ---- fake sources -------------------------------------------------------------------------- */
static int g_lv_opens, g_lv_closes, g_drone_opens, g_drone_closes;

uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static int g_drone_scale = 2;
static unsigned long g_lv_frames;

int liveview_open(char *why, size_t n) { (void)why; (void)n; g_lv_opens++; return 0; }
int liveview_next(au_t *out, int ms) {
    usleep((useconds_t)(ms < 10 ? ms : 10) * 1000);
    static unsigned long n;
    n++;
    out->n = 64;
    out->data = malloc(out->n);
    /* a deterministic payload, so a frame shared by viewers hashes the same */
    for (size_t i = 0; i < out->n; i++) out->data[i] = (uint8_t)(n * 7 + i);
    out->pts_us = now_us();
    out->key = n == 1 || n % 4 == 0;
    g_lv_frames++;
    return 1;
}
void liveview_counters(lv_counters_t *c) { memset(c, 0, sizeof *c); c->t = now_us(); }
void liveview_restart(void) {}
void liveview_close(void) { g_lv_closes++; }

int drone_open(int scale, int fps, char *why, size_t n) {
    (void)fps; (void)why; (void)n;
    g_drone_opens++;
    g_drone_scale = scale;
    return 0;
}
int drone_next(dframe_t *out, int ms) {
    usleep((useconds_t)(ms < 10 ? ms : 10) * 1000);
    static unsigned long n;
    n++;
    out->w = (int)(TG_SCREEN_W / (unsigned)g_drone_scale & ~1u);
    out->h = (int)(TG_SCREEN_H / (unsigned)g_drone_scale & ~1u);
    out->n = (size_t)out->w * out->h * 3 / 2;
    out->data = calloc(1, out->n);
    out->pts_us = now_us();
    return 1;
}
void drone_counters(lv_counters_t *c) { memset(c, 0, sizeof *c); c->t = now_us(); }
void drone_close(void) { g_drone_closes++; }

/* ---- helpers ------------------------------------------------------------------------------- */
static cast_viewer *join(const char *kind, uint32_t pixfmt, int scale, int fps, char *why) {
    return cast_join(kind, "127.0.0.1", pixfmt, scale, fps, why, 200);
}
static void refuse(const char *kind, uint32_t pixfmt, int scale, int fps, const char *want) {
    char why[200] = "";
    cast_viewer *v = join(kind, pixfmt, scale, fps, why);
    assert(!v);
    assert(strstr(why, want));
}
static unsigned long hash(const cast_frame *f) {
    unsigned long h = 1469598103934665603ul;
    for (size_t i = 0; i < f->n; i++) { h ^= f->data[i]; h *= 1099511628211ul; }
    return h;
}
static void sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}
static void leave_all(cast_viewer **v, int n) {
    for (int i = 0; i < n; i++) { cast_leave(v[i]); v[i] = NULL; }
}
static long ring_frames(void) { long n; pthread_mutex_lock(&g_mu); n = g_count; pthread_mutex_unlock(&g_mu); return n; }
static size_t ring_bytes(void) { size_t n; pthread_mutex_lock(&g_mu); n = g_bytes; pthread_mutex_unlock(&g_mu); return n; }

/* ---- the tests ----------------------------------------------------------------------------- */
static int test_shared(void) {
    g_lv_opens = g_drone_opens = g_lv_closes = g_drone_closes = 0;
    char why[200];
    cast_viewer *v[3] = { join("TCP", SCREENCAST_PIXFMT_H264, 0, 0, why),
                          join("USB", SCREENCAST_PIXFMT_H264, 0, 0, why),
                          join("HTTP", SCREENCAST_PIXFMT_H264, 0, 0, why) };
    for (int i = 0; i < 3; i++) assert(v[i]);
    assert(g_lv_opens == 1);
    assert(g_drone_opens == 0);
    unsigned long h[3][64];
    uint32_t seq[3][64];
    int n[3] = { 0, 0, 0 };
    for (int round = 0; round < 40; round++) {
        for (int i = 0; i < 3; i++) {
            cast_frame *f = NULL;
            int r = cast_next(v[i], &f, 2000);
            assert(r == 1);
            if (round == 0) assert(f->key);
            if (n[i] < 64) { seq[i][n[i]] = f->seq; h[i][n[i]] = hash(f); n[i]++; }
            cast_unref(f);
        }
        /* the ring never holds more than its caps */
        assert(ring_frames() <= RING_FRAMES && ring_bytes() <= RING_BYTES);
    }
    /* every viewer saw the same frame for a seq they share */
    for (int i = 1; i < 3; i++) {
        int same = 0;
        for (int a = 0; a < n[0]; a++) for (int b = 0; b < n[i]; b++) if (seq[0][a] == seq[i][b]) { assert(h[0][a] == h[i][b]); same++; }
        assert(same > 0);
    }
    cast_peer peers[8];
    assert(cast_peers(peers, 8) == 3);
    /* viewers_max counts network viewers only (USB is one more) */
    cast_viewer *d = join("TCP", SCREENCAST_PIXFMT_H264, 0, 0, why);
    assert(d);
    cast_viewer *e = join("TCP", SCREENCAST_PIXFMT_H264, 0, 0, why);
    assert(e);
    refuse("TCP", SCREENCAST_PIXFMT_H264, 0, 0, "the network allows 4");
    leave_all((cast_viewer *[]){ d, e }, 2);
    int w = 0, hh = 0, fps = 0;
    cast_info(v[0], &w, &hh, &fps);
    assert(w == TG_SCREEN_W && hh == TG_SCREEN_H && fps == TG_LIVEVIEW_FPS_HINT);

    /* the liveview runs: a NV12 request is refused and names what runs */
    refuse("TCP", SCREENCAST_PIXFMT_NV12, 4, 30, "runs the liveview for 3 viewers");

    /* the source stays open while a viewer watches */
    sleep_ms(300);
    assert(g_lv_closes == 0 && g_src_open);

    /* linger: not before, and by linger + a second */
    leave_all(v, 3);
    assert(cast_peers(peers, 8) == 0);
    sleep_ms(TG_CAST_NET_LINGER_MS / 2);
    assert(g_lv_closes == 0);
    uint64_t t0 = now_ms();
    while (g_lv_closes == 0 && now_ms() - t0 < (uint64_t)TG_CAST_NET_LINGER_MS + 2000) sleep_ms(20);
    assert(g_lv_closes == 1);
    assert(now_ms() - t0 >= (uint64_t)TG_CAST_NET_LINGER_MS / 2 - 50);
    assert(!g_src_open);
    puts("fanout shared ok");
    return 0;
}

static int test_slow(void) {
    char why[200];
    cast_viewer *a = join("TCP", SCREENCAST_PIXFMT_H264, 0, 0, why);
    cast_viewer *b = join("TCP", SCREENCAST_PIXFMT_H264, 0, 0, why);
    cast_viewer *c = join("HTTP", SCREENCAST_PIXFMT_H264, 0, 0, why);
    assert(a && b && c);
    /* all three start */
    cast_viewer *all[3] = { a, b, c };
    for (int i = 0; i < 3; i++) {
        cast_frame *f = NULL;
        assert(cast_next(all[i], &f, 2000) == 1 && f->key);
        cast_unref(f);
    }
    /* a stops reading; b and c keep up and lose nothing */
    unsigned long sent_b0 = b->sent, sent_c0 = c->sent, drop_b0 = b->dropped;
    for (int i = 0; i < 150; i++) {
        cast_frame *f = NULL;
        assert(cast_next(b, &f, 2000) == 1);
        cast_unref(f);
        cast_frame *g = NULL;
        assert(cast_next(c, &g, 2000) == 1);
        cast_unref(g);
    }
    assert(b->sent - sent_b0 == 150 && c->sent - sent_c0 >= 150);
    assert(b->dropped == drop_b0);
    /* a resumes: at a key frame, with what it missed counted on it alone */
    cast_frame *f = NULL;
    assert(cast_next(a, &f, 2000) == 1 && f->key);
    assert(a->dropped > 0);
    cast_unref(f);
    assert(b->dropped == drop_b0);
    leave_all(all, 3);
    puts("fanout slow ok");
    return 0;
}

static int test_nv12(void) {
    g_drone_opens = 0;
    char why[200];
    cast_viewer *a = join("TCP", SCREENCAST_PIXFMT_NV12, 4, 30, why);
    assert(a);
    assert(g_drone_opens == 1 && g_drone_scale == 4);
    int w = 0, hh = 0, fps = 0;
    cast_info(a, &w, &hh, &fps);
    assert(w == (int)(TG_SCREEN_W / 4 & ~1u) && hh == (int)(TG_SCREEN_H / 4 & ~1u) && fps == 30);
    cast_frame *f = NULL;
    assert(cast_next(a, &f, 2000) == 1 && f->key && f->w == w && f->h == hh);
    cast_unref(f);
    /* another shape: the running one is named */
    refuse("TCP", SCREENCAST_PIXFMT_NV12, 2, 30, "the drone source runs at");
    /* a request for the defaults joins the running shape */
    cast_viewer *b = join("USB", SCREENCAST_PIXFMT_NV12, 0, 0, why);
    assert(b);
    assert(cast_next(b, &f, 2000) == 1 && f->key);
    cast_unref(f);
    /* the cap: two viewers of NV12 at most */
    refuse("TCP", SCREENCAST_PIXFMT_NV12, 4, 30, "at most 2");
    /* H.264 while NV12 runs is refused */
    refuse("TCP", SCREENCAST_PIXFMT_H264, 0, 0, "runs the drone source for 2 viewers");
    /* one leaves: the cap makes room, defaults still join */
    cast_leave(a);
    a = NULL;
    cast_viewer *c = join("TCP", SCREENCAST_PIXFMT_NV12, 0, 0, why);
    assert(c);
    cast_frame *g = NULL;
    assert(cast_next(c, &g, 2000) == 1);
    cast_unref(g);
    leave_all((cast_viewer *[]){ b, c }, 2);
    puts("fanout nv12 ok");
    return 0;
}

static int test_low_memory(void) {
    char dir[] = "/tmp/fanout-mem-XXXXXX";
    assert(mkdtemp(dir));
    char path[256];
    snprintf(path, sizeof path, "%s/meminfo", dir);
    FILE *f = fopen(path, "we");
    assert(f);
    fprintf(f, "MemTotal: 1000000 kB\nMemAvailable: 4096 kB\n");
    fclose(f);
    setenv("TG_TEST_MEMINFO", path, 1);
    refuse("TCP", SCREENCAST_PIXFMT_H264, 0, 0, "low memory: 4 MB available");
    /* enough memory again */
    f = fopen(path, "we");
    assert(f);
    fprintf(f, "MemTotal: 1000000 kB\nMemAvailable: 1000000 kB\n");
    fclose(f);
    char why[200];
    cast_viewer *v = join("TCP", SCREENCAST_PIXFMT_H264, 0, 0, why);
    assert(v);
    cast_leave(v);
    unlink(path);
    rmdir(dir);
    puts("fanout memory ok");
    return 0;
}

int main(int argc, char **argv) {
    const char *which = argc > 1 ? argv[1] : "shared";
    if (!strcmp(which, "shared")) return test_shared();
    if (!strcmp(which, "slow")) return test_slow();
    if (!strcmp(which, "nv12")) return test_nv12();
    if (!strcmp(which, "memory")) return test_low_memory();
    fprintf(stderr, "unknown test %s\n", which);
    return 2;
}
