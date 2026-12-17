// SPDX-License-Identifier: AGPL-3.0-or-later
/* cov4 <mhz> <seconds> <outdir> [options]: one continuous four-antenna stream for minutes, reduced on the fly to
 * covariances per window, with the head attitude from core.hub (README.md, "cov4"). cov4 --bench [seconds]: the
 * processing alone on synthetic samples, no radio. */
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include "radio.h"
#include "iq_pack.h"
#include "tg_hub.h"
#include "cov4_dsp.h"
#include "cov4_live.h"
#include "bearing.h"
#include "tg_contract.h"

static phase_options opts;
static int width;
static uint64_t remaining;

#ifndef HWCAP_ASIMDDP
#define HWCAP_ASIMDDP (1 << 20)
#endif

static volatile sig_atomic_t g_stop, g_signal;
static void on_signal(int s) { g_signal = s; g_stop = 1; }

static uint64_t mono_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }
static uint64_t clock_us(clockid_t c) { struct timespec t; clock_gettime(c, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }

/* ---- writer: blocks of BLK bytes per file, written by a thread of its own; when none is free, data is dropped and counted ---- */
#define BLK (256u * 1024u)
#define F_MAIN 0
#define F_DEC 1
#define F_SNAP 2
typedef struct { int file; uint8_t *p; uint32_t len; char path[512]; } job_t;
static struct {
    pthread_mutex_t mu; pthread_cond_t cv;
    job_t *q; unsigned qcap, qh, qt;
    uint8_t **pool; unsigned nfree;
    uint8_t *cur[2]; uint32_t curlen[2];
    int fd[2], done, err, snap_busy;
    uint64_t written[3], dropped[3], write_us;
    uint32_t write_max_us, qmax;
} W = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .fd = { -1, -1 } };

static int write_all(int fd, const uint8_t *p, uint32_t n, int file)
{
    const uint64_t t0 = mono_us();
    while (n) {
        const ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w; n -= (uint32_t)w;
        __atomic_add_fetch(&W.written[file], (uint64_t)w, __ATOMIC_RELAXED);
    }
    const uint64_t dt = mono_us() - t0;
    __atomic_add_fetch(&W.write_us, dt, __ATOMIC_RELAXED);
    if (dt > __atomic_load_n(&W.write_max_us, __ATOMIC_RELAXED)) __atomic_store_n(&W.write_max_us, (uint32_t)dt, __ATOMIC_RELAXED);
    return 0;
}

