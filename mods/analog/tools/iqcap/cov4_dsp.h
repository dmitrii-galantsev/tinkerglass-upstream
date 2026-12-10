// SPDX-License-Identifier: AGPL-3.0-or-later
/* cov4's processing, without the radio or files: host-tested in test/cov4_test.c. A sample is int8
 * [I0 Q0 I1 Q1 I2 Q2 I3 Q3]; -128 is taken as -127 everywhere, so that negating is exact. */
#ifndef COV4_DSP_H
#define COV4_DSP_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "cov4_fmt.h"
#ifdef __aarch64__
#include <arm_neon.h>
#endif

#define COV4_FLIP_AGE 5u                /* windows: a fast head turn moves a 16 cm pair by up to ~7 degrees a ms */

static const uint8_t COV4_PI[6] = { 0, 0, 0, 1, 1, 2 }, COV4_PJ[6] = { 1, 2, 3, 2, 3, 3 };

typedef struct { int64_t pw[4], re[6], im[6]; uint32_t clip[4]; uint8_t peak[4]; } cov4_sums;

static inline int cov4_c(int8_t v) { return v < -127 ? -127 : v; }

static inline void cov4_acc_scalar(const int8_t *x, uint32_t n, cov4_sums *s)
{
    for (uint32_t k = 0; k < n; k++, x += 8) {
        int I[4], Q[4];
        for (int c = 0; c < 4; c++) {
            I[c] = cov4_c(x[2 * c]); Q[c] = cov4_c(x[2 * c + 1]);
            s->pw[c] += I[c] * I[c] + Q[c] * Q[c];
            const int a = abs(I[c]) > abs(Q[c]) ? abs(I[c]) : abs(Q[c]);
            if (a > s->peak[c]) s->peak[c] = (uint8_t)a;
            s->clip[c] += (abs(I[c]) == 127) + (abs(Q[c]) == 127);
        }
        for (int p = 0; p < 6; p++) {
            const int i = COV4_PI[p], j = COV4_PJ[p];
            s->re[p] += I[i] * I[j] + Q[i] * Q[j];
            s->im[p] += Q[i] * I[j] - I[i] * Q[j];
        }
    }
}

static inline void cov4_clips(const int8_t *x, uint32_t n, cov4_sums *s)
{
    for (uint32_t k = 0; k < 8 * n; k++) s->clip[(k >> 1) & 3] += abs(cov4_c(x[k])) == 127;
}

#ifdef __aarch64__
/* 8 samples a round: vld4 on 16-bit (I, Q) pairs gives each chain as [I Q I Q ..]; T_i = [Q_i, -I_i] makes the
 * imaginary part a dot product too. An int32 lane takes at most 64516 a round: cov4_acc calls with 32768 samples or less. */
