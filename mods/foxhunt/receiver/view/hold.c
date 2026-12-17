// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hold.h"
#include "../../phaselog/hunt_sample.h"
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../files_lock.h"
#include "gain.h"
#include "hold_levels.h"
#include "radio.h"
#include "tg_foxhunt_contract.h"

#define POLL_US   5000
#define TOUCH_US  1000000
#define WRITE_US  3000000
#define REPORT_US 10000000
#define GAIN_START 20

static void status_text(char *t, size_t n, const char *holder, int mhz, int bw, int gain, int peak, int ant, int fallback, const char *raw) {
    snprintf(t, n, "state=holding\nlink=0\nholder=%s\nfreq_mhz=%d\nbw_mhz=%d\ngain=%d\nsignal_db=%d\nant=%d\n%sraw=%s\n", holder, mhz, bw, gain,
             (int)lrint(20 * log10((peak < 1 ? 1 : peak) / 2047.0)) - gain - 30, ant, fallback ? "reason=phase-fallback\n" : "", raw);
}

typedef struct {
    uint64_t t;
    radio_stats_t stats;
    int gain, peak, ant;
    const char *failure;
} hold_snapshot;

typedef struct {
    const char *status, *holder, *counts;
    int mhz, bw, phase, fallback;
    uint64_t start;
    pthread_mutex_t mu;
    pthread_cond_t changed;
    hold_snapshot latest;
    int pending, done;
} hold_writer;

static void *write_status(void *arg) {
    hold_writer *w = arg;
    uint64_t written = 0, reported = w->start;
    int gain = -1000, ant = -1;
    radio_stats_t prev = {0};
    for (;;) {
        pthread_mutex_lock(&w->mu);
        while (!w->pending && !w->done) pthread_cond_wait(&w->changed, &w->mu);
        const hold_snapshot s = w->latest;
        const int pending = w->pending;
        w->pending = 0;
        pthread_mutex_unlock(&w->mu);
        if (!pending) return NULL;
        const radio_stats_t st = s.stats;
        char text[256], raw[48];
        snprintf(raw, sizeof raw, "%u %u %u", st.frames, st.overruns, st.restarts);
        if (s.failure) {
            if (w->phase) {
                snprintf(text, sizeof text, "state=starting\nlink=0\nraw=%s\n", raw);
                files_replace(w->status, text, strlen(text));
            }
            fprintf(stderr, "hold: %s: %u frames, overruns %u, restarts %u\n", s.failure, st.frames, st.overruns, st.restarts);
            return NULL;
        }
        if (gain != s.gain || ant != s.ant || s.t - written >= WRITE_US) {
            status_text(text, sizeof text, w->holder, w->mhz, w->bw, s.gain, s.peak, s.ant, w->fallback, w->phase ? raw : w->counts);
            if (!files_replace(w->status, text, strlen(text))) { written = s.t; gain = s.gain; ant = s.ant; }
        } else utimensat(AT_FDCWD, w->status, NULL, 0);
        if (s.t - reported >= REPORT_US) {
            const uint32_t frames = st.frames - prev.frames, dropped = st.overruns - prev.overruns;
            fprintf(stderr, "hold: %u frames, overruns %u, restarts %u, gain changes %u, consumer dropped %.2f%%, ring lost %.2f%%, gain %d\n",
                    frames, dropped, st.restarts - prev.restarts, st.gains - prev.gains, frames ? 100.0 * dropped / frames : 0.0,
                    (double)(st.ring_lost - prev.ring_lost) * 100.0 / ((double)RADIO_RATE * (double)(s.t - reported) / 1e6), s.gain);
            prev = st;
            reported = s.t;
        }
    }
}

typedef struct {
    const char *path;
    int fd;
    uint64_t last_try_us;
    uint32_t seq, drops;
} level_tx;

static void tx_open(level_tx *tx, uint64_t now) {
    if (!tx->path || tx->fd >= 0 || now - tx->last_try_us < 100000) return;
    tx->last_try_us = now;
    const int fd = open(tx->path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) tx->fd = fd;
}

/* A record per millisecond; no reader or a full FIFO drops it and the reader's missing seq shows the gap. */
static void tx_write(level_tx *tx, uint64_t now, const hold_level_rec *r) {
    tx_open(tx, now);
    if (tx->fd < 0) { tx->drops++; return; }
    const ssize_t w = write(tx->fd, r, sizeof *r);
    if (w == (ssize_t)sizeof *r) return;
    tx->drops++;
    if (w < 0 && (errno == EPIPE || errno == EBADF)) { close(tx->fd); tx->fd = -1; }
}

typedef struct {
    int have;
    uint64_t ms, t_us_last;
    uint64_t sum[4];
    cov4_sums cov;
    int scan, reset;
    uint32_t n;
    int gain;
    uint8_t flags, bw, mask;
    int hbtag;
    uint16_t mhz;
} level_acc;

