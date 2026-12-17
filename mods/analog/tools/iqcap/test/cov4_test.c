// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host test of cov4's processing (test/run.sh): exact sums against a reference in every implementation the CPU has,
 * then a synthetic stream (tone and FM, known chain phases, a gap, a sign flip, tones in sub-bands) through the driver.
 * cov4_test --write <dir> [seconds]: a synthetic run with head motion (cov.bin, dec.bin) for cov4.py's test. */
#include <stdio.h>
#include "../cov4_dsp.h"
#include "../cov4_live.h"
#ifdef __aarch64__
#include <sys/auxv.h>
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng = 1;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng; }
static double urand(void) { return (rnd() >> 8) * (1.0 / 16777216.0); }

/* ---- records into memory ---- */
typedef struct { uint8_t *p; size_t n, cap; } mem_t;
static mem_t out[2];
static void put(mem_t *m, const void *p, size_t n)
{
    if (m->n + n > m->cap) { m->cap = (m->n + n) * 2 + 4096; m->p = realloc(m->p, m->cap); }
    memcpy(m->p + m->n, p, n); m->n += n;
}
static void emit_mem(void *ctx, int file, const void *p, uint32_t n) { (void)ctx; put(&out[file], p, n); }

/* ---- 1: the sums, exactly ---- */
static void ref_sums(const int8_t *x, uint32_t n, cov4_sums *s)
{
    memset(s, 0, sizeof *s);
    for (uint32_t k = 0; k < n; k++) {
        long I[4], Q[4];
        for (int c = 0; c < 4; c++) {
            I[c] = x[8 * k + 2 * c] < -127 ? -127 : x[8 * k + 2 * c];
            Q[c] = x[8 * k + 2 * c + 1] < -127 ? -127 : x[8 * k + 2 * c + 1];
            s->pw[c] += I[c] * I[c] + Q[c] * Q[c];
            s->clip[c] += (labs(I[c]) == 127) + (labs(Q[c]) == 127);
            const long a = labs(I[c]) > labs(Q[c]) ? labs(I[c]) : labs(Q[c]);
            if (a > s->peak[c]) s->peak[c] = (uint8_t)a;
        }
        for (int p = 0; p < 6; p++) {
            const int i = COV4_PI[p], j = COV4_PJ[p];
            s->re[p] += I[i] * I[j] + Q[i] * Q[j];
            s->im[p] += Q[i] * I[j] - I[i] * Q[j];
        }
    }
}

static int impls(int *list)
{
    int n = 0;
    list[n++] = COV4_IMPL_SCALAR;
#ifdef __aarch64__
    list[n++] = COV4_IMPL_MULL;
    if (getauxval(AT_HWCAP) & (1 << 20)) list[n++] = COV4_IMPL_DOT;
#endif
    return n;
}