#define COV4_NEON_BODY(TERM)                                                                                 \
    const int8x16_t lo = vdupq_n_s8(-127);                                                                   \
    const int8x16_t sg = vreinterpretq_s8_s16(vdupq_n_s16((int16_t)0xff01));  /* bytes 1, -1 */               \
    int32x4_t P0 = vdupq_n_s32(0), P1 = P0, P2 = P0, P3 = P0;                                                \
    int32x4_t R0 = P0, R1 = P0, R2 = P0, R3 = P0, R4 = P0, R5 = P0;                                          \
    int32x4_t M0 = P0, M1 = P0, M2 = P0, M3 = P0, M4 = P0, M5 = P0;                                          \
    uint8x16_t K0 = vdupq_n_u8(0), K1 = K0, K2 = K0, K3 = K0;                                                \
    const uint32_t m = n & ~7u;                                                                              \
    for (uint32_t k = 0; k < m; k += 8) {                                                                    \
        const int16x8x4_t v = vld4q_s16((const int16_t *)(const void *)(x + 8 * k));                         \
        const int8x16_t a0 = vmaxq_s8(vreinterpretq_s8_s16(v.val[0]), lo);                                   \
        const int8x16_t a1 = vmaxq_s8(vreinterpretq_s8_s16(v.val[1]), lo);                                   \
        const int8x16_t a2 = vmaxq_s8(vreinterpretq_s8_s16(v.val[2]), lo);                                   \
        const int8x16_t a3 = vmaxq_s8(vreinterpretq_s8_s16(v.val[3]), lo);                                   \
        const int8x16_t t0 = vmulq_s8(vrev16q_s8(a0), sg);                                                   \
        const int8x16_t t1 = vmulq_s8(vrev16q_s8(a1), sg);                                                   \
        const int8x16_t t2 = vmulq_s8(vrev16q_s8(a2), sg);                                                   \
        K0 = vmaxq_u8(K0, vreinterpretq_u8_s8(vabsq_s8(a0)));                                                \
        K1 = vmaxq_u8(K1, vreinterpretq_u8_s8(vabsq_s8(a1)));                                                \
        K2 = vmaxq_u8(K2, vreinterpretq_u8_s8(vabsq_s8(a2)));                                                \
        K3 = vmaxq_u8(K3, vreinterpretq_u8_s8(vabsq_s8(a3)));                                                \
        P0 = TERM(P0, a0, a0); P1 = TERM(P1, a1, a1); P2 = TERM(P2, a2, a2); P3 = TERM(P3, a3, a3);          \
        R0 = TERM(R0, a0, a1); R1 = TERM(R1, a0, a2); R2 = TERM(R2, a0, a3);                                 \
        R3 = TERM(R3, a1, a2); R4 = TERM(R4, a1, a3); R5 = TERM(R5, a2, a3);                                 \
        M0 = TERM(M0, t0, a1); M1 = TERM(M1, t0, a2); M2 = TERM(M2, t0, a3);                                 \
        M3 = TERM(M3, t1, a2); M4 = TERM(M4, t1, a3); M5 = TERM(M5, t2, a3);                                 \
    }                                                                                                        \
    s->pw[0] += vaddlvq_s32(P0); s->pw[1] += vaddlvq_s32(P1); s->pw[2] += vaddlvq_s32(P2); s->pw[3] += vaddlvq_s32(P3); \
    s->re[0] += vaddlvq_s32(R0); s->re[1] += vaddlvq_s32(R1); s->re[2] += vaddlvq_s32(R2);                   \
    s->re[3] += vaddlvq_s32(R3); s->re[4] += vaddlvq_s32(R4); s->re[5] += vaddlvq_s32(R5);                   \
    s->im[0] += vaddlvq_s32(M0); s->im[1] += vaddlvq_s32(M1); s->im[2] += vaddlvq_s32(M2);                   \
    s->im[3] += vaddlvq_s32(M3); s->im[4] += vaddlvq_s32(M4); s->im[5] += vaddlvq_s32(M5);                   \
    const uint8_t k0 = vmaxvq_u8(K0), k1 = vmaxvq_u8(K1), k2 = vmaxvq_u8(K2), k3 = vmaxvq_u8(K3);            \
    if (k0 > s->peak[0]) s->peak[0] = k0;                                                                    \
    if (k1 > s->peak[1]) s->peak[1] = k1;                                                                    \
    if (k2 > s->peak[2]) s->peak[2] = k2;                                                                    \
    if (k3 > s->peak[3]) s->peak[3] = k3;                                                                    \
    if (k0 >= 127 || k1 >= 127 || k2 >= 127 || k3 >= 127) cov4_clips(x, m, s);  /* only where something clipped */ \
    cov4_acc_scalar(x + 8 * m, n - m, s);

static inline int32x4_t cov4_mull(int32x4_t acc, int8x16_t a, int8x16_t b)
{
    acc = vpadalq_s16(acc, vmull_s8(vget_low_s8(a), vget_low_s8(b)));
    return vpadalq_s16(acc, vmull_high_s8(a, b));
}

__attribute__((noinline)) static void cov4_acc_mull(const int8_t *x, uint32_t n, cov4_sums *s)
{
    COV4_NEON_BODY(cov4_mull)
}

