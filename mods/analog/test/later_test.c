// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../view/later.h"
#include "../view/picture_meter.h"
#include <signal.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int fails, calls;
static void count(void) { calls++; }
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static const char *text(const char *path) {
    static char b[600];
    FILE *f = fopen(path, "r");
    b[f ? fread(b, 1, sizeof b - 1, f) : 0] = 0;
    if (f) fclose(f);
    return b;
}

int main(int argc, char **argv) {
    char a[200], b[200], stuck[220];
    if (argc != 2) return 2;
    snprintf(a, sizeof a, "%s/status", argv[1]);
    snprintf(b, sizeof b, "%s/clock", argv[1]);
    snprintf(stuck, sizeof stuck, "%s.tmp", a);

    /* opening a pipe that nobody reads blocks, as flash does when it is busy */
    CHECK(mkfifo(stuck, 0600) == 0);
    CHECK(later_start() == 0);
    const double t0 = ms();
    CHECK(later(LATER_STATUS, a, "one\n") == 1);
    usleep(100000);
    const double t1 = ms();
    CHECK(later(LATER_STATUS, a, "two\n") == 0);        /* refused, not waited for */
    CHECK(later(LATER_CLOCK, b, "clock\n") == 1);
    CHECK(ms() - t1 < 50 && t1 - t0 < 1000);
    CHECK(access(b, F_OK) != 0);

    const int fd = open(stuck, O_RDONLY | O_NONBLOCK);  /* it goes on */
    later_stop();
    close(fd);
    CHECK(!strcmp(text(b), "clock\n"));                 /* written before the end */

    unlink(a); unlink(stuck);
    g_later.quit = 0;
    CHECK(later_start() == 0);
    CHECK(later(LATER_STATUS, a, "three\n") == 1);
    later_stop();
    CHECK(!strcmp(text(a), "three\n"));
    CHECK(access(stuck, F_OK) != 0);

    /* appended lines (radio.log), and the file set aside as .1 once it passes the limit */
    char log[200], old[210];
    snprintf(log, sizeof log, "%s/radio.log", argv[1]);
    snprintf(old, sizeof old, "%s.1", log);
    g_later.quit = 0;
    CHECK(later_start() == 0);
    CHECK(later_to(LATER_FLIGHT, log, "first\n", 1) == 1);
    while (__atomic_load_n(&g_later.f[LATER_FLIGHT].full, __ATOMIC_ACQUIRE)) usleep(1000);
    CHECK(later_to(LATER_FLIGHT, log, "second\n", 1) == 1);
    later_stop();
    CHECK(!strcmp(text(log), "first\nsecond\n"));
    CHECK(truncate(log, LATER_APPEND_MAX + 1) == 0);
    g_later.quit = 0;
    CHECK(later_start() == 0);
    CHECK(later_to(LATER_FLIGHT, log, "fresh\n", 1) == 1);
    later_stop();
    CHECK(!strcmp(text(log), "fresh\n"));
    CHECK(access(old, F_OK) == 0);

    CHECK(unlink(old) == 0 && mkdir(old, 0700) == 0);
    CHECK(truncate(log, LATER_APPEND_MAX + 1) == 0);
    later_write(log, "not until it rotates\n", 1);
    struct stat st;
    CHECK(stat(log, &st) == 0 && st.st_size == LATER_APPEND_MAX + 1);

    /* a call runs on the writing thread, once per hand-over */
    g_later.quit = 0;
    CHECK(later_start() == 0);
    CHECK(later_call(LATER_READ, count) == 1);
    later_stop();
    CHECK(calls == 1);
    signal(SIGPIPE, SIG_IGN);
    CHECK(!mkfifo(stuck, 0600));
    meter.path = stuck;
    meter.mhz = 5695;
    meter.bw = 20;
    radio_frame_t frame = { .gain = -3, .u.h = { .fmt = IQP_FMT_IQ8_MRC4, .n = 100 } };
    frame.u.bytes[sizeof frame.u.h + 4] = 37;
    g_later.quit = 0;
    CHECK(!later_start());
    int reader = open(stuck, O_RDONLY | O_NONBLOCK);
    CHECK(reader >= 0);
    for (int i = 0; i < 20; ++i) { frame.t_us = 1000000 + i * 500; picture_sample(&frame); }
    later_stop();
    hold_level_rec batch[10];
    CHECK(read(reader, batch, sizeof batch) == sizeof batch);
    for (int i = 0; i < 10; ++i) {
        CHECK(batch[i].seq == (unsigned)i && batch[i].t_mono_us == 1000000u + i * 1000u);
        CHECK(batch[i].mhz == 5695 && batch[i].bw == 20 && batch[i].gain == -3);
        CHECK(batch[i].flags == HOLD_LEVEL_FLAG_CP && batch[i].p[1] == 148);
    }
    for (int i = 0; i < 1000; ++i) picture_send();
    CHECK(meter.connected);
    close(reader);
    picture_send();
    CHECK(!meter.connected && meter.fd < 0);
    CHECK(!unlink(stuck));
    return fails != 0;
}