static void *writer(void *arg)
{
    (void)arg;
    uint64_t synced = mono_us();
    pthread_mutex_lock(&W.mu);
    for (;;) {
        while (W.qh == W.qt && !W.done) pthread_cond_wait(&W.cv, &W.mu);
        if (W.qh == W.qt && W.done) break;
        job_t j = W.q[W.qh % W.qcap];
        W.qh++;
        pthread_mutex_unlock(&W.mu);
        int bad = 0;
        if (j.file == F_SNAP) {
            const int fd = open(j.path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
            bad = fd < 0 || write_all(fd, j.p, j.len, F_SNAP) < 0;
            if (fd >= 0) close(fd);
        } else {
            bad = write_all(W.fd[j.file], j.p, j.len, j.file) < 0;
            if (j.file == F_MAIN && mono_us() - synced > 10000000u) { fdatasync(W.fd[F_MAIN]); synced = mono_us(); }
        }
        pthread_mutex_lock(&W.mu);
        if (bad) W.err = errno ? errno : EIO;
        if (j.file == F_SNAP) W.snap_busy = 0;
        else W.pool[W.nfree++] = j.p;
    }
    pthread_mutex_unlock(&W.mu);
    return NULL;
}

static void w_push(int file)                    /* the file's current block to the queue (with W.mu) */
{
    if (!W.cur[file] || !W.curlen[file]) return;
    W.q[W.qt % W.qcap] = (job_t){ file, W.cur[file], W.curlen[file], "" };
    W.qt++;
    if (W.qt - W.qh > W.qmax) W.qmax = W.qt - W.qh;
    W.cur[file] = NULL; W.curlen[file] = 0;
    pthread_cond_signal(&W.cv);
}

static void w_put(int file, const void *p, uint32_t n)
{
    const uint8_t *s = p;
    pthread_mutex_lock(&W.mu);
    if (!phase_reserve(&remaining, n)) { W.err = ENOSPC; g_stop = 1; pthread_mutex_unlock(&W.mu); return; }
    /* whole or not at all: half a record would put a reader out of step for the rest of the file */
    const uint32_t room = W.cur[file] ? BLK - W.curlen[file] : 0;
    if (n > room && (n - room + BLK - 1) / BLK > W.nfree) { W.dropped[file] += n; pthread_mutex_unlock(&W.mu); return; }
    while (n) {
        if (!W.cur[file]) {
            if (!W.nfree) { W.dropped[file] += n; break; }
            W.cur[file] = W.pool[--W.nfree]; W.curlen[file] = 0;
        }
        const uint32_t c = BLK - W.curlen[file] < n ? BLK - W.curlen[file] : n;
        memcpy(W.cur[file] + W.curlen[file], s, c);
        W.curlen[file] += c; s += c; n -= c;
        if (W.curlen[file] == BLK) w_push(file);
    }
    pthread_mutex_unlock(&W.mu);
}

static void w_flush(int file) { pthread_mutex_lock(&W.mu); w_push(file); pthread_mutex_unlock(&W.mu); }

static int w_snap(const char *path, uint8_t *p, uint32_t len)
{
    pthread_mutex_lock(&W.mu);
    const int ok = !W.snap_busy;
    if (ok) {
        W.snap_busy = 1;
        job_t j = { F_SNAP, p, len, "" };
        snprintf(j.path, sizeof j.path, "%s", path);
        W.q[W.qt % W.qcap] = j; W.qt++;
        pthread_cond_signal(&W.cv);
    }
    pthread_mutex_unlock(&W.mu);
    return ok ? 0 : -1;
}

static int snap_busy(void) { pthread_mutex_lock(&W.mu); const int b = W.snap_busy; pthread_mutex_unlock(&W.mu); return b; }


/* ---- records from the hub thread to the processing thread ---- */
#define AUXQ 512
typedef union { cov4_rec r; cov4_imu imu; cov4_event ev; cov4_mark mark; } aux_t;
static struct {
    pthread_mutex_t mu; aux_t q[AUXQ]; unsigned h, t;
    uint32_t imu, lost, dropped, marks; int state;
    phase_history history;
} A = { .mu = PTHREAD_MUTEX_INITIALIZER };

static void aux_put(const void *r, uint32_t n)
{
    pthread_mutex_lock(&A.mu);
    if (A.t - A.h < AUXQ) { memcpy(&A.q[A.t % AUXQ], r, n); A.t++; }
    else A.dropped++;
    pthread_mutex_unlock(&A.mu);
}

/* ---- --live FILE: a few numbers ten times a second for a viewer (Fox Hunt), from a thread of its own ---- */
static struct {
    pthread_mutex_t mu; cov4_live_acc acc;
    phase_batch batch; phase_result result; uint64_t last_us;
    phase_scan scan;
    int mhz;
    const char *path; int on, done; pthread_t th;
    uint64_t t_start, max_ms;
    uint32_t seq;
} LV = { .mu = PTHREAD_MUTEX_INITIALIZER };
enum { LV_SEARCH, LV_REC, LV_ENDING, LV_ENDED };
static int lv_state;
static const char *lv_err = "";
static uint32_t lv_seg, lv_restarts, lv_pauses, lv_flips, lv_gaps, lv_overruns;
static uint64_t lv_lost;
static int lv_gain;
#define LV_SET(v, x) __atomic_store_n(&(v), (x), __ATOMIC_RELAXED)
#define LV_GET(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)

static void live_write(void)
{
    if (!LV.path) return;
    static const char *const states[] = { "search", "recording", "ending", "ended" };
    static cov4_live_acc pending;
    static phase_batch prev, batch;
    static phase_history history;
    cov4_live_acc a = pending;
    batch = prev;
    pthread_mutex_lock(&LV.mu);
    prev = LV.batch;
    LV.batch.n = 0; LV.batch.samples = 0;
    pending = LV.acc;
    memset(&LV.acc, 0, sizeof LV.acc);
    pthread_mutex_unlock(&LV.mu);
    uint64_t written = 0, dropped = 0; uint32_t wmax, queue;
    pthread_mutex_lock(&W.mu);
    for (int k = 0; k < 3; k++) { written += __atomic_load_n(&W.written[k], __ATOMIC_RELAXED); dropped += W.dropped[k]; }
    wmax = LV_GET(W.write_max_us) / 1000u; queue = W.qt - W.qh;
    pthread_mutex_unlock(&W.mu);
    uint32_t imu; int hub;
    pthread_mutex_lock(&A.mu);
    imu = A.imu;
    history = A.history;
    pthread_mutex_unlock(&A.mu);
    hub = __atomic_load_n(&A.state, __ATOMIC_RELAXED);
    const uint64_t t0 = LV_GET(LV.t_start);
    const int gain = LV_GET(lv_gain);
    cov4_live_out o;
    const int have = cov4_live_get(&a, gain, &o);
    const uint64_t now = mono_us();
    const double dt = LV.last_us ? (now - LV.last_us) * .001 : TG_PHASE_HUNT_PERIOD_MS;
    LV.last_us = now;
    phase_result *r = &LV.result;
    phase_reduce(&batch, &opts, dt, r);
    phase_bearing fit = phase_fit(&LV.scan, &batch, &history, &opts, LV.mhz);
    const int ref = opts.v[PH_REF];
    double deg[3] = { 0 };
    for (int k = 0; k < 6; k++) {
        const int i = COV4_PI[k], j = COV4_PJ[k];
        if (i != ref && j != ref) continue;
        int slot = (i == ref ? j : i) - (i == ref);
        deg[slot] = (i == ref ? 1 : -1) * r->angle[k];
        o.ph[slot] = (int)lrint(deg[slot]);
        o.co[slot] = (int)lrint(100 * r->coherence[k]);
    }
    char b[1280], lv[768] = "";
    if (have) snprintf(lv, sizeof lv, "p=%d,%d,%d,%d\nclip=%d\nph=%d,%d,%d\nco=%d,%d,%d\n", o.p[0], o.p[1], o.p[2], o.p[3], o.clip,
                       o.ph[0], o.ph[1], o.ph[2], o.co[0], o.co[1], o.co[2]);
    else snprintf(lv, sizeof lv, "p=\nclip=0\nph=\nco=\n");
    int used = (int)strlen(lv);
    const uint64_t last = history.n ? history.samples[(history.n - 1) % PH_HISTORY].hub_t_us : t0;
    used += snprintf(lv + used, sizeof lv - used, "imu_stale=%d\n", t0 && now > last + TG_PHASE_IMU_STALE_MS * 1000);
    used += snprintf(lv + used, sizeof lv - used, "sweep=%.1f\n", floor(fit.sweep * 10) / 10);
    if (fit.spread >= 0) used += snprintf(lv + used, sizeof lv - used, "spread01=%.2f\n", fit.spread);
    if (fit.split >= 0) used += snprintf(lv + used, sizeof lv - used, "split=%.2f\n", fit.split);
    if (fit.ready)
        used += snprintf(lv + used, sizeof lv - used, "bearing=%.2f,%.4f,%.2f,%.4f\n", fit.best.yaw, fit.best.r, fit.next.yaw, fit.next.r);
    double q[4], att[3];
    if (batch.n && phase_pose(&history, llround(batch.origin_us) + batch.time_us[batch.n / 2], q)) {
        phase_ypr(q, att);
        used += snprintf(lv + used, sizeof lv - used, "att=%.3f,%.3f,%.3f\n", att[0], att[1], att[2]);
    }
    used += snprintf(lv + used, sizeof lv - used, "ref=%d\ndeg=%.4f,%.4f,%.4f\nvalid=%u\nph01=%.4f\nrate=%.3f\nwindows=%u\n",
                     ref, deg[0], deg[1], deg[2], r->valid, r->angle[0], dt > 0 ? batch.samples / (1000 * dt) : 0, batch.n);
    for (int k = 0; k < 6 && used > 0 && used < (int)sizeof lv; k++)
        used += snprintf(lv + used, sizeof lv - used, "pair%d%d=%.4f,%.4f,%.4f\n", COV4_PI[k], COV4_PJ[k],
                         r->angle[k], r->coherence[k], r->valid & (1u << k) ? r->track[k] : 0);
    const int n = snprintf(b, sizeof b, "seq=%u\nstate=%s\npid=%d\nerr=%s\nt_ms=%llu\nmax_ms=%llu\ngain=%d\nseg=%u\nrestarts=%u\npauses=%u\n"
                           "flips=%u\ngaps=%u\nlost=%llu\noverruns=%u\ndropped=%llu\nwritten=%llu\nwrite_max_ms=%u\nqueue=%u\nimu=%u\nhub=%d\n%s",
                           ++LV.seq, states[LV_GET(lv_state)], (int)getpid(), LV_GET(lv_err),
                           (unsigned long long)(t0 ? (mono_us() - t0) / 1000u : 0), (unsigned long long)LV.max_ms, gain, LV_GET(lv_seg),
                           LV_GET(lv_restarts), LV_GET(lv_pauses), LV_GET(lv_flips), LV_GET(lv_gaps), (unsigned long long)LV_GET(lv_lost),
                           LV_GET(lv_overruns), (unsigned long long)dropped, (unsigned long long)written, wmax, queue, imu, hub, lv);
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", LV.path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    const int ok = n > 0 && n < (int)sizeof b && write(fd, b, (size_t)n) == n;
    close(fd);
    if (ok) rename(tmp, LV.path); else unlink(tmp);
}

static void *live_main(void *arg)
{
    (void)arg;
    while (!LV_GET(LV.done)) { live_write(); usleep((unsigned)TG_PHASE_HUNT_PERIOD_MS * 1000); }
    return NULL;
}

static void live_end(const char *err)              /* the last state, from the main thread once the others ended */
{
    if (LV.on) { LV_SET(LV.done, 1); pthread_join(LV.th, NULL); LV.on = 0; }
    if (err && *err && !*LV_GET(lv_err)) LV_SET(lv_err, err);
    LV_SET(lv_state, LV_ENDED);
    live_write();
}

static void emit(void *ctx, int file, const void *p, uint32_t n)
{
    (void)ctx;
    if (LV.path && file == F_MAIN && n >= sizeof(cov4_win) && ((const cov4_rec *)p)->type == COV4_WIN) {
        pthread_mutex_lock(&LV.mu);
        cov4_live_add(&LV.acc, p);
        phase_add(&LV.batch, p);
        pthread_mutex_unlock(&LV.mu);
    }
    w_put(file, p, n);
}

static void event_rec(cov4_event *e, uint64_t stream, const char *fmt, va_list ap)
{
    memset(e, 0, sizeof *e);
    e->r.type = COV4_EVENT;
    e->t_us = mono_us(); e->stream = stream;
    vsnprintf(e->text, sizeof e->text, fmt, ap);
    const uint32_t len = (uint32_t)(offsetof(cov4_event, text) + strlen(e->text) + 1);
    e->r.len = (uint16_t)((len + 7u) & ~7u);
}

static void aux_event(const char *fmt, ...)
{
    cov4_event e; va_list ap; va_start(ap, fmt); event_rec(&e, 0, fmt, ap); va_end(ap);
    aux_put(&e, sizeof e);
}

static uint64_t g_stream_now, g_t0;
static void event(const char *fmt, ...)         /* processing thread only */
{
    cov4_event e; va_list ap; va_start(ap, fmt); event_rec(&e, g_stream_now, fmt, ap); va_end(ap);
    w_put(F_MAIN, &e, e.r.len);
    printf("event: %s\n", e.text);
    fflush(stdout);
}

static void *hub_main(void *arg)
{
    (void)arg;
    int said = 0;
    uint32_t last = 0; int have = 0;
    while (!g_stop) {
        int st;
        tg_hub_welcome w;
        const int fd = tg_hub_open("cov4", &w, &st);
        if (fd >= 0 && (st = tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU)) != TG_HUB_OK) tg_hub_close(fd);
        else if (fd >= 0) {
            aux_event("hub: subscribed (hub pid %u)", w.hub_pid);
            said = 0;
            __atomic_store_n(&A.state, TG_HUB_OK, __ATOMIC_RELAXED);
            tg_hub_msg m;
            int r;
            while (!g_stop && (r = tg_hub_recv(fd, &m, 100)) >= 0) {
                if (!r) continue;
                if (m.hdr.type == TG_HUB_SAMPLE && m.hdr.topic == TG_HUB_TOPIC_IMU) {
                    cov4_imu c;
                    memset(&c, 0, sizeof c);
                    c.r.type = COV4_IMU; c.r.len = sizeof c;
                    c.recv_us = mono_us(); c.seq = m.hdr.seq; c.mcu_t_us = m.u.imu.mcu_t_us; c.hub_t_us = m.u.imu.t_us;
                    c.q[0] = m.u.imu.w; c.q[1] = m.u.imu.x; c.q[2] = m.u.imu.y; c.q[3] = m.u.imu.z;
                    pthread_mutex_lock(&A.mu);
                    if (have && c.seq != last + 1) A.lost += c.seq - last - 1;
                    A.imu++;
                    A.history.samples[A.history.n++ % PH_HISTORY] = c;
                    pthread_mutex_unlock(&A.mu);
                    last = c.seq; have = 1;
                    aux_put(&c, sizeof c);
                } else if (m.hdr.type == TG_HUB_EVENT) {
                    __atomic_store_n(&A.state, m.hdr.status, __ATOMIC_RELAXED);
                    aux_event("hub: %s", tg_hub_strerror(m.hdr.status));
                }
            }
            tg_hub_close(fd);
            if (g_stop) break;
            aux_event("hub: connection lost");
            st = TG_HUB_E_IO;
        }
        __atomic_store_n(&A.state, st, __ATOMIC_RELAXED);
        if (!said) { aux_event("hub: none (%s), retrying every second", tg_hub_strerror(st)); said = 1; }
        for (int i = 0; i < 10 && !g_stop; i++) usleep(100000);
    }
    return NULL;
}