__attribute__((target("dotprod"))) static inline int32x4_t cov4_sdot(int32x4_t acc, int8x16_t a, int8x16_t b)
{
    return vdotq_s32(acc, a, b);
}

__attribute__((noinline, target("dotprod"))) static void cov4_acc_dot(const int8_t *x, uint32_t n, cov4_sums *s)
{
    COV4_NEON_BODY(cov4_sdot)
}
#endif

enum { COV4_IMPL_SCALAR, COV4_IMPL_MULL, COV4_IMPL_DOT };

static inline void cov4_acc(int impl, const int8_t *x, uint32_t n, cov4_sums *s)
{
#ifdef __aarch64__
    while (n) {                         /* the int32 lanes: at most 32768 samples a call */
        const uint32_t c = n > 32768u ? 32768u : n;
        if (impl == COV4_IMPL_DOT) cov4_acc_dot(x, c, s);
        else if (impl == COV4_IMPL_MULL) cov4_acc_mull(x, c, s);
        else cov4_acc_scalar(x, c, s);
        x += 8u * c; n -= c;
    }
#else
    (void)impl;
    cov4_acc_scalar(x, n, s);
#endif
}

/* ---- decimation: box sums of N <= 256 samples per component ---- */
typedef struct { int32_t acc[8]; uint32_t cnt; } cov4_dec_st;

/* Adds n samples; writes finished outputs (8 int16 each) to out, returns how many */
static inline uint32_t cov4_dec(cov4_dec_st *d, uint32_t N, const int8_t *x, uint32_t n, int16_t *out)
{
    uint32_t o = 0;
#ifdef __aarch64__
    int16_t t[8];
    for (int c = 0; c < 8; c++) t[c] = (int16_t)d->acc[c];
    int16x8_t a = vld1q_s16(t);
    const int8x8_t lo = vdup_n_s8(-127);
    uint32_t cnt = d->cnt;
    for (uint32_t k = 0; k < n; k++, x += 8) {
        a = vaddw_s8(a, vmax_s8(vld1_s8(x), lo));
        if (++cnt == N) { vst1q_s16(out + 8 * o++, a); a = vdupq_n_s16(0); cnt = 0; }
    }
    vst1q_s16(t, a);
    for (int c = 0; c < 8; c++) d->acc[c] = t[c];
    d->cnt = cnt;
#else
    for (uint32_t k = 0; k < n; k++, x += 8) {
        for (int c = 0; c < 8; c++) d->acc[c] += cov4_c(x[c]);
        if (++d->cnt == N) {
            for (int c = 0; c < 8; c++) { out[8 * o + c] = (int16_t)d->acc[c]; d->acc[c] = 0; }
            o++; d->cnt = 0;
        }
    }
#endif
    return o;
}

/* ---- sub-bands: a K-point FFT of every bin_every-th block of K samples in a window ---- */
typedef struct {
    uint32_t K, every, lg;
    float *tw;                          /* K/2 twiddles (re, im) */
    uint16_t *rev;
    float *x[4];                        /* the block being filled, re/im interleaved */
    float *acc;                         /* K x 16 */
    uint32_t fill, blk, blocks;
} cov4_bins_st;

static inline int cov4_bins_init(cov4_bins_st *b, uint32_t K, uint32_t every)
{
    memset(b, 0, sizeof *b);
    if (K < 2 || K > 1024 || (K & (K - 1))) return -1;
    b->K = K; b->every = every ? every : 1;
    while ((1u << b->lg) < K) b->lg++;
    b->tw = malloc(K * sizeof(float));
    b->rev = malloc(K * sizeof(uint16_t));
    b->acc = calloc((size_t)K * 16, sizeof(float));
    for (int c = 0; c < 4; c++) b->x[c] = malloc(2 * K * sizeof(float));
    if (!b->tw || !b->rev || !b->acc || !b->x[0] || !b->x[1] || !b->x[2] || !b->x[3]) return -1;
    for (uint32_t k = 0; k < K / 2; k++) { b->tw[2 * k] = (float)cos(-2 * M_PI * k / K); b->tw[2 * k + 1] = (float)sin(-2 * M_PI * k / K); }
    for (uint32_t k = 0; k < K; k++) {
        uint32_t r = 0;
        for (uint32_t i = 0; i < b->lg; i++) r |= ((k >> i) & 1u) << (b->lg - 1 - i);
        b->rev[k] = (uint16_t)r;
    }
    return 0;
}

