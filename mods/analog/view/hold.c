// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hold.h"
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <math.h>
#include <signal.h>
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
#include "tg_analog_contract.h"

#define POLL_US   20000                 /* the ring holds 68 ms; a late round only loses frames nobody looks at */
#define TOUCH_US  1000000
#define WRITE_US  3000000               /* the service takes a status older than 6 s for a hang */
#define REPORT_US 10000000
#define GAIN_START 20                   /* start of the fastgain window; the hook reports the real gain */

static int status_text(char *t, size_t n, const char *holder, int mhz, int bw, int gain, int peak, int ant) {
    return snprintf(t, n, "state=holding\nlink=0\nholder=%s\nfreq_mhz=%d\nbw_mhz=%d\ngain=%d\nsignal_db=%d\nant=%d\n", holder, mhz, bw, gain,
                    (int)lrint(20 * log10((peak < 1 ? 1 : peak) / 2047.0)) - gain - 30, ant);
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
    uint32_t n;
    int gain;
    uint8_t flags, bw;
    uint16_t mhz;
} level_acc;

static void acc_flush(level_acc *acc, level_tx *tx, uint64_t now) {
    if (!acc->have) return;
    uint32_t p[4];
    for (int a = 0; a < 4; a++) p[a] = (uint32_t)((acc->sum[a] + acc->n / 2) / acc->n);
    hold_level_rec r;
    hold_level_fill(&r, tx->seq++, acc->t_us_last, acc->mhz, acc->bw, acc->gain, acc->flags, p);
    tx_write(tx, now, &r);
    acc->have = 0;
    acc->n = 0;
    memset(acc->sum, 0, sizeof acc->sum);
}

int hold_main(int argc, char **argv, volatile int *stop) {
    int mhz = 0, bw = 10;
    const char *status = NULL, *holder = NULL;
    optind = 1;
    for (int c; (c = getopt(argc - 1, argv + 1, "f:b:m:s:")) != -1;) {
        if (c == 'f') mhz = atoi(optarg);
        else if (c == 'b') bw = atoi(optarg);
        else if (c == 's') status = optarg;
        else if (c == 'm') holder = optarg;
        else mhz = 0;
    }
    if (mhz < 5470 || mhz > 5969 || (bw != 10 && bw != 20) || !status || !holder) {
        fprintf(stderr, "usage: %s hold -f MHz -b 10|20 -m holder -s status\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    setpriority(PRIO_PROCESS, 0, 5);    /* radio.c's reader runs real-time; nothing here has to be on time */
    char levels[300];
    const char *slash = strrchr(status, '/');
    if (slash) snprintf(levels, sizeof levels, "%.*s/%s", (int)(slash - status), status, TG_FILE_ANALOG_LEVELS);
    else snprintf(levels, sizeof levels, "%s", TG_FILE_ANALOG_LEVELS);
    int have_levels = hold_levels_make_fifo(levels) == 0;
    if (!have_levels) fprintf(stderr, "hold: no level FIFO %s: %s\n", levels, strerror(errno));
    level_tx tx = { .path = have_levels ? levels : NULL, .fd = -1 };
    if (radio_open() < 0) return 1;
    int gain = GAIN_START, rc = 1;
    radio_gain(gain);
    const uint32_t flags = (bw == 20 ? RADIO_FLAGS_20 : RADIO_FLAGS) | IQP_F_FOUR | IQP_F_CP_OFFLOAD | IQP_F_FAST_GAIN;
    if (radio_tune(mhz) < 0) fprintf(stderr, "hold: cannot tune to %d MHz\n", mhz);
    else if (radio_start(RADIO_ALL, flags) < 0) fprintf(stderr, "hold: no stream\n");
    else rc = 0;
    fprintf(stderr, "hold: %d MHz, %d MHz wide, for %s\n", mhz, bw, holder);

    gain_t k;
    int k_step = 0;
    int peak = 0, ant = 0, written_gain = -1000, written_ant = -1, live = 0;
    int shown_gain = gain;
    uint64_t touched = 0, written = 0, reported = now_us();
    radio_stats_t r0 = { 0 };
    level_acc acc = { 0 };
    char text[200];
    while (!rc && !*stop) {
        usleep(POLL_US);
        for (radio_frame_t *f; (f = radio_next(0)); radio_done()) {
            if (!f->u.h.n) continue;
            live = 1;
            peak = (int)f->u.h.peak;
            if (f->led) gain = f->gain;
            else {
                /* The hook did not take the gain loop: the picture's fallback, with the 8-bit engine's step. */
                if (k_step != 16) { gain_init_step(&k, 16); k_step = 16; }
                const int g = gain_frame(&k, (int)f->u.h.n, peak, gain);
                if (g != gain) radio_gain(gain = g);
            }
            shown_gain = f->gain;
            uint32_t p16[4];
            uint8_t lflags = 0;
            const uint64_t now = now_us();
            if (!hold_frame_powers(f, p16, &lflags)) continue;
            int best = 0;
            for (int a = 1; a < 4; a++) if (p16[a] > p16[best]) best = a;
            ant = best;
            const uint64_t ms = (uint64_t)(f->t_us / 1000u);
            if (acc.have && (acc.ms != ms || acc.gain != shown_gain || acc.flags != lflags || acc.mhz != (uint16_t)mhz || acc.bw != (uint8_t)bw))
                acc_flush(&acc, &tx, now);
            if (!acc.have) {
                acc.have = 1;
                acc.ms = ms;
                acc.mhz = (uint16_t)mhz;
                acc.bw = (uint8_t)bw;
                acc.gain = shown_gain;
                acc.flags = lflags;
                acc.n = 0;
            }
            for (int a = 0; a < 4; a++) acc.sum[a] += p16[a];
            acc.n++;
            acc.t_us_last = f->t_us;
        }
        radio_stats_t st;
        radio_stats(&st);
        if (st.failed) { fprintf(stderr, "hold: the stream broke\n"); rc = 1; break; }
        const uint64_t t = now_us();
        if (acc.have && acc.ms < (uint64_t)(t / 1000u)) acc_flush(&acc, &tx, t);
        if (live && t - touched >= TOUCH_US) {
            /* on flash: rewritten when the gain or the antenna changed, else touched */
            if (shown_gain != written_gain || ant != written_ant || t - written >= WRITE_US) {
                status_text(text, sizeof text, holder, mhz, bw, shown_gain, peak, ant);
                if (files_replace(status, text, strlen(text)) == 0) { written = t; written_gain = shown_gain; written_ant = ant; }
            } else utimensat(AT_FDCWD, status, NULL, 0);
            touched = t;
        }
        if (t - reported >= REPORT_US) {
            fprintf(stderr, "hold: %u frames, overruns %u, restarts %u, gain changes %u, ring lost %.2f%%, gain %d\n",
                    st.frames - r0.frames, st.overruns - r0.overruns, st.restarts - r0.restarts, st.gains - r0.gains,
                    (double)(st.ring_lost - r0.ring_lost) * 100.0 / ((double)RADIO_RATE * (double)(t - reported) / 1e6), shown_gain);
            r0 = st;
            reported = t;
        }
    }
    if (acc.have) acc_flush(&acc, &tx, now_us());
    if (tx.fd >= 0) close(tx.fd);
    radio_close();
    return rc;
}
