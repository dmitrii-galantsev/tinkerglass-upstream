// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef ANALOG_PAIR_H
#define ANALOG_PAIR_H
#include "../view/iq_pack.h"
#include "../view/antenna.h"
#include "pair_lut.h"
#if defined(__clang__)
#define PAIR_COLD __attribute__((minsize,noinline))
#else
#define PAIR_COLD __attribute__((noinline))
#endif

typedef struct { int primary, c, s, di, dq, gain; unsigned shift, peak, missing, even, dup0, dup1; } pair_mix_t;

static inline void pair_zero(void *p, unsigned n) { for (unsigned i = 0; i < n; i++) ((volatile unsigned char *)p)[i] = 0; }

static inline int pair_i(uint32_t z) { return (int16_t)z; }
static inline int pair_q(uint32_t z) { return (int16_t)(z >> 16); }
static inline int pair_abs(int a) { return a < 0 ? -a : a; }
static inline int pair_adc(int x) { return x < -2048 ? -2048 : x > 2047 ? 2047 : x; }

static inline int pair_radius(int x, int y)
{
    x = pair_abs(x); y = pair_abs(y);
    return x > y ? x + (3*y >> 3) : y + (3*x >> 3);
}

typedef struct { int x, y, r, rx, ry, rough, jumps, clip, peak, power; } pair_meter_t;

static PAIR_COLD void pair_observe(pair_meter_t *m, int x, int y, uint32_t next)
{
    const int i = pair_adc(pair_i(next)), q = pair_adc(pair_q(next));
    const int r = pair_radius(x, y), pk = pair_abs(x) > pair_abs(y) ? pair_abs(x) : pair_abs(y);
    m->x += x; m->y += y; m->r += r;
    m->rx += r*x; m->ry += r*y; m->power += x*x + y*y;
    m->rough += pair_abs(r - pair_radius(i, q));
    m->jumps += x*i + y*q < 0;
    m->clip += pk >= 2040;
    if (pk > m->peak) m->peak = pk;
}

enum { PAIR_PROBES = 64 };

static inline int pair_weight(pair_meter_t *m)
{
    m->x /= PAIR_PROBES; m->y /= PAIR_PROBES;
    m->power = m->power / PAIR_PROBES - m->x*m->x - m->y*m->y;
    m->r = (m->r + PAIR_PROBES/2) / PAIR_PROBES;
    const int noise = 1 + m->rough / PAIR_PROBES + m->jumps*m->r / (2*PAIR_PROBES);
    return m->power <= 1 || m->clip >= PAIR_PROBES/8 ? 0 : (m->r << 18) / (noise*noise);
}

static inline int pair_dc(int rx, int x, const pair_meter_t *m)
{
    if (!m->r || m->power < m->r*m->r/2) return 0;
    const int d = 2*(rx/PAIR_PROBES - m->r*x) / m->r;
    return pair_abs(d) <= m->r/3 ? d : 0;
}

static PAIR_COLD pair_mix_t pair_fit(const uint32_t *src, unsigned n, pair_meter_t m[2])
{
    pair_mix_t p;
    pair_zero(&p, sizeof p);
    if (n < 2) return p;
    pair_zero(m, 2*sizeof *m);
    int cr = 0, ci = 0;
    for (unsigned k = 0; k < PAIR_PROBES; ++k) {
        const unsigned start = k*(n-1)/PAIR_PROBES, end = (k+1)*(n-1)/PAIR_PROBES;
        const unsigned index = start + ((end-start)*((k*37u)&63u) >> 6);
        const uint32_t *v = src + 2*index;
        const unsigned same = (v[0] || v[1]) && v[0] == v[2] && v[1] == v[3];
        if (index & 1) p.dup1 += same;
        else { p.even++; p.dup0 += same; }
        const int x = pair_adc(pair_i(v[0])), y = pair_adc(pair_q(v[0]));
        const int i = pair_adc(pair_i(v[1])), q = pair_adc(pair_q(v[1]));
        pair_observe(&m[0], x, y, v[2]); pair_observe(&m[1], i, q, v[3]);
        cr += x*i + y*q; ci += y*i - x*q;
    }
    int w[2];
    for (unsigned j = 0; j < 2; ++j) w[j] = pair_weight(&m[j]);
    p.missing = !w[0] || !w[1];
    cr = cr/PAIR_PROBES - m[0].x*m[1].x - m[0].y*m[1].y;
    ci = ci/PAIR_PROBES - m[0].y*m[1].x + m[0].x*m[1].y;
    int norm = pair_radius(cr, ci);
    int coherent = norm && (int64_t)norm*norm*8 > (int64_t)m[0].power*m[1].power;
    if (!coherent) {
        const int64_t a = (int64_t)w[0]*m[0].r, b = (int64_t)w[1]*m[1].r;
        w[b > a ? 0 : 1] = 0;
    }
    p.primary = w[0] == 0 && w[1] == 0 ? m[1].power > m[0].power : w[1] > w[0];
    const int a = p.primary, b = 1-a;
    if (w[b] > 0 && w[a] > 0 && coherent) {
        while (w[a] > (1<<22)) { w[a] >>= 1; w[b] >>= 1; }
        if (norm >= (1<<22)) { norm >>= 2; cr /= 4; ci /= 4; }
        const int scale = (w[b] << 8) / w[a];
        p.c = scale*cr/norm; p.s = scale*(a ? -ci : ci)/norm;
    }
    const int dx = pair_dc(m[b].rx, m[b].x, &m[b]), dy = pair_dc(m[b].ry, m[b].y, &m[b]);
    p.di = pair_dc(m[a].rx, m[a].x, &m[a])*256 + p.c*dx - p.s*dy;
    p.dq = pair_dc(m[a].ry, m[a].y, &m[a])*256 + p.s*dx + p.c*dy;
    p.peak = (unsigned)m[a].peak;
    const int radius = m[a].r + pair_radius(p.c,p.s)*m[b].r/256;
    p.gain = (12*16384)/(radius > 12 ? radius : 12);
    p.shift = iqp_pick_shift(IQP_FMT_PHASE8, p.peak, 99u);
    return p;
}