static void acc_flush(level_acc *acc, level_tx *tx, uint64_t now) {
    if (!acc->have) return;
    uint32_t p[4];
    for (int a = 0; a < 4; a++) {
        p[a] = (uint32_t)((acc->sum[a] + acc->n / 2) / acc->n);
        if (!p[a] && acc->flags == HOLD_LEVEL_FLAG_RAW) p[a] = 1;
    }
    hold_level_rec r;
    hold_level_fill(&r, tx->seq++, acc->t_us_last, acc->mhz, acc->bw, acc->gain, acc->flags, p);
    if (acc->hbtag) r.flags |= HOLD_LEVEL_HB(acc->mask);
    if (acc->reset) r.flags |= FH_SAMPLE_RESET;
    else if (acc->scan) r.flags |= hunt_sample_pack(r.reserved, &acc->cov);
    tx_write(tx, now, &r);
    acc->have = 0;
    acc->n = 0;
    memset(acc->sum, 0, sizeof acc->sum);
}

int hold_main(int argc, char **argv, volatile int *stop) {
    int mhz = 0, bw = 10, headband = 0, phase = 0, fallback = 0;
    const char *status = NULL, *holder = NULL, *counts = "unknown";
    optind = 1;
    for (int c; (c = getopt(argc - 1, argv + 1, "f:b:m:s:r:pca:")) != -1;) {
        if (c == 'f') mhz = atoi(optarg);
        else if (c == 'b') bw = atoi(optarg);
        else if (c == 's') status = optarg;
        else if (c == 'm') holder = optarg;
        else if (c == 'r') counts = optarg;
        else if (c == 'a') headband = atoi(optarg);
        else if (c == 'p') phase = 1;
        else if (c == 'c') fallback = 1;
        else mhz = 0;
    }
    if (mhz < 5470 || mhz > 5969 || (bw != 10 && bw != 20) || headband < 0 || headband > 4 || !status || !holder) {
        fprintf(stderr, "usage: %s hold -f MHz -b 10|20 -m holder -s status [-a 0..4] [-p|-c]\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    setpriority(PRIO_PROCESS, 0, 5);
    char levels[300];
    const char *slash = strrchr(status, '/');
    if (slash) snprintf(levels, sizeof levels, "%.*s/%s", (int)(slash - status), status, TG_FILE_ANALOG_LEVELS);
    else snprintf(levels, sizeof levels, "%s", TG_FILE_ANALOG_LEVELS);
    if (hold_levels_make_fifo(levels)) { fprintf(stderr, "hold: no level FIFO %s: %s\n", levels, strerror(errno)); return 1; }
    level_tx tx = { .path = levels, .fd = -1 };
    if (radio_open() < 0) return 1;
    int gain = GAIN_START, rc = 1;
    radio_gain(gain);
    const int hb_mode = headband == 4;
    const uint32_t flags = (bw == 20 ? RADIO_FLAGS_20 : RADIO_FLAGS) | IQP_F_FOUR |
                           (hb_mode ? IQP_F_HB_SWITCH | IQP_F_HB_PERIOD(100) | IQP_F_HEADBAND(0) : IQP_F_HEADBAND(headband)) |
                           (phase || hb_mode ? 0 : IQP_F_CP_OFFLOAD | IQP_F_FAST_GAIN);
    if (radio_tune(mhz) < 0) fprintf(stderr, "hold: cannot tune to %d MHz\n", mhz);
    else if (radio_start(RADIO_ALL, flags) < 0) fprintf(stderr, "hold: no stream\n");
    else rc = 0;
    fprintf(stderr, "hold: %d MHz, %d MHz wide, for %s\n", mhz, bw, holder);

    gain_t k;
    gain_init_step(&k, 16);
    if (rc) { radio_close(); return rc; }
    hold_writer writer = { .status = status, .holder = holder, .counts = counts, .mhz = mhz, .bw = bw,
                           .phase = phase, .fallback = fallback, .start = now_us(),
                           .mu = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };
    pthread_t thread;
    if (pthread_create(&thread, NULL, write_status, &writer)) { radio_close(); return 1; }
    int peak = 0, ant = 0, live = 0;
    int shown_gain = gain;
    uint64_t touched = 0, last_sample = writer.start;
    uint64_t gain_ok = writer.start, samples = 0, last_restart = 0;
    struct rate_point { uint64_t t, samples; } window[TG_PHASE_HUNT_HEALTH_WINDOW_S] = {{ writer.start, 0 }};
    unsigned slot = 0;
    uint64_t next_check = writer.start + 1000000;
    level_acc acc = { 0 };
    uint32_t epoch = 0;
    uint16_t seq = 0;
    uint64_t next_scan = 0;
    int restart = 1;
    uint32_t restarts = 0;
    while (!rc && !*stop) {
        usleep(POLL_US);
        for (radio_frame_t *f; (f = radio_next(0)); radio_done()) {
            if (!f->u.h.n) continue;
            peak = (int)f->u.h.peak;
            const int g = f->led ? f->gain : gain_frame(&k, (int)f->u.h.n, peak, gain);
            if (!f->led && g != gain) radio_gain(g);
            gain = g;
            shown_gain = f->gain;
            uint32_t p16[4];
            const uint64_t now = now_us(), ms = f->t_us / 1000u;
            const int raw = (f->u.h.fmt & IQP_FMT_MASK) == IQP_FMT_IQ8X4;
            if (!raw && (f->u.h.fmt & IQP_FMT_MASK) != IQP_FMT_IQ8_MRC4) continue;
            const int reset = restart || (f->u.h.fmt & IQP_FMT_PAUSE) || epoch != f->gain_epoch;
            const int gap = f->u.h.lost || (uint16_t)(seq + 1) != f->u.h.seq;
            restart = 0;
            seq = f->u.h.seq;
            epoch = f->gain_epoch;
            const int trans = hb_mode && raw && (f->u.h.fmt & IQP_FMT_HB_TRANS);
            const uint8_t fmask = hb_mode ? (uint8_t)IQP_FMT_HB_MASK(f->u.h.fmt) : (uint8_t)headband;
            const int hbtag = headband != 0;
            if (trans) {
                if (acc.have) acc_flush(&acc, &tx, now);
                last_sample = now;
                continue;
            }
            const int flags = raw ? HOLD_LEVEL_FLAG_RAW : HOLD_LEVEL_FLAG_CP;
            if (acc.have && (acc.ms != ms || acc.gain != shown_gain || acc.flags != flags || acc.mask != fmask ||
                             acc.hbtag != hbtag || reset))
                acc_flush(&acc, &tx, now);
            if (!acc.have) {
                acc.have = 1;
                acc.ms = ms;
                acc.mhz = (uint16_t)mhz;
                acc.bw = (uint8_t)bw;
                acc.gain = shown_gain;
                acc.flags = flags;
                acc.mask = fmask;
                acc.hbtag = hbtag;
                acc.reset = phase && reset;
                acc.scan = phase && raw && !hb_mode && !reset && ms >= next_scan;
                if (acc.scan) {
                    memset(&acc.cov, 0, sizeof acc.cov);
                    next_scan = ms + TG_PHASE_SAMPLE_MS;
                }
            }
            if (gap) acc.scan = 0;
            if (acc.scan) hold_frame_cov(f, &acc.cov, p16);
            else if (!hold_frame_powers(f, p16, NULL)) continue;
            live = 1;
            last_sample = now;
            samples += f->u.h.n;
            if (shown_gain == gain) gain_ok = now;
            int best = 0;
            for (int a = 1; a < 4; a++) if (p16[a] > p16[best]) best = a;
            ant = best;
            for (int a = 0; a < 4; a++) acc.sum[a] += p16[a];
            acc.n++;
            acc.t_us_last = f->t_us;
        }
        radio_stats_t st;
        radio_stats(&st);
        const uint64_t t = now_us();
        const char *failure = st.failed ? "stream broke" : NULL;
        if (st.restarts != restarts) {
            if (phase && (st.restarts - restarts > 1 ||
                (last_restart && t - last_restart <= TG_PHASE_HUNT_HEALTH_WINDOW_S * 1000000ull)))
                failure = "repeated restarts";
            last_restart = t;
            restarts = st.restarts;
            restart = 1;
        }
        if (phase && t >= next_check) {
            slot = (slot + 1) % TG_PHASE_HUNT_HEALTH_WINDOW_S;
            const struct rate_point old = window[slot].t ? window[slot] : window[0];
            if (old.t && t - old.t >= TG_PHASE_HUNT_HEALTH_WINDOW_S * 1000000ull) {
                const uint64_t expected = (t - old.t) * RADIO_RATE / 1000000u;
                if ((samples - old.samples) * 100 < expected * TG_PHASE_HUNT_MIN_RATE_PCT)
                    failure = "raw sample rate too low";
            }
            window[slot] = (struct rate_point){ t, samples };
            next_check = t + 1000000;
        }
        if (phase && t - gain_ok >= TG_PHASE_HUNT_HEALTH_MS * 1000u) failure = "raw gain did not settle";
        if (phase && t - last_sample >= TG_PHASE_HUNT_HEALTH_MS * 1000u) failure = "raw stream silent";
        if (failure || (live && t - touched >= TOUCH_US)) {
            pthread_mutex_lock(&writer.mu);
            writer.latest = (hold_snapshot){ t, st, shown_gain, peak, ant, failure };
            writer.pending = 1;
            pthread_cond_signal(&writer.changed);
            pthread_mutex_unlock(&writer.mu);
            touched = t;
            live = 0;
        }
        if (failure || t - last_sample > (uint64_t)TG_LIMIT_ANALOG_HOLD_STALE_S * 1000000) { rc = 1; break; }
        if (acc.have && acc.ms < t / 1000u) acc_flush(&acc, &tx, t);
    }
    if (acc.have) acc_flush(&acc, &tx, now_us());
    if (tx.fd >= 0) close(tx.fd);
    pthread_mutex_lock(&writer.mu);
    writer.done = 1;
    pthread_cond_signal(&writer.changed);
    pthread_mutex_unlock(&writer.mu);
    radio_close();
    pthread_join(thread, NULL);
    pthread_cond_destroy(&writer.changed);
    pthread_mutex_destroy(&writer.mu);
    return rc;
}