static void test_exact(void)
{
    const uint32_t N = 70001;           /* odd: tails; > 32768: the chunking */
    int8_t *x = malloc(N * 8);
    for (int round = 0; round < 3; round++) {
        for (uint32_t k = 0; k < N * 8; k++) {
            const uint32_t r = rnd();
            x[k] = round == 0 ? (int8_t)(r >> 24) : round == 1 ? (int8_t)((r >> 28) - 8) : (int8_t)((r & 1) ? -128 : 127);
        }
        cov4_sums ref; ref_sums(x, N, &ref);
        int list[3]; const int ni = impls(list);
        for (int i = 0; i < ni; i++) {
            for (uint32_t split = 1; split <= 7; split += 3) {
                cov4_sums s; memset(&s, 0, sizeof s);
                /* in uneven pieces, as frames and windows cut it */
                for (uint32_t at = 0, piece = 1; at < N; at += piece, piece = piece * 3 + split) {
                    if (piece > N - at) piece = N - at;
                    cov4_acc(list[i], x + 8 * at, piece, &s);
                }
                CHECK(!memcmp(s.pw, ref.pw, sizeof s.pw) && !memcmp(s.re, ref.re, sizeof s.re) && !memcmp(s.im, ref.im, sizeof s.im),
                      "impl %d round %d: sums differ (pw0 %lld vs %lld, im5 %lld vs %lld)", list[i], round,
                      (long long)s.pw[0], (long long)ref.pw[0], (long long)s.im[5], (long long)ref.im[5]);
                CHECK(!memcmp(s.peak, ref.peak, 4) && !memcmp(s.clip, ref.clip, sizeof s.clip), "impl %d round %d: peak/clip differ (clip0 %u vs %u)",
                      list[i], round, s.clip[0], ref.clip[0]);
            }
        }
        printf("exact sums, round %d: %d implementation(s) agree with the reference\n", round, ni);
    }
    /* decimation against a box sum */
    for (uint32_t N2 = 1; N2 <= 256; N2 = N2 * 4 + 3) {
        cov4_dec_st d; memset(&d, 0, sizeof d);
        int16_t *o = malloc((N / N2 + 2) * 16);
        uint32_t got = 0;
        for (uint32_t at = 0, piece = 5; at < N; at += piece, piece += 777) {
            if (piece > N - at) piece = N - at;
            got += cov4_dec(&d, N2, x + 8 * at, piece, o + 8 * got);
        }
        CHECK(got == N / N2, "dec %u: %u outputs, want %u", N2, got, N / N2);
        int bad = 0;
        for (uint32_t k = 0; k < got && !bad; k++)
            for (int c = 0; c < 8; c++) {
                int sum = 0;
                for (uint32_t j = 0; j < N2; j++) { const int v = x[8 * (k * N2 + j) + c]; sum += v < -127 ? -127 : v; }
                if (sum != o[8 * k + c]) bad = 1;
            }
        CHECK(!bad, "dec %u: box sums differ", N2);
        free(o);
    }
    puts("decimation: box sums exact");
    free(x);
}

/* ---- synthetic four-chain signal: a carrier with FM, a complex gain per chain, noise, rounded to int8 ---- */
typedef struct { double f, dev, rate, th, amp, noise; uint64_t n; } gen_t;

static void gen(gen_t *g, int8_t *x, uint32_t n, const double ph[4], const double a[4])
{
    for (uint32_t k = 0; k < n; k++, g->n++) {
        const double c = cos(g->th), s = sin(g->th);
        for (int ch = 0; ch < 4; ch++) {
            const double cr = cos(ph[ch]) * a[ch] * g->amp, ci = sin(ph[ch]) * a[ch] * g->amp;
            double I = c * cr - s * ci + g->noise * (urand() - 0.5) * 3.46, Q = c * ci + s * cr + g->noise * (urand() - 0.5) * 3.46;
            I = I > 127 ? 127 : I < -127 ? -127 : I; Q = Q > 127 ? 127 : Q < -127 ? -127 : Q;
            x[8 * k + 2 * ch] = (int8_t)lrint(I); x[8 * k + 2 * ch + 1] = (int8_t)lrint(Q);
        }
        g->th += 2 * M_PI * (g->f + g->dev * sin(2 * M_PI * g->rate * (double)g->n));
        if (g->th > M_PI) g->th -= 2 * M_PI;
        if (g->th < -M_PI) g->th += 2 * M_PI;
    }
}

static double wrapd(double x) { while (x > 180) x -= 360; while (x < -180) x += 360; return x; }

