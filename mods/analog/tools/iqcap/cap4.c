// SPDX-License-Identifier: AGPL-3.0-or-later
/* cap4 <mhz> <seconds> <out.cs8> [snapdir]: four antennas at 20 MHz (README.md).
 * (1) the stream as the goggles get it: int8 [I0 Q0 I1 Q1 I2 Q2 I3 Q3] at 15.36 MS/s (two 30.72 MS/s records
 *     averaged), frames concatenated; where samples are missing, <out.cs8>.gaps says so;
 * (2) with snapdir: three snapshots of the radio's ring at its own 30.72 MS/s, read after the stream stops. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "radio.h"
#include "iq_pack.h"

int radio_dump(uint32_t addr, uint32_t len, uint8_t *dst);     /* radio_dump.c */

#define RING_BASE 0x732f0000u           /* the hook's ring (hook/hook.c PK_RING_BASE) */
#define RING_LEN  0xb4000u              /* 6 subframes */

static uint64_t us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }
static uint8_t ring[RING_LEN];

int main(int c, char **v) {
    if (c < 4) { puts("usage: cap4 <mhz> <seconds> <out.cs8> [snapdir]"); return 1; }
    if (radio_open() < 0) return 1;
    const int mhz = atoi(v[1]); const double secs = atof(v[2]);
    const uint32_t flags = RADIO_FLAGS_20 | IQP_F_FOUR;
    int gain = 20;
    if (radio_tune(mhz) < 0) { puts("tune failed"); radio_close(); return 1; }
    /* gain: the strongest antenna's peak toward 1600 on the 16-bit scale (about 100 of 127 in the bytes) */
    for (int round = 0; round < 6; round++) {
        radio_gain(gain);
        if (radio_start(RADIO_ALL, flags) < 0) { puts("start failed"); radio_close(); return 1; }
        int pk = 0; const uint64_t t0 = us();
        while (us() - t0 < 400000u) { radio_frame_t *f = radio_next(1000); if (!f) break; if (us() - t0 > 200000u && f->u.h.peak > pk) pk = f->u.h.peak; radio_done(); }
        radio_stop();
        const int step = pk >= 2000 ? -12 : (int)lrint(20 * log10(1600.0 / (pk < 16 ? 16 : pk)));   /* clipped: how far over is unknown */
        printf("gain %d: peak %d\n", gain, pk);
        if (abs(step) < 3) break;
        gain += step; gain = gain < -40 ? -40 : gain > 35 ? 35 : gain;
    }
    /* into RAM first: the goggles' flash does not take 123 MB/s (frames were dropped writing straight to it) */
    const uint64_t want = (uint64_t)(secs * 15.36e6);
    uint8_t *mem = malloc(want * 8u + 65536u);
    if (!mem) { printf("no %.0f MB of RAM for %.2f s\n", want * 8e-6, secs); radio_close(); return 1; }
    char gp[512]; snprintf(gp, sizeof gp, "%s.gaps", v[3]);
    FILE *o = fopen(v[3], "wb"), *g = fopen(gp, "w");
    if (!o || !g) { puts("cannot write the output"); radio_close(); return 1; }
    fprintf(g, "# sample (where the gap is, in the file's samples) lost (samples missing there, as the radio reports) frames_missing\n");
    if (radio_start(RADIO_ALL, flags) < 0) { puts("start failed"); radio_close(); return 1; }
    uint64_t samples = 0, lost = 0, t_first = 0, t_last = 0; unsigned frames = 0, gaps = 0; uint16_t seq = 0;
    struct timespec rt; clock_gettime(CLOCK_REALTIME, &rt);
    while (samples < want) {
        radio_frame_t *f = radio_next(1000); if (!f) { puts("stream stopped"); break; }
        if ((f->u.h.fmt & IQP_FMT_MASK) == IQP_FMT_IQ8X4) {
            const unsigned missing = frames ? (uint16_t)(f->u.h.seq - seq - 1u) : 0u;
            if (frames && (missing || f->u.h.lost)) { fprintf(g, "%llu %u %u\n", (unsigned long long)samples, (unsigned)f->u.h.lost, missing); gaps++; lost += f->u.h.lost; }
            seq = f->u.h.seq;
            t_last = us(); if (!frames) t_first = t_last;
            const uint64_t room = want + 8192u - samples, n = f->u.h.n < room ? f->u.h.n : room;
            memcpy(mem + samples * 8u, f->u.bytes + sizeof f->u.h, n * 8u); samples += n; frames++;
        }
        radio_done();
    }
    radio_stop();
    fwrite(mem, 8, samples, o); fclose(o); fclose(g); free(mem);
    printf("stream: %llu samples (%.2f s at 15.36 MS/s), %u frames, %u gaps (%llu samples), gain %d\n",
           (unsigned long long)samples, samples / 15.36e6, frames, gaps, (unsigned long long)lost, gain);
    printf("t_mono_us %llu %llu realtime_start_us %lld\n", (unsigned long long)t_first, (unsigned long long)t_last, (long long)rt.tv_sec * 1000000ll + rt.tv_nsec / 1000);
    for (int k = 0; c > 4 && k < 3; k++) {
        if (radio_start(RADIO_ALL, flags) < 0) break;
        const uint64_t t0 = us(); while (us() - t0 < 300000u) { if (radio_next(1000)) radio_done(); }
        radio_stop();
        int ok = 1;
        for (uint32_t off = 0; off < sizeof ring && ok; off += 0x10000u) ok = radio_dump(RING_BASE + off, 0x10000u, ring + off) == 0;
        printf("snapshot %d: %s\n", k, ok ? "ok" : "read failed");
        if (!ok) break;
        char p[512]; snprintf(p, sizeof p, "%s/ring%d.cs8", v[4], k);
        FILE *f = fopen(p, "wb"); if (f) { fwrite(ring, 1, sizeof ring, f); fclose(f); }
    }
    radio_close();
    return 0;
}
