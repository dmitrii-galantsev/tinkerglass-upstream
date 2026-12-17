// SPDX-License-Identifier: AGPL-3.0-or-later
/* Writes a synthetic radio log in real time for a live host run of the app: one level record per ms, appended every
 * 10 ms to <file>, and the channel every second, for <seconds>. Made-up values (s2w_synth.h), no real capture.
 * Usage: fh_s2w_feed <file> <seconds> */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "s2w_synth.h"

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: fh_s2w_feed <file> <seconds>\n"); return 2; }
    FILE *f = fopen(argv[1], "ab");
    if (!f) { perror(argv[1]); return 1; }
    const int total_ms = (int)(atof(argv[2]) * 1000);
    s2w_buf b;
    s2w_init(&b);
    unsigned tick = 61000, seed = 12345;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (int ms = 0; ms < total_ms; ms += 10) {
        if (ms % 1000 == 0) s2w_chan_6041(&b, tick & 0xffffu, 5695);
        for (int k = 0; k < 10; k++, tick++) {
            int dbm[4];
            for (int i = 0; i < 4; i++) {
                seed = seed * 1664525u + 1013904223u;
                dbm[i] = -84 - 2 * i + (int)(seed >> 29) - (ms / 1000 % 4 == i ? 6 : 0);
            }
            s2w_level_6085(&b, tick & 0xffffu, dbm);
        }
        if (fwrite(b.d, 1, b.n, f) != b.n || fflush(f)) { perror("write"); return 1; }
        s2w_clear(&b);
        next.tv_nsec += 10000000;
        if (next.tv_nsec >= 1000000000) { next.tv_sec++; next.tv_nsec -= 1000000000; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    fclose(f);
    s2w_free(&b);
    return 0;
}