/* What the hub and key threads queued, into the file; also while no frame comes, or the queue fills in 5 s */
static void aux_drain(void)
{
    aux_t a;
    for (;;) {
        pthread_mutex_lock(&A.mu);
        const int got = A.h != A.t;
        if (got) { a = A.q[A.h % AUXQ]; A.h++; }
        pthread_mutex_unlock(&A.mu);
        if (!got) break;
        if (a.r.type == COV4_EVENT) { a.ev.stream = g_stream_now; printf("event: %s\n", a.ev.text); }
        else if (a.r.type == COV4_MARK && a.mark.value == 1)
            printf("mark: key %u on event%u at %.3f s\n", a.mark.code, a.mark.dev, ((double)a.mark.ev_us - (double)g_t0) * 1e-6);
        w_put(F_MAIN, &a, a.r.len);
    }
}

/* Button presses as marks: every /dev/input/event* read only, never grabbed (evdev gives every reader its own copy),
 * timestamps on CLOCK_MONOTONIC for this reader only (EVIOCSCLOCKID is per open file) */
static void *keys_main(void *arg)
{
    (void)arg;
    struct pollfd pf[16]; int dev[16], n = 0;
    DIR *d = opendir(TG_PATH_INPUT_DIR);
    for (struct dirent *e; d && n < 16 && (e = readdir(d));) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char p[320];
        snprintf(p, sizeof p, "%s/%s", TG_PATH_INPUT_DIR, e->d_name);
        const int fd = open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) continue;
        int clk = CLOCK_MONOTONIC;
        if (ioctl(fd, EVIOCSCLOCKID, &clk) < 0) { close(fd); continue; }
        pf[n] = (struct pollfd){ fd, POLLIN, 0 };
        dev[n++] = atoi(e->d_name + 5);
    }
    if (d) closedir(d);
    aux_event("keys: reading %d input devices (marks)", n);
    while (!g_stop && n) {
        const int r = poll(pf, (nfds_t)n, 100);
        if (r <= 0) continue;
        for (int i = 0; i < n; i++) {
            if (!(pf[i].revents & POLLIN)) continue;
            struct input_event ev;
            while (read(pf[i].fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
                if (ev.type != EV_KEY) continue;
                cov4_mark m;
                memset(&m, 0, sizeof m);
                m.r.type = COV4_MARK; m.r.len = sizeof m;
                m.dev = (uint16_t)dev[i]; m.code = ev.code; m.value = ev.value;
                m.ev_us = (uint64_t)ev.input_event_sec * 1000000u + (uint64_t)ev.input_event_usec;
                m.recv_us = mono_us();
                pthread_mutex_lock(&A.mu);
                A.marks++;
                pthread_mutex_unlock(&A.mu);
                aux_put(&m, sizeof m);
            }
        }
    }
    for (int i = 0; i < n; i++) close(pf[i].fd);
    return NULL;
}