/* ---- 2: the driver on a stream ---- */
static void test_stream(int impl)
{
    out[0].n = out[1].n = 0;
    const uint32_t W = 15360, FS = 3966, N = 16, FRAMES = 400;          /* 1.59 M samples, 103 windows */
    cov4_proc p;
    CHECK(cov4_proc_init(&p, W, N, impl, emit_mem, NULL) == 0, "init");
    p.gain = 7;
    gen_t g = { .f = 0.013, .dev = 0.02, .rate = 1.0 / 5000, .amp = 70, .noise = 3 };
    int8_t *x = malloc(FS * 8);
    int8_t *all = malloc((size_t)FS * FRAMES * 8);
    const double a[4] = { 1.0, 0.8, 0.6, 0.4 };
    uint64_t sample = 0;
    const uint32_t flip_at = 60 * W + 5000;     /* chain 2 turned by 180 degrees from this sample, mid-window */
    for (uint32_t f = 0; f < FRAMES; f++) {
        /* chain phases drift slowly: a direction changing in time */
        double ph[4];
        const double t = (double)sample / W;
        for (int c = 0; c < 4; c++) ph[c] = c * 0.9 + 0.3 * c * sin(t / 30.0);
        for (uint32_t k = 0; k < FS; k += 64) {
            double q[4]; memcpy(q, ph, sizeof q);
            if (sample + k >= flip_at) q[2] += M_PI;
            gen(&g, x + 8 * k, FS - k < 64 ? FS - k : 64, q, a);
        }
        memcpy(all + (size_t)f * FS * 8, x, FS * 8);
        const uint32_t lost = f == 37 ? 1000 : 0, missing = f == 37 ? 1 : 0;
        p.hseq = (uint16_t)f;
        cov4_proc_frame(&p, x, FS, lost, missing, 1000 + f, 0);
        sample += FS;
    }
    cov4_proc_finish(&p, 99999);

    /* walk the records */
    uint32_t wins = 0, flips = 0, bad_phase = 0, flip_seq = 0, flip_chains = 0; uint64_t nsum = 0, lost = 0;
    double worst = 0;
    cov4_live_acc live;
    memset(&live, 0, sizeof live);
    for (size_t o = 0; o < out[0].n;) {
        const cov4_rec *r = (const cov4_rec *)(out[0].p + o);
        if (r->type == COV4_WIN) {
            const cov4_win *w = (const cov4_win *)r;
            CHECK(w->seq == wins, "window seq %u, want %u", w->seq, wins);
            nsum += w->n; lost += w->lost;
            /* the expected phase of each pair: at the window's middle sample (the drift is slow) */
            const double t = (double)(w->sample + w->n / 2) / W;
            double ph[4];
            for (int c = 0; c < 4; c++) ph[c] = c * 0.9 + 0.3 * c * sin(t / 30.0);
            const int mixed = w->sample < flip_at && w->sample + w->n > flip_at;
            if (w->sample + w->n / 2 >= flip_at) ph[2] += M_PI;
            for (int q = 0; q < 6 && w->n == W && !mixed; q++) {
                const int i = COV4_PI[q], j = COV4_PJ[q];
                const double got = atan2((double)w->im[q], (double)w->re[q]) * 180 / M_PI;
                const double want = (ph[i] - ph[j]) * 180 / M_PI;
                const double e = fabs(wrapd(got - want));
                if (e > worst) worst = e;
                if (e > 1.0) bad_phase++;
                const double coh = hypot((double)w->re[q], (double)w->im[q]) / sqrt((double)w->pw[i] * (double)w->pw[j]);
                CHECK(coh > 0.98, "window %u pair %d: coherence %.3f", w->seq, q, coh);
            }
            if (w->n == W && !mixed) {
                const double r10 = (double)w->pw[1] / (double)w->pw[0], r30 = (double)w->pw[3] / (double)w->pw[0];
                CHECK(fabs(r10 - 0.64) < 0.02 && fabs(r30 - 0.16) < 0.01, "window %u: power ratios %.3f %.3f", w->seq, r10, r30);
            }
            CHECK(w->gain == 7, "gain");
            if (w->seq >= 10 && w->seq < 20) cov4_live_add(&live, w);
            wins++;
        } else if (r->type == COV4_FLIP) {
            const cov4_flip *f = (const cov4_flip *)r;
            flips++; flip_seq = f->seq; flip_chains = f->chains;
            CHECK(f->pairs == 0x2au, "flip pairs %#x, want 0x2a", f->pairs);
        }
        o += r->len;
    }
    /* the live sums of windows 10 to 19: chain phases against chain 0 and the levels of the generator, less the gain */
    {
        cov4_live_out lo;
        CHECK(cov4_live_get(&live, 7, &lo) == 1 && live.windows == 10, "live: %u windows", live.windows);
        const double t = (15.0 * W) / W;
        for (int j = 1; j < 4; j++) {
            const double want = wrapd((j * 0.9 + 0.3 * j * sin(t / 30.0)) * 180 / M_PI);
            CHECK(fabs(wrapd(lo.ph[j - 1] - want)) <= 2, "live phase of chain %d: %d, want %.1f", j, lo.ph[j - 1], want);
            CHECK(lo.co[j - 1] >= 98, "live coherence of chain %d: %d", j, lo.co[j - 1]);
            const double dp = 20 * log10(a[j] / a[0]) * 10;
            CHECK(fabs((lo.p[j] - lo.p[0]) - dp) <= 3, "live level of chain %d against 0: %d, want %.0f (dB x 10)", j, lo.p[j] - lo.p[0], dp);
        }
        double ms = 0;
        for (size_t o = 0; o < out[0].n;) {
            const cov4_rec *r = (const cov4_rec *)(out[0].p + o);
            if (r->type == COV4_WIN && ((const cov4_win *)r)->seq == 10) ms = (double)((const cov4_win *)r)->pw[0] / W;
            o += r->len;
        }
        CHECK(abs(lo.p[0] - (int)lrint((10 * log10(ms) - 7) * 10)) <= 3, "live level of chain 0: %d", lo.p[0]);
        cov4_live_acc z; memset(&z, 0, sizeof z);
        CHECK(cov4_live_get(&z, 0, &lo) == 0, "live: empty sums give nothing");
    }
    CHECK(nsum == (uint64_t)FS * FRAMES, "windows hold %llu samples, want %llu", (unsigned long long)nsum, (unsigned long long)FS * FRAMES);
    CHECK(lost == 1000, "lost %llu, want 1000", (unsigned long long)lost);
    CHECK(wins == (FS * FRAMES + W - 1) / W, "%u windows", wins);
    CHECK(bad_phase == 0, "%u pair phases off by more than 1 degree (worst %.2f)", bad_phase, worst);
    CHECK(flips == 1 && flip_chains == 4u && (flip_seq == 60 || flip_seq == 61), "flips %u at window %u, chains %#x", flips, flip_seq, flip_chains);
    /* decimated output: box sums of the received samples, the gap not filled */
    const uint32_t nd = (uint32_t)(out[1].n / 16);
    CHECK(nd == FS * FRAMES / N, "dec outputs %u, want %u", nd, FS * FRAMES / N);
    int dbad = 0;
    for (uint32_t k = 0; k < nd && !dbad; k++)
        for (int c = 0; c < 8; c++) {
            int s = 0;
            for (uint32_t j = 0; j < N; j++) s += all[8 * (k * N + j) + c];
            if (s != ((int16_t *)(void *)out[1].p)[8 * k + c]) dbad = 1;
        }
    CHECK(!dbad, "decimated output differs from the box sums");
    printf("stream (impl %d): %u windows, worst pair phase error %.3f degrees, 1000 lost samples counted, flip found at window %u (chain 2), dec exact\n",
           impl, wins, worst, flip_seq);
    cov4_proc_free(&p);
    free(x); free(all);
}