static inline void cov4_bins_free(cov4_bins_st *b)
{
    free(b->tw); free(b->rev); free(b->acc);
    for (int c = 0; c < 4; c++) free(b->x[c]);
    memset(b, 0, sizeof *b);
}

static inline void cov4_fft(const cov4_bins_st *b, float *x)
{
    const uint32_t K = b->K;
    for (uint32_t k = 0; k < K; k++) {
        const uint32_t r = b->rev[k];
        if (r > k) { float t = x[2 * k]; x[2 * k] = x[2 * r]; x[2 * r] = t; t = x[2 * k + 1]; x[2 * k + 1] = x[2 * r + 1]; x[2 * r + 1] = t; }
    }
    for (uint32_t len = 2; len <= K; len <<= 1) {
        const uint32_t h = len / 2, st = K / len;
        for (uint32_t i = 0; i < K; i += len)
            for (uint32_t j = 0; j < h; j++) {
                const float wr = b->tw[2 * j * st], wi = b->tw[2 * j * st + 1];
                float *u = x + 2 * (i + j), *v = x + 2 * (i + j + h);
                const float tr = v[0] * wr - v[1] * wi, ti = v[0] * wi + v[1] * wr;
                v[0] = u[0] - tr; v[1] = u[1] - ti;
                u[0] += tr; u[1] += ti;
            }
    }
}

static inline void cov4_bins_block(cov4_bins_st *b)
{
    for (int c = 0; c < 4; c++) cov4_fft(b, b->x[c]);
    for (uint32_t k = 0; k < b->K; k++) {
        float *a = b->acc + 16 * k;
        float I[4], Q[4];
        for (int c = 0; c < 4; c++) { I[c] = b->x[c][2 * k]; Q[c] = b->x[c][2 * k + 1]; a[c] += I[c] * I[c] + Q[c] * Q[c]; }
        for (int p = 0; p < 6; p++) {
            const int i = COV4_PI[p], j = COV4_PJ[p];
            a[4 + p] += I[i] * I[j] + Q[i] * Q[j];
            a[10 + p] += Q[i] * I[j] - I[i] * Q[j];
        }
    }
    b->blocks++;
}

/* n samples at window position pos (samples since the window began) */
static inline void cov4_bins_feed(cov4_bins_st *b, const int8_t *x, uint32_t n)
{
    const uint32_t K = b->K;
    while (n) {
        const uint32_t take = (b->blk % b->every) == 0;
        const uint32_t c = K - b->fill < n ? K - b->fill : n;
        if (take)
            for (uint32_t k = 0; k < c; k++)
                for (int ch = 0; ch < 4; ch++) {
                    b->x[ch][2 * (b->fill + k)] = (float)cov4_c(x[8 * k + 2 * ch]);
                    b->x[ch][2 * (b->fill + k) + 1] = (float)cov4_c(x[8 * k + 2 * ch + 1]);
                }
        b->fill += c; x += 8 * c; n -= c;
        if (b->fill == K) { if (take) cov4_bins_block(b); b->fill = 0; b->blk++; }
    }
}

/* ---- the driver: frames in, records out ---- */
typedef void (*cov4_emit_fn)(void *ctx, int file, const void *p, uint32_t n);   /* file 0: cov.bin, 1: dec.bin */

