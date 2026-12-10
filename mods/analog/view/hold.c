// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hold.h"
#include <getopt.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include "../files_lock.h"
#include "gain.h"
#include "radio.h"

#define POLL_US   20000                 /* the ring holds 68 ms; a late round only loses frames nobody looks at */
#define TOUCH_US  1000000
#define WRITE_US  3000000               /* the service takes a status older than 6 s for a hang */
#define REPORT_US 10000000

static int status_text(char *t, size_t n, const char *holder, int mhz, int bw, int gain, int peak, int ant) {
    return snprintf(t, n, "state=holding\nlink=0\nholder=%s\nfreq_mhz=%d\nbw_mhz=%d\ngain=%d\nsignal_db=%d\nant=%d\n", holder, mhz, bw, gain,
                    (int)lrint(20 * log10((peak < 1 ? 1 : peak) / 2047.0)) - gain - 30, ant);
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
    setpriority(PRIO_PROCESS, 0, 5);    /* radio.c's reader runs real-time; nothing here has to be on time */
    if (radio_open() < 0) return 1;
    int gain = 0, rc = 1;
    radio_gain(gain);
    if (radio_tune(mhz) < 0) fprintf(stderr, "hold: cannot tune to %d MHz\n", mhz);
    else if (radio_start(RADIO_ALL, bw == 20 ? RADIO_FLAGS_20 : RADIO_FLAGS) < 0) fprintf(stderr, "hold: no stream\n");
    else rc = 0;
    fprintf(stderr, "hold: %d MHz, %d MHz wide, for %s\n", mhz, bw, holder);

    gain_t k;
    gain_init(&k);
    int peak[4] = { 0 }, ant = 0, written_gain = -1000, written_ant = -1, live = 0;
    uint64_t touched = 0, written = 0, reported = now_us();
    radio_stats_t r0 = { 0 };
    char text[200];
    while (!rc && !*stop) {
        usleep(POLL_US);
        for (radio_frame_t *f; (f = radio_next(0)); radio_done()) {
            if (!f->u.h.n) continue;
            live = 1;
            ant = (int)IQP_FMT_ANT(f->u.h.fmt);
            peak[ant] = (int)f->u.h.peak;
            const int g = gain_frame(&k, (int)f->u.h.n, peak[ant], gain);
            if (g != gain) radio_gain(gain = g);
        }
        radio_stats_t st;
        radio_stats(&st);
        if (st.failed) { fprintf(stderr, "hold: the stream broke\n"); rc = 1; break; }
        const uint64_t t = now_us();
        if (live && t - touched >= TOUCH_US) {
            /* on flash: rewritten when the gain or the antenna changed, else touched */
            if (gain != written_gain || ant != written_ant || t - written >= WRITE_US) {
                status_text(text, sizeof text, holder, mhz, bw, gain, peak[ant], ant);
                if (files_replace(status, text, strlen(text)) == 0) { written = t; written_gain = gain; written_ant = ant; }
            } else utimensat(AT_FDCWD, status, NULL, 0);
            touched = t;
        }
        if (t - reported >= REPORT_US) {
            fprintf(stderr, "hold: %u frames, overruns %u, restarts %u, gain changes %u, ring lost %.2f%%, gain %d\n",
                    st.frames - r0.frames, st.overruns - r0.overruns, st.restarts - r0.restarts, st.gains - r0.gains,
                    (double)(st.ring_lost - r0.ring_lost) * 100.0 / ((double)RADIO_RATE * (double)(t - reported) / 1e6), gain);
            r0 = st;
            reported = t;
        }
    }
    radio_close();
    return rc;
}