/* ---- 3: sub-bands: tones at bin centres with a delay per chain ---- */
static void test_bins(int impl)
{
    out[0].n = out[1].n = 0;
    const uint32_t W = 15360, K = 16, FS = 3966;
    cov4_proc p;
    CHECK(cov4_proc_init(&p, W, 0, impl, emit_mem, NULL) == 0, "init");
    cov4_bins_st b;
    CHECK(cov4_bins_init(&b, K, 4) == 0, "bins init");
    p.bins = &b;
    const int bins[3] = { 1, 3, -2 };
    const double tau[4] = { 0, 0.15, -0.1, 0.3 }, off[4] = { 0, 1.0, -2.0, 0.5 };   /* samples, radians */
    int8_t *x = malloc(FS * 8);
    uint64_t n0 = 0;
    for (int f = 0; f < 12; f++) {
        for (uint32_t k = 0; k < FS; k++) {
            const uint64_t n = n0 + k;
            for (int c = 0; c < 4; c++) {
                double I = 0, Q = 0;
                for (int t = 0; t < 3; t++) {
                    const double fr = (double)bins[t] / K;
                    const double a = 2 * M_PI * fr * ((double)n - tau[c]) + off[c] + t;
                    I += 30 * cos(a); Q += 30 * sin(a);
                }
                x[8 * k + 2 * c] = (int8_t)lrint(I); x[8 * k + 2 * c + 1] = (int8_t)lrint(Q);
            }
        }
        cov4_proc_frame(&p, x, FS, 0, 0, 0, 0);
        n0 += FS;
    }
    cov4_proc_finish(&p, 0);
    int seen = 0; double worst = 0;
    for (size_t o = 0; o < out[0].n;) {
        const cov4_rec *r = (const cov4_rec *)(out[0].p + o);
        if (r->type == COV4_BINS) {
            const cov4_bins *bb = (const cov4_bins *)r;
            CHECK(bb->k == K && r->len == sizeof(cov4_bins) + K * 64, "bins record");
            if (bb->blocks == W / K / 4) {
                seen++;
                for (int t = 0; t < 3; t++) {
                    const int kk = (bins[t] + (int)K) % (int)K;
                    const float *v = bb->v + 16 * kk;
                    for (int q = 0; q < 6; q++) {
                        const int i = COV4_PI[q], j = COV4_PJ[q];
                        const double want = (off[i] - off[j] - 2 * M_PI * bins[t] / K * (tau[i] - tau[j])) * 180 / M_PI;
                        const double got = atan2(v[10 + q], v[4 + q]) * 180 / M_PI;
                        const double e = fabs(wrapd(got - want));
                        if (e > worst) worst = e;
                    }
                }
            }
        }
        o += r->len;
    }
    CHECK(seen >= 2, "full bins windows %d", seen);
    CHECK(worst < 1.0, "bin phase error %.2f degrees", worst);
    printf("bins (impl %d): %d windows, per-bin phase with delays right to %.3f degrees\n", impl, seen, worst);
    cov4_bins_free(&b);
    cov4_proc_free(&p);
    free(x);
}