typedef struct {
    uint32_t W, N;                      /* window, decimation (0: off) */
    int impl;
    cov4_emit_fn emit; void *ctx;
    int8_t gain; uint32_t seg, epoch;
    uint64_t sample, stream, frames;
    uint16_t hseq;                      /* set by the caller before each frame */
    /* the window being summed */
    cov4_sums s;
    uint32_t in_win, seq, lost, wflags; uint16_t gaps;
    uint64_t w_sample, w_stream;
    /* each pair's phase in its last coherent window, for flips */
    float ph[6]; uint32_t ph_seq[6], ph_ok;
    uint32_t flips;
    cov4_dec_st d; int16_t *dbuf; uint32_t dfill, dcap;
    cov4_bins_st *bins;
} cov4_proc;

static inline int cov4_proc_init(cov4_proc *p, uint32_t W, uint32_t N, int impl, cov4_emit_fn emit, void *ctx)
{
    memset(p, 0, sizeof *p);
    if (W < 64 || N > 256) return -1;
    p->W = W; p->N = N; p->impl = impl; p->emit = emit; p->ctx = ctx;
    if (N) { p->dcap = W / N + 4096; p->dbuf = malloc(p->dcap * 16u); if (!p->dbuf) return -1; }
    return 0;
}

static inline void cov4_dec_flush(cov4_proc *p)
{
    if (p->dfill) p->emit(p->ctx, 1, p->dbuf, p->dfill * 16u);
    p->dfill = 0;
}

/* Which chains, flipped by 180 degrees, turn exactly the pairs in `pairs` (0 if no set does) */
static inline uint32_t cov4_flip_chains(uint32_t pairs)
{
    for (uint32_t s = 1; s < 16; s++) {
        if (s & 1u) continue;           /* chain 0 is the reference: the complement is the same flip */
        uint32_t cut = 0;
        for (int q = 0; q < 6; q++) if (((s >> COV4_PI[q]) ^ (s >> COV4_PJ[q])) & 1u) cut |= 1u << q;
        if (cut == pairs) return s;
    }
    return 0;
}

static inline void cov4_window_end(cov4_proc *p, uint64_t fr_t_us, uint64_t fr_end)
{
    cov4_win w;
    memset(&w, 0, sizeof w);
    w.r.type = COV4_WIN; w.r.len = sizeof w;
    w.seq = p->seq; w.sample = p->w_sample; w.stream = p->w_stream; w.fr_t_us = fr_t_us; w.fr_end = fr_end;
    w.n = p->in_win; w.lost = p->lost; w.gaps = p->gaps; w.gain = p->gain; w.seg = p->seg;
    w.flags = (uint8_t)p->wflags;
    w.frame = (uint32_t)p->frames; w.hseq = p->hseq;
    for (int c = 0; c < 4; c++) { w.pw[c] = p->s.pw[c]; w.peak[c] = p->s.peak[c]; w.clip[c] = p->s.clip[c]; if (p->s.peak[c] >= 127) w.flags |= COV4_WF_CLIP; }
    memcpy(w.re, p->s.re, sizeof w.re); memcpy(w.im, p->s.im, sizeof w.im);
    p->emit(p->ctx, 0, &w, sizeof w);

    /* flips: a coherent pair (|c| > 0.5) whose phase moved by more than 120 degrees since its last coherent full
     * window, at most COV4_FLIP_AGE windows ago (a window across the flip itself may be incoherent) */
    uint32_t jump = 0; float d[6] = { 0 };
    if (p->in_win == p->W)
        for (int q = 0; q < 6; q++) {
            const double pi_ = (double)p->s.pw[COV4_PI[q]], pj = (double)p->s.pw[COV4_PJ[q]];
            const double re = (double)p->s.re[q], im = (double)p->s.im[q];
            if (!(pi_ > 0 && pj > 0 && re * re + im * im > 0.25 * pi_ * pj)) continue;
            const float ph = (float)atan2(im, re);
            if (((p->ph_ok >> q) & 1u) && p->seq - p->ph_seq[q] <= COV4_FLIP_AGE) {
                float x = (ph - p->ph[q]) * (float)(180 / M_PI);
                while (x > 180) x -= 360;
                while (x < -180) x += 360;
                d[q] = x;
                if (fabsf(x) > 120) jump |= 1u << q;
            }
            p->ph[q] = ph; p->ph_seq[q] = p->seq; p->ph_ok |= 1u << q;
        }
    if (jump) {
        cov4_flip f;
        memset(&f, 0, sizeof f);
        f.r.type = COV4_FLIP; f.r.len = sizeof f;
        f.seq = p->seq; f.stream = p->w_stream; f.pairs = jump; f.chains = cov4_flip_chains(jump);
        memcpy(f.dphi, d, sizeof d);
        p->emit(p->ctx, 0, &f, sizeof f);
        p->flips++;
    }

    if (p->bins) {
        cov4_bins_st *b = p->bins;
        const uint32_t bytes = (uint32_t)sizeof(cov4_bins) + b->K * 16u * 4u;
        uint8_t buf[sizeof(cov4_bins) + 1024 * 64];
        cov4_bins *r = (cov4_bins *)(void *)buf;
        memset(r, 0, sizeof *r);
        r->r.type = COV4_BINS; r->r.len = (uint16_t)(bytes > 65535 ? 0 : bytes);
        r->seq = p->seq; r->k = (uint16_t)b->K; r->blocks = (uint16_t)b->blocks;
        memcpy(r->v, b->acc, b->K * 64u);
        if (r->r.len) p->emit(p->ctx, 0, r, bytes);
        memset(b->acc, 0, b->K * 64u);
        b->fill = 0; b->blk = 0; b->blocks = 0;
    }
    memset(&p->s, 0, sizeof p->s);
    p->in_win = 0; p->lost = 0; p->gaps = 0; p->wflags = 0;
    p->seq++;
}