static inline int pair_cell(int x)
{
#if defined(__ARM_FEATURE_DSP)
    return __builtin_arm_ssat(x, 5);
#else
    return x < -16 ? -16 : x > 15 ? 15 : x;
#endif
}

static __attribute__((noinline)) void pair_span(const uint32_t *src, unsigned n, uint8_t *dst, pair_mix_t p)
{
    const uint32_t *a = src + p.primary, *b = src + 1-p.primary;
    const int gain = p.gain;
    const int c = p.c*gain/256, s = p.s*gain/256;
    const int di = p.di/256, dq = p.dq/256;
    unsigned j = 0;
#if defined(__ARM_FEATURE_DSP)
    const int cs = (uint16_t)c | (uint32_t)(uint16_t)s << 16;
    const int dc = (uint16_t)di | (uint32_t)(uint16_t)dq << 16;
    if (n >= 2 && !((uintptr_t)dst & 1)) {
        uint8_t *out = dst;
        const uint32_t *aa = a, *bb = b;
        uint32_t u,v,r,x,y;
        j = n & ~1u;
        __asm__ volatile(
            "1:\n\t"
            "ldr %[u],[%[a]],#8\n\tldr %[v],[%[b]],#8\n\t"
            "qsub16 %[u],%[u],%[dc]\n\tldr %[x],[%[a]],#8\n\t"
            "smulbb %[r],%[u],%[g]\n\tsmultb %[u],%[u],%[g]\n\t"
            "qsub16 %[x],%[x],%[dc]\n\tsmlsd %[r],%[v],%[cs],%[r]\n\t"
            "smladx %[u],%[v],%[cs],%[u]\n\tldr %[v],[%[b]],#8\n\t"
            "smulbb %[y],%[x],%[g]\n\tsmultb %[x],%[x],%[g]\n\t"
            "ssat %[r],#5,%[r],asr #14\n\tssat %[u],#5,%[u],asr #14\n\t"
            "smlsd %[y],%[v],%[cs],%[y]\n\tsmladx %[x],%[v],%[cs],%[x]\n\t"
            "and %[u],%[u],#31\n\tbfi %[u],%[r],#5,#5\n\t"
            "ssat %[y],#5,%[y],asr #14\n\tssat %[x],#5,%[x],asr #14\n\t"
            "ldrb %[u],[%[lut],%[u]]\n\tand %[x],%[x],#31\n\t"
            "bfi %[x],%[y],#5,#5\n\tpld [%[a],#64]\n\tldrb %[x],[%[lut],%[x]]\n\t"
            "orr %[u],%[u],%[x],lsl #8\n\tstrh %[u],[%[o]],#2\n\t"
            "cmp %[o],%[end]\n\tbne 1b"
            : [a] "+&r"(aa), [b] "+&r"(bb), [o] "+&r"(out), [u] "=&r"(u), [v] "=&r"(v),
              [r] "=&r"(r), [x] "=&r"(x), [y] "=&r"(y)
            : [end] "r"(dst+j), [g] "r"(gain), [cs] "r"(cs), [dc] "r"(dc), [lut] "r"(pair_lut)
            : "cc", "memory");
    }
#endif
#if defined(__clang__)
#pragma clang loop unroll(disable)
#endif
    for (; j < n; j++) {
        const uint32_t u = a[2*j], v = b[2*j];
#if defined(__ARM_FEATURE_DSP)
        const int z = __builtin_arm_qsub16(u, dc);
        const int x = __builtin_arm_smlsd(v, cs, __builtin_arm_smulbb(z, gain));
        const int y = __builtin_arm_smladx(v, cs, __builtin_arm_smultb(z, gain));
#else
        const int x = (pair_i(u)-di)*gain + c*pair_i(v) - s*pair_q(v);
        const int y = (pair_q(u)-dq)*gain + s*pair_i(v) + c*pair_q(v);
#endif
        dst[j] = pair_lut[((unsigned)pair_cell(x >> 14)&31)*32 + ((unsigned)pair_cell(y >> 14)&31)];
    }
}