/* ---- options ---- */
typedef struct {
    int mhz; double secs; const char *out;
    uint32_t win, dec, bins, bin_every, snap_ms, snap_period, buf_mb, peak;
    int gain, gain_fixed, hub, keys, impl;
    const char *live;
} opt_t;

static void usage(void)
{
    puts("usage: cov4 <mhz> <seconds> <outdir> [--win N] [--dec N] [--snap MS PERIOD_S] [--bins K [--bin-every M]]\n"
         "            [--gain G | --peak P] [--buf MB] [--no-hub] [--no-keys] [--live FILE] [--impl dot|mull|scalar]\n"
         "       cov4 --bench [seconds] [--win N] [--dec N] [--bins K [--bin-every M]] [--impl ...]");
}

static int parse(int c, char **v, int from, opt_t *o)
{
    for (int i = from; i < c; i++) {
        const char *a = v[i];
        const int more = i + 1 < c;
        if (!strcmp(a, "--win") && more) o->win = (uint32_t)atoi(v[++i]);
        else if (!strcmp(a, "--dec") && more) o->dec = (uint32_t)atoi(v[++i]);
        else if (!strcmp(a, "--bins") && more) o->bins = (uint32_t)atoi(v[++i]);
        else if (!strcmp(a, "--bin-every") && more) o->bin_every = (uint32_t)atoi(v[++i]);
        else if (!strcmp(a, "--snap") && i + 2 < c) { o->snap_ms = (uint32_t)atoi(v[++i]); o->snap_period = (uint32_t)atoi(v[++i]); }
        else if (!strcmp(a, "--gain") && more) { o->gain = atoi(v[++i]); o->gain_fixed = 1; }
        else if (!strcmp(a, "--peak") && more) o->peak = (uint32_t)atoi(v[++i]);
        else if (!strcmp(a, "--buf") && more) o->buf_mb = (uint32_t)atoi(v[++i]);
        else if (!strcmp(a, "--no-hub")) o->hub = 0;
        else if (!strcmp(a, "--no-keys")) o->keys = 0;
        else if (!strcmp(a, "--live") && more) o->live = v[++i];
        else if (!strcmp(a, "--impl") && more) { i++; o->impl = !strcmp(v[i], "dot") ? COV4_IMPL_DOT : !strcmp(v[i], "mull") ? COV4_IMPL_MULL : COV4_IMPL_SCALAR; }
        else { printf("unknown option %s\n", a); return -1; }
    }
    if (o->win < 64 || o->win > 1u << 22) { puts("--win: 64 .. 4194304 samples"); return -1; }
    if (o->dec > 256) { puts("--dec: 0 .. 256"); return -1; }
    if (o->bins && (o->bins < 2 || o->bins > 512 || (o->bins & (o->bins - 1)) || o->bins > o->win)) { puts("--bins: a power of two, 2 .. 512 (a record holds 64 KiB), at most the window"); return -1; }
    if (o->snap_ms && (o->snap_ms > 400 || o->snap_period * 1000u < o->snap_ms * 4u)) { puts("--snap: at most 400 ms, the period at least 4 x the snapshot"); return -1; }
    if (o->gain_fixed && (o->gain < RADIO_GAIN_MIN || o->gain > RADIO_GAIN_MAX)) { puts("--gain: -40 .. 40"); return -1; }
    return 0;
}

static int impl_default(void)
{
#ifdef __aarch64__
    return (getauxval(AT_HWCAP) & HWCAP_ASIMDDP) ? COV4_IMPL_DOT : COV4_IMPL_MULL;
#else
    return COV4_IMPL_SCALAR;
#endif
}
static const char *impl_name(int i) { return i == COV4_IMPL_DOT ? "dot" : i == COV4_IMPL_MULL ? "mull" : "scalar"; }

/* ---- bench: frames of synthetic samples through the processing, as fast as it goes ---- */
static void null_emit(void *ctx, int file, const void *p, uint32_t n) { (void)file; (void)p; *(uint64_t *)ctx += n; }