/* One frame: n samples, after `lost` samples the radio reports missing and `missing` frames gone from its
 * sequence. fr_t_us: when it arrived. The caller emits GAP records (it knows the frame). */
static inline void cov4_proc_frame(cov4_proc *p, const int8_t *x, uint32_t n, uint32_t lost, uint32_t missing,
                                   uint64_t fr_t_us, uint32_t epoch)
{
    if (lost || missing) {
        p->stream += lost;
        if (!lost) p->stream += (uint64_t)missing * n;      /* not explained by the radio: a frame each */
        p->lost += lost ? lost : missing * n;
        p->gaps++;
    }
    if (epoch != p->epoch) { p->wflags |= COV4_WF_GAIN; p->epoch = epoch; }
    const uint64_t fr_end = p->stream + n;
    while (n) {
        if (p->in_win == 0) { p->w_sample = p->sample; p->w_stream = p->stream; }
        const uint32_t c = p->W - p->in_win < n ? p->W - p->in_win : n;
        cov4_acc(p->impl, x, c, &p->s);
        if (p->bins) cov4_bins_feed(p->bins, x, c);
        if (p->N) {
            if (p->dfill + c / p->N + 1 > p->dcap) cov4_dec_flush(p);
            p->dfill += cov4_dec(&p->d, p->N, x, c, p->dbuf + 8 * p->dfill);
        }
        p->in_win += c; p->sample += c; p->stream += c; x += 8 * c; n -= c;
        if (p->in_win == p->W) cov4_window_end(p, fr_t_us, fr_end);
    }
    p->frames++;
}

/* A new stream segment (the radio restarted its stream): the window so far is ended short */
static inline void cov4_proc_segment(cov4_proc *p, uint64_t t_us)
{
    if (p->in_win) cov4_window_end(p, t_us, p->stream);
    p->ph_ok = 0;
    p->seg++;
}

static inline void cov4_proc_finish(cov4_proc *p, uint64_t t_us)
{
    if (p->in_win) cov4_window_end(p, t_us, p->stream);
    if (p->N) cov4_dec_flush(p);
}

static inline void cov4_proc_free(cov4_proc *p) { free(p->dbuf); p->dbuf = NULL; }

#endif
