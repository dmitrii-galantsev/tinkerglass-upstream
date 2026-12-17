// SPDX-License-Identifier: AGPL-3.0-or-later
/* The hold's level record and frame conversions on the host: the CP prelude scaling, the raw IQ8X4 fallback, the
 * FIFO creation and the 48-byte ANL1 layout. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "hold_levels.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static void put24(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); }

static void cp_prelude(void) {
    radio_frame_t f;
    memset(&f, 0, sizeof f);
    f.u.h.n = 100;
    f.u.h.fmt = IQP_FMT_IQ8_MRC4;
    uint8_t *pre = f.u.bytes + sizeof f.u.h;
    put24(pre + 0, 100); pre[3] = 3;
    put24(pre + 4, 200);
    put24(pre + 8, 300);
    put24(pre + 12, 400);
    uint32_t p[4] = { 0 };
    uint8_t flags = 0;
    CHECK(hold_frame_powers(&f, p, &flags) == 1, "CP frame accepted");
    CHECK(flags == HOLD_LEVEL_FLAG_CP, "CP flag");
    CHECK(p[0] == 400 && p[1] == 800 && p[2] == 1200 && p[3] == 1600, "CP prelude p16 = 4 p: %u %u %u %u", p[0], p[1], p[2], p[3]);
    put24(pre + 0, 0xffffffu);
    CHECK(hold_frame_powers(&f, p, &flags) == 1 && p[0] == 0xffffffu * 4u, "24-bit prelude power");
    f.u.h.n = 0;
    CHECK(hold_frame_powers(&f, p, &flags) == 0, "empty frame ignored");
}

static void raw_x4(void) {
    radio_frame_t f;
    memset(&f, 0, sizeof f);
    static const int8_t v[4][2] = { { 2, -2 }, { 3, 4 }, { 0, 0 }, { -5, 0 } };
    const uint32_t expect[4] = { 8u * 256u, 25u * 256u, 0u, 25u * 256u };
    f.u.h.n = 16;
    f.u.h.fmt = IQP_FMT_IQ8X4;
    int8_t *pl = (int8_t *)(f.u.bytes + sizeof f.u.h);
    for (int k = 0; k < 16; k++)
        for (int a = 0; a < 4; a++) { pl[k * 8 + 2 * a] = v[a][0]; pl[k * 8 + 2 * a + 1] = v[a][1]; }
    uint32_t p[4] = { 0 };
    uint8_t flags = 0;
    CHECK(hold_frame_powers(&f, p, &flags) == 1 && flags == HOLD_LEVEL_FLAG_RAW, "raw frame accepted");
    for (int a = 0; a < 4; a++) CHECK(p[a] == expect[a], "raw antenna %d: %u want %u", a, p[a], expect[a]);
    /* n >= 512 samples every 8th; samples between must not count */
    memset(&f, 0, sizeof f);
    f.u.h.n = 1024;
    f.u.h.fmt = IQP_FMT_IQ8X4;
    pl = (int8_t *)(f.u.bytes + sizeof f.u.h);
    for (int k = 0; k < 1024; k += 8) {
        pl[k * 8 + 0] = 1; pl[k * 8 + 1] = 0;
        pl[k * 8 + 2] = 2; pl[k * 8 + 3] = 0;
    }
    for (int k = 1; k < 1024; k += 8) { pl[k * 8 + 0] = 100; pl[k * 8 + 2] = 100; }
    CHECK(hold_frame_powers(&f, p, &flags) == 1, "raw sampled frame");
    CHECK(p[0] == 1u * 256u && p[1] == 4u * 256u && p[2] == 0 && p[3] == 0, "every 8th sample: %u %u %u %u", p[0], p[1], p[2], p[3]);
    f.u.h.fmt = IQP_FMT_PHASE8;
    CHECK(hold_frame_powers(&f, p, &flags) == 0, "phase frame carries no four powers");
}

static void record_and_fifo(void) {
    hold_level_rec r;
    const uint32_t p[4] = { 320, 640, 960, 1280 };
    hold_level_fill(&r, 7, 1234567890123ull, 5695, 10, 20, HOLD_LEVEL_FLAG_CP, p);
    CHECK(sizeof r == HOLD_LEVEL_REC_SIZE && r.magic == HOLD_LEVEL_MAGIC && r.seq == 7 && r.t_mono_us == 1234567890123ull &&
          r.gain == 20 && r.mhz == 5695 && r.bw == 10 && r.flags == HOLD_LEVEL_FLAG_CP && r.version == HOLD_LEVEL_VERSION, "record fields");
    CHECK(r.p[0] == 320 && r.p[1] == 640 && r.p[2] == 960 && r.p[3] == 1280, "record powers");
    char dir[] = "/tmp/tg-hold-levels-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "temp dir");
    char path[128], other[128];
    snprintf(path, sizeof path, "%s/levels", dir);
    snprintf(other, sizeof other, "%s/file", dir);
    CHECK(hold_levels_make_fifo(path) == 0, "creates FIFO");
    struct stat st;
    CHECK(stat(path, &st) == 0 && S_ISFIFO(st.st_mode), "is a FIFO");
    CHECK(hold_levels_make_fifo(path) == 0, "reuses existing FIFO");
    FILE *f = fopen(other, "w");
    if (f) fclose(f);
    CHECK(hold_levels_make_fifo(other) == -1, "refuses a regular file");
    unlink(path); unlink(other); rmdir(dir);
}

int main(void) {
    cp_prelude();
    raw_x4();
    record_and_fifo();
    puts(fails ? "FAILED" : "ok");
    return fails != 0;
}