static inline int pair_enabled(uint32_t mask, uint32_t flags)
{
    const unsigned stride = flags & IQP_F_STRIDE(15);
    return (mask == 3 || mask == 12 || mask == 15) && (flags & IQP_F_PAIR) && (flags & IQP_F_CACHED) && !(flags & IQP_F_SLOWBUF) &&
        !(flags & IQP_F_IQ44) && (flags & IQP_F_BW(15)) == IQP_F_BW(4) && (!stride || stride == IQP_F_STRIDE(2));
}

typedef struct { unsigned avoid[2], strikes[2], divide; } pair_scout_t;

typedef struct { pair_mix_t mix; unsigned reuse; } pair_cache_t;
static inline int pair_refit(pair_cache_t *cache, unsigned n, int continuous) {
    if (!continuous || n < 4096 || n > 8192) { cache->reuse = 0; return 1; }
    if (cache->reuse && (cache->mix.c || cache->mix.s)) { cache->reuse = 0; return 0; }
    cache->reuse = 1;
    return 1;
}

typedef struct { unsigned late, dead, stop, switching, prev_cost, prev_budget; } pair_guard_t;
static inline void pair_overrun(pair_guard_t *g, struct iqp_pair_trace *d, unsigned backlog) {
    if (!d->frames && !d->startup_skip) { d->startup_skip = backlog; return; }
    if (!g->stop) { g->stop = IQP_PAIR_RING; d->backlog = backlog; }
}
static inline void pair_guard(pair_guard_t *g, unsigned slow, unsigned missing) {
    if (g->stop) return;
    g->late = slow ? g->late+1 : 0;
    g->dead = missing ? g->dead+1 : 0;
    if (g->late >= 4) { g->stop = IQP_PAIR_DEADLINE; return; }
    if (g->dead >= 12) g->stop = IQP_PAIR_LANE;
}
static inline void pair_timing(pair_guard_t *g, unsigned cycles, unsigned budget, unsigned missing) {
    pair_guard(g, cycles+g->prev_cost > budget+g->prev_budget, missing);
    g->prev_cost = cycles; g->prev_budget = budget;
}

static PAIR_COLD int pair_bad_picture(const uint8_t *v, unsigned n)
{
    enum { COLS = 32, ROWS = 6, LINE = 980 };
    if (n < ROWS*LINE) return -1;
    int folded[COLS], jumps = 0, best = 0;
    for (unsigned col = 0; col < COLS; col++) {
        int s = 0;
        for (unsigned row = 0; row < ROWS; row++) {
            const unsigned k = row*LINE + col*LINE/COLS;
            for (unsigned j = 0; j < 4; j++) {
                const int d = (int8_t)(uint8_t)(v[k+j+1]-v[k+j]);
                s += d; jumps += pair_abs(d)>64;
            }
        }
        folded[col] = s;
    }
    for (unsigned j = 0; j < COLS; j++) {
        const int l = folded[(j+COLS-2)%COLS], r = folded[(j+3)%COLS];
        const int floor = (folded[j]+folded[(j+1)%COLS])/2;
        const int depth = (l < r ? l : r)-floor;
        if (depth > best) best = depth;
    }
    return best < 11*ROWS*4 || jumps > COLS*ROWS*4/7;
}

static inline void pair_observed(pair_scout_t *s, unsigned group, const uint8_t *ph, unsigned n)
{
    if (++s->divide % 4u) return;
    const int bad = pair_bad_picture(ph, n);
    if (bad < 0) return;
    s->strikes[group] = bad ? s->strikes[group]+1u : 0u;
    if (!bad) s->avoid[group] = 0;
    if (s->strikes[group] >= 3u) { s->avoid[group] = 160u; s->strikes[group] = 3u; }
}

static inline uint32_t pair_choose(pair_scout_t *s, antenna_t *picker, const uint32_t x[4])
{
    uint32_t p[4] = {0};
    for (unsigned j=0; j<2; j++) {
        if (s->avoid[j]) s->avoid[j]--;
        const unsigned a=x[2*j], b=x[2*j+1], weak=a<b?a:b;
        p[j]=(a+b-weak/4u)/2u;
    }
    const int a = s->avoid[0]!=0, b = s->avoid[1]!=0;
    if (a != b && p[0] && p[1]) p[a ? 0 : 1] = 0;
    return antenna_pick(picker,p);
}
#endif