static int bench(const opt_t *o)
{
    const uint32_t fs = (RADIO_FRAME_MAX - 1024u - (uint32_t)sizeof(struct iqp_frame_hdr)) / 8u, nf = 64;
    int8_t *buf = malloc((size_t)fs * nf * 8u);
    if (!buf) return 1;
    uint32_t r = 12345;
    for (size_t k = 0; k < (size_t)fs * nf * 8u; k++) { r = r * 1664525u + 1013904223u; buf[k] = (int8_t)(r >> 24); }
    uint64_t bytes = 0;
    cov4_proc p;
    if (cov4_proc_init(&p, o->win, o->dec, o->impl, null_emit, &bytes) < 0) return 1;
    cov4_bins_st b;
    if (o->bins) { if (cov4_bins_init(&b, o->bins, o->bin_every) < 0) return 1; p.bins = &b; }
    const uint64_t c0 = clock_us(CLOCK_THREAD_CPUTIME_ID), t0 = mono_us();
    uint64_t samples = 0;
    while (mono_us() - t0 < (uint64_t)(o->secs * 1e6)) {
        for (uint32_t f = 0; f < nf; f++) cov4_proc_frame(&p, buf + (size_t)f * fs * 8u, fs, 0, 0, 0, 0);
        samples += (uint64_t)fs * nf;
    }
    const double cpu = (double)(clock_us(CLOCK_THREAD_CPUTIME_ID) - c0) * 1e-6;
    printf("bench %s: win %u dec %u bins %u/%u: %.1f MS/s on one core, %.1f %% of a core at 15.36 MS/s, %.2f MB/s of records\n",
           impl_name(o->impl), o->win, o->dec, o->bins, o->bins ? o->bin_every : 0, samples / cpu * 1e-6, 15.36e6 / (samples / cpu) * 100,
           bytes / cpu * (15.36e6 / (samples / cpu)) * 1e-6);
    return 0;
}

/* ---- gain: as cap4, rounds of 0.4 s toward a peak on the 16-bit scale, then the stream starts with it ---- */
static void event(const char *fmt, ...);
static int gain_search(int mhz, int *gain, uint32_t target)
{
    const uint32_t flags = (width == 20 ? RADIO_FLAGS_20 : RADIO_FLAGS) | IQP_F_FOUR;
    for (int round = 0; round < 6 && !g_stop; round++) {
        radio_gain(*gain);
        LV_SET(lv_gain, *gain);
        event("radio: tune %d MHz at gain %d (gain round %d: a receiver start, new sign epoch)", mhz, *gain, round);
        if (radio_tune(mhz) < 0) return -1;
        if (radio_start(RADIO_ALL, flags) < 0) return -1;
        int pk = 0; const uint64_t t0 = mono_us();
        while (mono_us() - t0 < 400000u) { radio_frame_t *f = radio_next(1000); if (!f) break; if (mono_us() - t0 > 200000u && f->u.h.peak > pk) pk = f->u.h.peak; radio_done(); aux_drain(); }
        radio_stop();
        const int step = pk >= 2000 ? -12 : (int)lrint(20 * log10((double)target / (pk < 16 ? 16 : pk)));
        event("radio: gain round %d at gain %d: peak %d (stream stopped)", round, *gain, pk);
        if (abs(step) < 3) return 0;
        *gain += step; *gain = *gain < RADIO_GAIN_MIN ? RADIO_GAIN_MIN : *gain > 35 ? 35 : *gain;
    }
    return 0;
}

static int under(const char *path, const char *dir) { const size_t n = strlen(dir); return !strncmp(path, dir, n) && (path[n] == '/' || !path[n]); }