/* ---- --write: a synthetic run with head motion, for cov4.py ---- */
static void quat_ypr(double yaw, double pitch, double roll, double q[4])     /* ZYX, degrees; as tg_hub_imu_ypr */
{
    const double cy = cos(yaw * M_PI / 360), sy = sin(yaw * M_PI / 360), cp = cos(pitch * M_PI / 360), sp = sin(pitch * M_PI / 360);
    const double cr = cos(roll * M_PI / 360), sr = sin(roll * M_PI / 360);
    q[0] = cr * cp * cy + sr * sp * sy; q[1] = sr * cp * cy - cr * sp * sy;
    q[2] = cr * sp * cy + sr * cp * sy; q[3] = cr * cp * sy - sr * sp * cy;
}

static void rot(const double q[4], const double v[3], double o[3], int inverse)
{
    const double w = q[0], x = inverse ? -q[1] : q[1], y = inverse ? -q[2] : q[2], z = inverse ? -q[3] : q[3];
    const double R[3][3] = { { 1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y) },
                             { 2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x) },
                             { 2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y) } };
    for (int i = 0; i < 3; i++) o[i] = R[i][0] * v[0] + R[i][1] * v[1] + R[i][2] * v[2];
}

static void motion(double t, double *yaw, double *pitch, double *roll)
{
    *yaw = 70 * sin(2 * M_PI * t / 9) + (t > 14 ? (t - 14) * 60 : 0);
    *pitch = 20 * sin(2 * M_PI * t / 3.1);
    *roll = 15 * sin(2 * M_PI * t / 4.3);
}

static FILE *wf[2];
static void emit_file(void *ctx, int file, const void *p, uint32_t n) { (void)ctx; fwrite(p, 1, n, wf[file]); }

