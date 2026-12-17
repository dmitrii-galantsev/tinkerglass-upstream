// SPDX-License-Identifier: AGPL-3.0-or-later
/* fh_meter on the host: the ANL1 record parser against a real FIFO (partial records, garbage, resync, bad version)
 * and the power-to-dBm conversion. */
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "fh_meter.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static void wr16(uint8_t *b, uint16_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *b, uint32_t v) { for (int i = 0; i < 4; i++) b[i] = (uint8_t)(v >> (8 * i)); }
static void wr64(uint8_t *b, uint64_t v) { for (int i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (8 * i)); }

static void make_rec(uint8_t *b, uint32_t seq, uint64_t t, const uint32_t p[4], int32_t gain, uint16_t mhz,
                     uint8_t flags, uint8_t bw, uint8_t ver) {
    memset(b, 0, FH_METER_REC_SIZE);
    memcpy(b, "ANL1", 4);
    wr32(b + 4, seq);
    wr64(b + 8, t);
    for (int a = 0; a < 4; a++) wr32(b + 16 + 4 * a, p[a]);
    wr32(b + 32, (uint32_t)gain);
    wr16(b + 36, mhz);
    b[38] = flags; b[39] = bw; b[40] = ver;
}

static void write_all(int fd, const uint8_t *b, int n) {
    while (n > 0) {
        const ssize_t w = write(fd, b, (size_t)n);
        if (w <= 0) break;
        b += w; n -= (int)w;
    }
}

static void parser(void) {
    char dir[] = "/tmp/tg-fh-meter-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "temp dir");
    char path[160];
    snprintf(path, sizeof path, "%s/levels", dir);
    CHECK(mkfifo(path, 0644) == 0, "mkfifo");
    fh_meter m;
    fh_meter_init(&m, path);
    CHECK(!fh_meter_is_open(&m), "closed before open");
    fh_meter_rec out[8];
    CHECK(fh_meter_read(&m, out, 8) == 0 && fh_meter_is_open(&m), "open read side without writer");
    const int w = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    CHECK(w >= 0, "open writer");
    const uint32_t p[4] = { 320, 640, 960, 1280 };
    uint8_t a[FH_METER_REC_SIZE], b[FH_METER_REC_SIZE], c[FH_METER_REC_SIZE];
    const uint64_t ta = 5000000000ull + 123456ull, tb = 5000000000ull + 124456ull, tc = 5000000000ull + 125456ull;
    make_rec(a, 11, ta, p, 20, 5695, FH_METER_FLAG_CP, 10, FH_METER_VERSION);
    make_rec(b, 12, tb, (const uint32_t[4]){ 400, 500, 600, 700 }, -6, 5695, FH_METER_FLAG_CP, 10, FH_METER_VERSION);
    make_rec(c, 13, tc, p, 20, 5740, FH_METER_FLAG_RAW, 20, FH_METER_VERSION);
    /* garbage before a partial record, then the rest of it and a second record */
    uint8_t junk[2] = { 0x99, 0x01 };
    write_all(w, junk, 2);
    write_all(w, a, 20);
    CHECK(fh_meter_read(&m, out, 8) == 0 && m.have == 20, "partial record waits: have %d", m.have);
    write_all(w, a + 20, FH_METER_REC_SIZE - 20);
    write_all(w, b, FH_METER_REC_SIZE);
    int n = fh_meter_read(&m, out, 8);
    CHECK(n == 2, "two records, got %d", n);
    CHECK(m.skipped == 2 && m.records == 2, "garbage skipped %llu records %llu", (unsigned long long)m.skipped, (unsigned long long)m.records);
    if (n == 2) {
        CHECK(out[0].seq == 11 && out[0].mhz == 5695 && out[0].gain == 20 && out[0].p[3] == 1280 && out[0].flags == FH_METER_FLAG_CP &&
              out[0].bw == 10 && out[0].version == FH_METER_VERSION, "first record fields");
        CHECK(out[1].seq == 12 && out[1].gain == -6 && out[1].p[0] == 400 && out[1].t_mono_us == tb, "second record");
        const fh_s2w_level l = fh_meter_level(&out[0]);
        CHECK(l.tick == (uint16_t)((ta / 1000u) & 0xffffu) && l.dbm[0] == fh_meter_dbm(320, 20) && l.dbm[3] == fh_meter_dbm(1280, 20),
              "level conversion");
        CHECK(l.mask == 0, "no headband flag reads mask 0");
        uint8_t hb[FH_METER_REC_SIZE];
        make_rec(hb, 14, ta, p, 20, 5695, FH_METER_FLAG_RAW | 0x40u | (3u << 4), 10, FH_METER_VERSION);
        fh_meter_rec rec;
        memcpy(&rec, hb, sizeof rec);
        const fh_s2w_level lm = fh_meter_level(&rec);
        CHECK(lm.mask == 3 && lm.dbm[0] == fh_meter_dbm(320, 20), "headband switch mask 3");
    }
    /* a wrong version is skipped and the next record resyncs */
    uint8_t bad[FH_METER_REC_SIZE];
    make_rec(bad, 99, 1, p, 20, 5695, 0, 10, 2);
    write_all(w, bad, FH_METER_REC_SIZE);
    write_all(w, c, FH_METER_REC_SIZE);
    n = fh_meter_read(&m, out, 8);
    CHECK(n == 1 && out[0].seq == 13 && out[0].flags == FH_METER_FLAG_RAW && out[0].bw == 20, "bad version skipped, next parsed: %d", n);
    CHECK(m.bad == 1, "bad versions counted: %llu", (unsigned long long)m.bad);
    /* truncated garbage before a valid record resyncs */
    uint8_t garbage[7] = { 1, 2, 3, 4, 5, 6, 7 };
    write_all(w, garbage, 7);
    write_all(w, c, FH_METER_REC_SIZE);
    n = fh_meter_read(&m, out, 8);
    CHECK(n == 1 && out[0].seq == 13, "garbage resync: %d", n);
    close(w);
    fh_meter_close(&m);
    CHECK(!fh_meter_is_open(&m), "closed");
    unlink(path); rmdir(dir);
}

static void conversion(void) {
    CHECK(sizeof(fh_meter_rec) == FH_METER_REC_SIZE, "48-byte record");
    CHECK(fh_meter_dbm(0, 20) == -127, "no power is not listening");
    CHECK(fh_meter_dbm(320, 20) == -91, "p 320 gain 20 -> -91, got %d", fh_meter_dbm(320, 20));
    CHECK(fh_meter_dbm(320, 10) == -81, "10 dB more gain: %d", fh_meter_dbm(320, 10));
    CHECK(fh_meter_dbm(320 * 10, 20) == -81, "10x power: %d", fh_meter_dbm(3200, 20));
    CHECK(fh_meter_dbm(1, 40) == -126, "clamped low: %d", fh_meter_dbm(1, 40));
    CHECK(fh_meter_dbm(0xffffffffu, -40) == 0, "clamped high: %d", fh_meter_dbm(0xffffffffu, -40));
}

int main(void) {
    parser();
    conversion();
    puts(fails ? "FAILED" : "ok");
    return fails != 0;
}