static int capture(int c, char **v)
{
    opt_t o = { .win = 15360, .bin_every = 16, .buf_mb = 4, .peak = 1000, .hub = 1, .keys = 1, .impl = -1 };
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (c >= 2 && !strcmp(v[1], "--bench")) {
        o.secs = c >= 3 && v[2][0] != '-' ? atof(v[2]) : 3;
        if (parse(c, v, c >= 3 && v[2][0] != '-' ? 3 : 2, &o) < 0) return 2;
        if (o.impl < 0) o.impl = impl_default();
        return bench(&o);
    }
    if (c < 4) { usage(); return 2; }
    o.mhz = atoi(v[1]); o.secs = atof(v[2]); o.out = v[3];
    if (parse(c, v, 4, &o) < 0) { usage(); return 2; }
    if (o.impl < 0) o.impl = impl_default();
    if (o.mhz < 5470 || o.mhz > 5969 || o.secs <= 0 || o.secs > 4 * 3600) { puts("mhz 5470..5969, seconds 0..14400"); return 2; }

    /* room: records, decimated stream, snapshots */
    const double per_s = 15.36e6 / o.win * (sizeof(cov4_win) + (o.bins ? sizeof(cov4_bins) + o.bins * 64.0 : 0)) + 200 * 48 + 400 +
                         (o.dec ? 15.36e6 / o.dec * 16 : 0) + (o.snap_ms ? o.snap_ms * 15360.0 * 8 / o.snap_period : 0);
    remaining = (uint64_t)opts.v[PH_MB] << 20;
    o.secs = fmin(o.secs, floor((remaining - 65536) / (per_s * 1.1)));
    const double need = per_s * o.secs;
    struct statvfs fsv;
    if (statvfs(o.out, &fsv) < 0) { printf("no directory %s\n", o.out); return 1; }
    const double room = (double)fsv.f_bavail * fsv.f_frsize;
    printf("expect %.1f MB (%.2f MB/s); %.0f MB free in %s\n", need * 1e-6, per_s * 1e-6, room * 1e-6, o.out);
    LV.path = o.live; LV.max_ms = (uint64_t)(o.secs * 1000); LV.mhz = o.mhz;
    if (need > room - 100e6) { puts("not enough room"); live_end("room"); return 1; }
    if (under(o.out, "/data") && need > 64e6) { puts("more than 64 MB under /data: use the SD card"); live_end("room"); return 1; }

    char path[512];
    snprintf(path, sizeof path, "%s/cov.bin", o.out);
    W.fd[F_MAIN] = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (W.fd[F_MAIN] < 0) { printf("cannot create %s: %s\n", path, strerror(errno)); live_end("card"); return 1; }
    if (o.dec) {
        snprintf(path, sizeof path, "%s/dec.bin", o.out);
        W.fd[F_DEC] = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (W.fd[F_DEC] < 0) { printf("cannot create %s: %s\n", path, strerror(errno)); live_end("card"); return 1; }
    }
    const unsigned nblk = o.buf_mb * 4u < 8u ? 8u : o.buf_mb * 4u;
    W.pool = malloc(nblk * sizeof *W.pool); W.qcap = nblk + 8; W.q = calloc(W.qcap, sizeof *W.q);
    if (!W.pool || !W.q) return 1;
    for (unsigned i = 0; i < nblk; i++) { if (!(W.pool[i] = malloc(BLK))) { puts("no memory for the buffer"); return 1; } memset(W.pool[i], 0, BLK); }
    W.nfree = nblk;
    const uint32_t snap_samples = o.snap_ms * 15360u;
    uint8_t *snapbuf = NULL;
    if (snap_samples && !(snapbuf = malloc((size_t)snap_samples * 8u))) { puts("no memory for the snapshot"); return 1; }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL);
    signal(SIGHUP, SIG_IGN);             /* untethered: the adb session may go */
    signal(SIGPIPE, SIG_IGN);

    pthread_t wt, ht, kt;
    if (pthread_create(&wt, NULL, writer, NULL) != 0) return 1;
    if (LV.path) LV.on = pthread_create(&LV.th, NULL, live_main, NULL) == 0;
    if (LV.path && !LV.on) return 1;
    int gain = o.gain_fixed ? o.gain : 20, rc = 0;
    cov4_hdr h;
    memset(&h, 0, sizeof h);
    h.magic = COV4_MAGIC; h.version = COV4_VERSION; h.hdr_bytes = sizeof h; h.kind = COV4_KIND_MAIN;
    h.rate_hz = 15360000u; h.window = o.win; h.mhz = (uint32_t)o.mhz; h.gain = RADIO_GAIN_NONE; h.dec = o.dec;
    h.bins = o.bins; h.bin_every = o.bins ? o.bin_every : 0;
    h.flags = (o.impl == COV4_IMPL_DOT ? COV4_F_DOTPROD : 0) | (o.hub ? COV4_F_HUB : 0) | (o.gain_fixed ? COV4_F_FIXED : 0);
    h.snap_ms = o.snap_ms; h.snap_period_s = o.snap_period;
    h.frame_samples = (RADIO_FRAME_MAX - 1024u - (uint32_t)sizeof(struct iqp_frame_hdr)) / 8u;
    {
        char rp[512]; ssize_t n = readlink("/proc/self/exe", rp, sizeof rp - 8);
        if (n > 0) {
            rp[n] = 0; char *s = strrchr(rp, '/'); if (s) strcpy(s + 1, "REV"); else rp[0] = 0;
            FILE *f = rp[0] ? fopen(rp, "r") : NULL;
            if (f) { if (fgets(h.rev, sizeof h.rev, f)) h.rev[strcspn(h.rev, "\n")] = 0; fclose(f); }
        }
    }
    h.t0_mono_us = g_t0 = mono_us(); h.t0_real_us = clock_us(CLOCK_REALTIME);
    w_put(F_MAIN, &h, sizeof h);
    if (o.dec) { cov4_hdr hd = h; hd.kind = COV4_KIND_DEC; w_put(F_DEC, &hd, sizeof hd); }
    if (o.hub && pthread_create(&ht, NULL, hub_main, NULL) != 0) o.hub = 0;
    if (o.keys && pthread_create(&kt, NULL, keys_main, NULL) != 0) o.keys = 0;

    cov4_proc p;
    cov4_bins_st bins;
    if (cov4_proc_init(&p, o.win, o.dec, o.impl, emit, NULL) < 0) { puts("processing: no memory"); LV_SET(lv_err, "mem"); g_stop = 1; rc = 1; }
    if (o.bins) { if (cov4_bins_init(&bins, o.bins, o.bin_every) < 0) { puts("bins: no memory"); LV_SET(lv_err, "mem"); g_stop = 1; rc = 1; } else p.bins = &bins; }

    const int opened = !g_stop && radio_open() == 0;
    if (!opened) { if (!g_stop) { puts("no radio"); LV_SET(lv_err, "radio"); } g_stop = 1; rc = 1; }
    LV_SET(lv_gain, gain);
    if (!g_stop && !o.gain_fixed && gain_search(o.mhz, &gain, o.peak) < 0) { puts("gain search failed"); LV_SET(lv_err, "radio"); g_stop = 1; rc = 1; }
    LV_SET(lv_gain, gain);
    /* the stream starts at this gain, set while idle: no gapless change inside it. The stream's start opens the
     * receive window the whole run keeps: one sign epoch. */
    if (!g_stop) {
        radio_gain(gain);
        event("radio: tune %d MHz at gain %d (the run's receiver start, sign epoch of the stream)", o.mhz, gain);
        if (radio_tune(o.mhz) < 0) { puts("tune failed"); LV_SET(lv_err, "radio"); g_stop = 1; rc = 1; }
    }
    p.gain = (int8_t)gain;

    printf("cov4: %d MHz, gain %d (%s), window %u, dec %u, bins %u, %s, %.0f s into %s\n", o.mhz, gain,
           o.gain_fixed ? "given" : "searched", o.win, o.dec, o.bins, impl_name(o.impl), o.secs, o.out);
    const uint32_t flags = (width == 20 ? RADIO_FLAGS_20 : RADIO_FLAGS) | IQP_F_FOUR;
    if (!g_stop && radio_start(RADIO_ALL, flags) < 0) { puts("start failed"); LV_SET(lv_err, "radio"); g_stop = 1; rc = 1; }
    const uint64_t t_start = mono_us(), t_end = t_start + (uint64_t)(o.secs * 1e6);
    const uint64_t cpu0 = clock_us(CLOCK_THREAD_CPUTIME_ID);
    if (!g_stop) {
        event("stream: start, gain %d, held for the run", gain);
        LV_SET(LV.t_start, t_start);
        LV_SET(lv_state, LV_REC);
    }

    uint16_t seq = 0; int have_seq = 0, silent = 0;
    uint64_t last_data = t_start, last_stat = t_start, last_print = t_start, seq_missing = 0, frames_other = 0;
    radio_stats_t rs0; memset(&rs0, 0, sizeof rs0);
    uint64_t seg_pending = 0;
    uint32_t snap_idx = 0, snap_fill = 0, snap_lost = 0, snaps = 0, snaps_skipped = 0;
    uint64_t snap_next = o.snap_ms ? 2000000u : UINT64_MAX;
    cov4_snap sr;
    memset(&sr, 0, sizeof sr);

    while (!g_stop) {
        const uint64_t now = mono_us();
        if (now >= t_end) break;
        if (now - last_data > (uint64_t)TG_LIMIT_ANALOG_HOLD_STALE_S * 1000000) { LV_SET(lv_err, "radio"); rc = 1; break; }
        radio_frame_t *f = radio_next(100);
        radio_stats_t rs;
        radio_stats(&rs);
        if (rs.restarts != rs0.restarts) {
            event("radio: stream restarted (%u in all, silent %u ms): new segment, the phases may have flipped", rs.restarts, rs.silent_ms);
            seg_pending = mono_us();
        }
        if (rs.gains != rs0.gains) event("radio: gain changed inside the stream (%u)", rs.gains);
        if (rs.pauses != rs0.pauses && rs0.pauses == 0) event("radio: the receiver paused (%u ms): the search is not held", (unsigned)(rs.paused / 15360u));
        if (rs.failed && !rs0.failed) { event("radio: stream failed, stopping"); LV_SET(lv_err, "radio"); rs0 = rs; rc = 1; break; }
        rs0 = rs;
        LV_SET(lv_restarts, rs.restarts); LV_SET(lv_pauses, rs.pauses); LV_SET(lv_overruns, rs.overruns);
        if (!f) {
            aux_drain();
            if (++silent == 50) event("radio: no frames for 5 s");
            if (silent >= 300) { event("radio: no frames for 30 s, stopping"); LV_SET(lv_err, "radio"); rc = 1; break; }
            continue;
        }
        silent = 0;
        if ((f->u.h.fmt & IQP_FMT_MASK) != IQP_FMT_IQ8X4) { frames_other++; radio_done(); LV_SET(lv_err, "format"); rc = 1; break; }
        if (f->u.h.n) last_data = now;
        if (seg_pending && f->t_us > seg_pending) {
            cov4_proc_segment(&p, f->t_us);
            seg_pending = 0; have_seq = 0;
            if (snap_fill) { snap_fill = 0; snaps_skipped++; }
        }
        /* a receiver pause is the search opening a new window, as a start does: the signs may have changed */
        const int pause = p.frames && (f->u.h.fmt & IQP_FMT_PAUSE);
        if (pause) cov4_proc_segment(&p, f->t_us);
        const uint32_t missing = have_seq ? (uint16_t)(f->u.h.seq - seq - 1u) : 0u;
        seq = f->u.h.seq; have_seq = 1;
        seq_missing += missing;
        const uint32_t n = f->u.h.n;
        const int8_t *x = (const int8_t *)(f->u.bytes + sizeof f->u.h);
        if (p.frames && (missing || f->u.h.lost)) {
            cov4_gap gr;
            memset(&gr, 0, sizeof gr);
            gr.r.type = COV4_GAP; gr.r.len = sizeof gr;
            gr.missing = missing; gr.lost = f->u.h.lost; gr.sample = p.sample; gr.t_us = f->t_us;
            gr.flags = pause ? COV4_GF_PAUSE : 0;
            gr.stream = p.stream + (f->u.h.lost ? f->u.h.lost : (uint64_t)missing * n);
            w_put(F_MAIN, &gr, sizeof gr);
            LV_SET(lv_gaps, LV_GET(lv_gaps) + 1);
            if (snap_fill) snap_lost += f->u.h.lost ? f->u.h.lost : missing * n;
        }
        /* snapshots: whole frames from the first one after their time */
        if (snapbuf && !snap_fill && f->t_us - t_start >= snap_next) {
            snap_next += (uint64_t)o.snap_period * 1000000u;
            if (snap_busy()) { snaps_skipped++; event("snapshot %u skipped: the last one is still being written", snap_idx); }
            else {
                snap_fill = 1; snap_lost = 0;
                sr.r.type = COV4_SNAP; sr.r.len = sizeof sr; sr.index = snap_idx;
                sr.sample = p.sample; sr.stream = p.stream + f->u.h.lost; sr.t_us = f->t_us;
            }
        }
        if (snap_fill) {
            const uint32_t have = snap_fill - 1, c2 = snap_samples - have < n ? snap_samples - have : n;
            memcpy(snapbuf + (size_t)have * 8u, x, (size_t)c2 * 8u);
            snap_fill += c2;
            if (snap_fill - 1 == snap_samples) {
                sr.samples = snap_samples; sr.lost = snap_lost;
                w_put(F_MAIN, &sr, sizeof sr);
                snprintf(path, sizeof path, "%s/snap-%04u.cs8", o.out, snap_idx);
                if (w_snap(path, snapbuf, snap_samples * 8u) == 0) snaps++;
                snap_idx++; snap_fill = 0;
            }
        }
        g_stream_now = p.stream;
        p.hseq = f->u.h.seq;
        cov4_proc_frame(&p, x, n, f->u.h.lost, missing, f->t_us, f->gain_epoch);
        LV_SET(lv_seg, p.seg); LV_SET(lv_flips, p.flips); LV_SET(lv_lost, p.stream - p.sample);
        radio_done();

        g_stream_now = p.stream;
        aux_drain();

        if (now - last_stat >= 1000000u || g_stop) {
            last_stat = now;
            cov4_stat s;
            memset(&s, 0, sizeof s);
            s.r.type = COV4_STAT; s.r.len = sizeof s;
            s.t_us = now; s.sample = p.sample; s.stream = p.stream;
            s.frames = rs.frames; s.overruns = rs.overruns; s.restarts = rs.restarts; s.failed = (uint32_t)rs.failed;
            s.ring_lost = rs.ring_lost; s.paused = rs.paused; s.pauses = rs.pauses; s.gains = rs.gains;
            s.proc_cpu_us = clock_us(CLOCK_THREAD_CPUTIME_ID) - cpu0; s.cpu_us = clock_us(CLOCK_PROCESS_CPUTIME_ID);
            pthread_mutex_lock(&W.mu);
            for (int k = 0; k < 3; k++) { s.written[k] = __atomic_load_n(&W.written[k], __ATOMIC_RELAXED); s.dropped[k] = W.dropped[k]; }
            s.write_us = LV_GET(W.write_us); s.write_max_us = LV_GET(W.write_max_us); s.queue_max = W.qmax;
            const int werr = W.err;
            pthread_mutex_unlock(&W.mu);
            pthread_mutex_lock(&A.mu);
            s.imu = A.imu; s.imu_lost = A.lost; s.imu_dropped = A.dropped;
            pthread_mutex_unlock(&A.mu);
            s.hub_state = (uint32_t)__atomic_load_n(&A.state, __ATOMIC_RELAXED);
            s.snaps = snaps; s.snaps_skipped = snaps_skipped; s.flips = p.flips; s.seq_missing = seq_missing;
            w_put(F_MAIN, &s, sizeof s);
            w_flush(F_MAIN);
            if (werr) { event("write failed: %s, stopping", strerror(werr)); LV_SET(lv_err, "card"); rc = 1; break; }
            if (now - last_print >= 10000000u) {
                last_print = now;
                printf("%5.0f s: %llu samples, overruns %u, ring lost %llu, seq missing %llu, restarts %u, flips %u, imu %u, cpu %.1f %%, written %.1f MB, dropped %llu B, queue max %u\n",
                       (now - t_start) * 1e-6, (unsigned long long)p.sample, rs.overruns, (unsigned long long)rs.ring_lost,
                       (unsigned long long)seq_missing, rs.restarts, p.flips, s.imu, s.proc_cpu_us * 100.0 / (now - t_start),
                       (s.written[0] + s.written[1] + s.written[2]) * 1e-6,
                       (unsigned long long)(s.dropped[0] + s.dropped[1] + s.dropped[2]), s.queue_max);
            }
        }
    }
    const uint64_t t_stop = mono_us();
    LV_SET(lv_state, LV_ENDING);
    radio_stop();
    radio_stats_t rs;
    radio_stats(&rs);
    cov4_proc_finish(&p, mono_us());
    event("stream: end after %.1f s%s", (t_stop - t_start) * 1e-6, g_signal ? " (signal)" : "");
    const uint64_t proc_cpu = clock_us(CLOCK_THREAD_CPUTIME_ID) - cpu0;
    g_stop = 1;
    if (o.hub) pthread_join(ht, NULL);          /* closes the hub connection: unsubscribed */
    if (o.keys) pthread_join(kt, NULL);
    aux_drain();
    {
        cov4_stat s;
        memset(&s, 0, sizeof s);
        s.r.type = COV4_STAT; s.r.len = sizeof s;
        s.t_us = mono_us(); s.sample = p.sample; s.stream = p.stream;
        s.frames = rs.frames; s.overruns = rs.overruns; s.restarts = rs.restarts; s.failed = (uint32_t)rs.failed;
        s.ring_lost = rs.ring_lost; s.paused = rs.paused; s.pauses = rs.pauses; s.gains = rs.gains;
        s.proc_cpu_us = proc_cpu; s.cpu_us = clock_us(CLOCK_PROCESS_CPUTIME_ID);
        pthread_mutex_lock(&A.mu);
        s.imu = A.imu; s.imu_lost = A.lost; s.imu_dropped = A.dropped;
        pthread_mutex_unlock(&A.mu);
        s.snaps = snaps; s.snaps_skipped = snaps_skipped; s.flips = p.flips; s.seq_missing = seq_missing;
        pthread_mutex_lock(&W.mu);
        for (int k = 0; k < 3; k++) { s.written[k] = __atomic_load_n(&W.written[k], __ATOMIC_RELAXED); s.dropped[k] = W.dropped[k]; }
        s.write_us = LV_GET(W.write_us); s.write_max_us = LV_GET(W.write_max_us); s.queue_max = W.qmax;
        pthread_mutex_unlock(&W.mu);
        w_put(F_MAIN, &s, sizeof s);
    }
    pthread_mutex_lock(&W.mu);
    w_push(F_MAIN); w_push(F_DEC);
    W.done = 1;
    pthread_cond_signal(&W.cv);
    pthread_mutex_unlock(&W.mu);
    pthread_join(wt, NULL);
    if (pwrite(W.fd[F_MAIN], &gain, sizeof gain, offsetof(cov4_hdr, gain)) != (ssize_t)sizeof gain) rc = 1;
    if (o.dec && pwrite(W.fd[F_DEC], &gain, sizeof gain, offsetof(cov4_hdr, gain)) != (ssize_t)sizeof gain) rc = 1;
    for (int k = 0; k < 2; k++) if (W.fd[k] >= 0) { if (fsync(W.fd[k])) rc = 1; if (close(W.fd[k])) rc = 1; }
    if (opened) radio_close();
    const double dur = t_stop > t_start + 1000 ? (t_stop - t_start) * 1e-6 : 1e-3;
    const uint64_t wr = W.written[0] + W.written[1] + W.written[2];
    printf("cov4: %.1f s, %llu samples (%.3f MS/s), %u windows, %llu frames (%llu not four-antenna), gain %d\n",
           dur, (unsigned long long)p.sample, p.sample / dur * 1e-6, p.seq, (unsigned long long)p.frames, (unsigned long long)frames_other, gain);
    printf("lost: radio overruns (we were late) %u frames, hook ring %llu samples, seq missing %llu frames, receiver paused %llu samples in %u pauses\n",
           rs.overruns, (unsigned long long)rs.ring_lost, (unsigned long long)seq_missing, (unsigned long long)rs.paused, rs.pauses);
    printf("stream: segments %u, restarts %u, gain changes %u, flips %u\n", p.seg + 1, rs.restarts, rs.gains, p.flips);
    printf("cpu: processing %.1f %% of a core, process %.1f %% (%s)\n", proc_cpu * 1e-4 / dur, clock_us(CLOCK_PROCESS_CPUTIME_ID) * 1e-4 / dur, impl_name(o.impl));
    printf("written %.1f MB (%.2f MB/s), write() busy %.1f %% (%.1f MB/s while writing, longest %u ms), queue max %u of %u, dropped %llu/%llu/%llu B, snapshots %u (%u skipped)\n",
           wr * 1e-6, wr / dur * 1e-6, W.write_us * 1e-4 / dur, W.write_us ? wr / (double)W.write_us : 0.0, W.write_max_us / 1000u, W.qmax, nblk,
           (unsigned long long)W.dropped[0], (unsigned long long)W.dropped[1], (unsigned long long)W.dropped[2], snaps, snaps_skipped);
    printf("imu: %u samples, %u missed by the hub, %u dropped here; key events %u\n", A.imu, A.lost, A.dropped, A.marks);
    if (!p.seq) { LV_SET(lv_err, "radio"); rc = 1; }
    if (W.err || W.dropped[0]) { LV_SET(lv_err, "card"); rc = 1; }
    live_end(NULL);
    printf("COV4 %s\n", rc ? "FAILED" : "OK");
    if (p.bins) cov4_bins_free(&bins);
    cov4_proc_free(&p);
    return rc;
}

int phase_capture(char *mhz, int bw, char *dir, char *live, const char *settings) {
    if (phase_decode(&opts, settings) || (bw != 10 && bw != 20)) return 2;
    width = bw;
    char secs[16], win[16], gain[16];
    snprintf(secs, sizeof secs, "%d", opts.v[PH_SECONDS]);
    snprintf(win, sizeof win, "%d", opts.v[PH_WINDOW] * 15360);
    snprintf(gain, sizeof gain, "%d", opts.v[PH_GAIN]);
    char *args[] = { "cov4", mhz, secs, dir, "--win", win, "--no-keys", "--live", live, "--gain", gain, NULL };
    return capture(opts.v[PH_GAIN] == 41 ? 9 : 11, args);
}