static int write_run(const char *dir, double secs)
{
    const double rate = 1.536e6;
    const uint32_t W = 1536, FS = 3966, N = 16;
    char path[512];
    snprintf(path, sizeof path, "%s/cov.bin", dir); wf[0] = fopen(path, "wb");
    snprintf(path, sizeof path, "%s/dec.bin", dir); wf[1] = fopen(path, "wb");
    if (!wf[0] || !wf[1]) { puts("cannot write"); return 1; }
    cov4_hdr h;
    memset(&h, 0, sizeof h);
    h.magic = COV4_MAGIC; h.version = COV4_VERSION; h.hdr_bytes = sizeof h; h.kind = COV4_KIND_MAIN;
    h.rate_hz = (uint32_t)rate; h.window = W; h.mhz = 5695; h.gain = 3; h.dec = N; h.frame_samples = FS;
    h.t0_mono_us = 5000000; h.t0_real_us = 1765400000000000ull;
    snprintf(h.rev, sizeof h.rev, "synthetic");
    fwrite(&h, sizeof h, 1, wf[0]);
    h.kind = COV4_KIND_DEC; fwrite(&h, sizeof h, 1, wf[1]);
    /* the truth: antennas in the head frame (m; x forward, y left, z up), chain offsets, a source in the world */
    const double P[4][3] = { { 0.07, 0.05, 0.0 }, { 0.07, -0.05, 0.0 }, { -0.03, 0.08, 0.03 }, { -0.03, -0.08, 0.03 } };
    const double off[4] = { 0, 1.0, -2.0, 0.5 };
    const double az = 30 * M_PI / 180, el = 5 * M_PI / 180;
    const double u[3] = { cos(el) * cos(az), cos(el) * sin(az), sin(el) };
    const double k = 2 * M_PI / (299792458.0 / 5695e6);
    cov4_proc p;
    if (cov4_proc_init(&p, W, N, COV4_IMPL_SCALAR, emit_file, NULL) < 0) return 1;
    p.gain = 3;
    gen_t g = { .f = 0.01, .dev = 0.05, .rate = 1.0 / 2000, .amp = 60, .noise = 4 };
    int8_t *x = malloc(FS * 8);
    const double a[4] = { 1.0, 0.9, 0.7, 0.8 };
    const uint64_t total = (uint64_t)(secs * rate);
    uint64_t sample = 0, imu_next = 0; uint32_t imu_seq = 1, fr = 0;
    const uint64_t t0 = h.t0_mono_us + 200000;
    while (sample < total) {
        for (uint32_t s = 0; s < FS; s += 256) {
            const double t = (double)(sample + s) / rate;
            double yaw, pitch, roll, q[4], v[3], ph[4];
            motion(t, &yaw, &pitch, &roll); quat_ypr(yaw, pitch, roll, q);
            rot(q, u, v, 1);            /* the source's direction in the head frame */
            for (int c = 0; c < 4; c++) ph[c] = k * (P[c][0] * v[0] + P[c][1] * v[1] + P[c][2] * v[2]) + off[c];
            gen(&g, x + 8 * s, FS - s < 256 ? FS - s : 256, ph, a);
        }
        const uint64_t arrive = t0 + (uint64_t)((sample + FS) / rate * 1e6) + 400 + rnd() % 3000;
        /* IMU at 100 Hz on the same clock, before the frame that follows it */
        while (imu_next <= (uint64_t)((sample + FS) / rate * 1e6)) {
            double yaw, pitch, roll, q[4];
            motion(imu_next * 1e-6, &yaw, &pitch, &roll); quat_ypr(yaw, pitch, roll, q);
            cov4_imu m; memset(&m, 0, sizeof m);
            m.r.type = COV4_IMU; m.r.len = sizeof m; m.seq = imu_seq++;
            m.mcu_t_us = (uint32_t)(imu_next + 123456789u); m.hub_t_us = t0 + imu_next + 300; m.recv_us = t0 + imu_next + 450;
            for (int c = 0; c < 4; c++) m.q[c] = (float)q[c];
            fwrite(&m, sizeof m, 1, wf[0]);
            imu_next += 10000;
        }
        if (fr == 1000 || fr == 1001) {
            cov4_mark mk; memset(&mk, 0, sizeof mk);
            mk.r.type = COV4_MARK; mk.r.len = sizeof mk; mk.dev = 0; mk.code = 158; mk.value = fr == 1000;
            mk.ev_us = arrive - 2000; mk.recv_us = arrive - 1900;
            fwrite(&mk, sizeof mk, 1, wf[0]);
        }
        p.hseq = (uint16_t)fr++;
        cov4_proc_frame(&p, x, FS, 0, 0, arrive, 0);
        sample += FS;
    }
    cov4_proc_finish(&p, t0 + (uint64_t)(sample / rate * 1e6));
    fclose(wf[0]); fclose(wf[1]);
    printf("wrote %s: %.1f s synthetic, %u windows\n", dir, secs, p.seq);
    cov4_proc_free(&p);
    free(x);
    return 0;
}

int main(int c, char **v)
{
    if (c >= 3 && !strcmp(v[1], "--write")) return write_run(v[2], c >= 4 ? atof(v[3]) : 20);
    test_exact();
    int list[3]; const int ni = impls(list);
    for (int i = 0; i < ni; i++) { test_stream(list[i]); test_bins(list[i]); }
    printf(fails ? "cov4_test: %d FAILED\n" : "cov4_test: all passed\n", fails);
    return fails != 0;
}
