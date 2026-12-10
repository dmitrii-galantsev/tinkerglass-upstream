// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "iqrec.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint8_t frame[sizeof(struct iqp_frame_hdr) + IQP_FRAME_MAX];

static size_t synth(int i) {
    struct iqp_frame_hdr *h = (void *)frame;
    *h = (struct iqp_frame_hdr){ .magic = IQP_MAGIC, .seq = (uint16_t)i, .fmt = IQP_FMT_IQ44 | (uint8_t)((i & 3) << 4),
                                 .shift = (uint8_t)(i % 13), .n = (uint16_t)(i % 7 ? 8176 : i % 3 ? 0 : 1234), .peak = (uint16_t)(i * 37),
                                 .lost = i % 7 ? 0u : (uint32_t)i * 100 };
    for (unsigned k = 0; k < h->n; k++) frame[sizeof *h + k] = (uint8_t)(i * 31 + k * 7);
    return sizeof *h + h->n;
}

static long slurp(const char *path, uint8_t **out) {
    FILE *f = fopen(path, "rb");
    CHECK(f);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    *out = malloc((size_t)n + 1);
    CHECK(fread(*out, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    return n;
}

/* A synthetic recording, read back as -r reads it and written as -o writes it: the same bytes */
static void roundtrip(const char *dir) {
    char in[512], out[512];
    snprintf(in, sizeof in, "%s/in.iqp", dir);
    snprintf(out, sizeof out, "%s/out.iqp", dir);
    FILE *f = fopen(in, "wb");
    CHECK(f);
    for (int i = 0; i < 500; i++) { const size_t n = synth(i); CHECK(fwrite(frame, 1, n, f) == n); }
    fclose(f);
    CHECK(iqrec_open(out, 1u << 20) == 0);
    f = fopen(in, "rb");
    static uint8_t buf[sizeof frame];
    int got, frames = 0;
    while ((got = iqrec_read(f, buf, sizeof buf)) == 1) {
        iqrec_put((void *)buf);
        frames++;
        if (frames % 50 == 0) usleep(2000);
    }
    CHECK(got == 0);
    fclose(f);
    iqrec_stats_t s;
    iqrec_close(&s);
    CHECK(frames == 500 && s.frames == 500 && s.dropped == 0 && !s.failed);
    uint8_t *a, *b;
    const long na = slurp(in, &a), nb = slurp(out, &b);
    CHECK(na == nb && (uint64_t)nb == s.bytes && !memcmp(a, b, (size_t)na));
    free(a); free(b);
}

/* The writer stalls: whole frames are dropped and counted, every frame kept is intact and in order */
static void drops(const char *dir) {
    char out[512];
    snprintf(out, sizeof out, "%s/drop.iqp", dir);
    const size_t ring = 10 * (sizeof(struct iqp_frame_hdr) + 8176) + 100;
    CHECK(iqrec_open(out, ring) == 0);
    iqrec_test_stall(1);
    for (int i = 1; i <= 30; i++) if (i % 7) { synth(i); iqrec_put((void *)frame); }
    iqrec_test_stall(0);
    iqrec_stats_t s;
    iqrec_close(&s);
    CHECK(s.frames == 10 && s.dropped == 16 && s.dropped_bytes == 16 * (sizeof(struct iqp_frame_hdr) + 8176));
    FILE *f = fopen(out, "rb");
    static uint8_t buf[sizeof frame];
    int n = 0, i = 1;
    for (int got; (got = iqrec_read(f, buf, sizeof buf)) == 1; n++, i++) {
        if (!(i % 7)) i++;
        const size_t k = synth(i);
        CHECK(!memcmp(buf, frame, k));
    }
    fclose(f);
    CHECK(n == 10);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    roundtrip(argv[1]);
    drops(argv[1]);
    puts("ok");
    return 0;
}
