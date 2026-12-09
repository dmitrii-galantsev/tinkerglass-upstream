// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../hook/pair.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { N = 8176 };
static uint32_t iq[2*N];
static uint8_t lut[IQP_LUT_SIZE], out[N];
static double truth[N];
static pair_meter_t meters[2];
static int fails;
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "%d: %s\n", __LINE__, #e); fails++; } } while (0)
static uint32_t state = 64983;
static double noise(void) {
    state = 1664525u*state + 1013904223u;
    return 2.0*(state >> 8)/16777216 - 1;
}
static uint32_t pack(double i, double q) { return (uint16_t)lrint(i) | (uint32_t)(uint16_t)lrint(q) << 16; }

static double error(const uint8_t *p) {
    double e = 0;
    for (int j = 1; j < N; j++) {
        const double d = (int8_t)(uint8_t)(p[j]-p[j-1])*2*M_PI/256;
        const double r = remainder(d-truth[j], 2*M_PI);
        e += r*r;
    }
    return e/N;
}

static void run(double phase, int dead, int noisy, int dc) {
    double a = 0;
    uint8_t first[N];
    for (int j = 0; j < N; j++) {
        truth[j] = .51 + .62*sin(.31*j);
        a += truth[j];
        iq[2*j] = pack(450*cos(a) + 145*noise() + dc, 450*sin(a) + 145*noise());
        iq[2*j+1] = dead ? (uint32_t)dc : pack(450*cos(a+phase)+(noisy ? 900 : 145)*noise(), 450*sin(a+phase)+(noisy ? 900 : 145)*noise()-dc);
        first[j] = iqp_phase_byte(iq[2*j], 4, lut);
    }
    const pair_mix_t p = pair_fit(iq, N, meters);
    pair_span(iq, N, out, p);
    const double ratio = error(out) / error(first);
    if (dead) { CHECK(p.primary == 0 && p.c == 0 && p.s == 0); CHECK(ratio < 1.10); return; }
    if (noisy) { CHECK(p.primary == 0); CHECK(abs(p.c)+abs(p.s) < 85); CHECK(ratio < 1.12); return; }
    CHECK(p.c != 0 || p.s != 0);
    CHECK(ratio < .67);
}

int main(void) {
    const unsigned f = IQP_F_PAIR|IQP_F_CACHED|IQP_F_BW(4);
    CHECK(pair_enabled(3,f) && pair_enabled(12,f) && pair_enabled(15,f));
    CHECK(!pair_enabled(3,f^IQP_F_PAIR) && !pair_enabled(5,f) && !pair_enabled(3,f|IQP_F_IQ44));
    CHECK(!pair_enabled(3,f|IQP_F_BW(5)) && !pair_enabled(3,f|IQP_F_STRIDE(4)));
    iqp_build_phase_lut(lut);
    for (unsigned i=0; i<1024; i++) {
        const int x=(int)((i>>5)^16)-16, y=(int)((i&31)^16)-16;
        CHECK(abs((int8_t)(uint8_t)(pair_lut[i] - iqp_cell_phase(x,y))) <= 1);
    }
    for (int j = 0; j < 8; j++) run(j*M_PI/4, 0, 0, j%2 ? 65 : 0);
    run(M_PI,1,0,150); run(1.2,0,1,0);
    for (int j = 0; j < N; j++) { uint32_t z = iq[2*j]; iq[2*j] = 0; iq[2*j+1] = z; }
    const pair_mix_t p = pair_fit(iq, N, meters);
    CHECK(p.primary == 1 && p.c == 0 && p.s == 0);
    uint32_t short_block[] = {0x80007fffu,0x7fff8000u};
    pair_span(short_block,1,out,pair_fit(short_block,1,meters));
    pair_guard_t guard={0};
    for (int j=0;j<30;j++) pair_guard(&guard,j%4!=0,j%12!=0);
    CHECK(!guard.stop);
    for (int j=0;j<4;j++) pair_guard(&guard,1,0);
    CHECK(guard.stop);
    pair_cache_t cache = {.mix.c=64};
    CHECK(pair_refit(&cache,8176,1)); CHECK(!pair_refit(&cache,8176,1)); CHECK(pair_refit(&cache,8176,1));
    CHECK(pair_refit(&cache,8176,0)); CHECK(pair_refit(&cache,8176,1));
    cache.mix.c=0; CHECK(pair_refit(&cache,8176,1));
    CHECK(pair_refit(&cache,16,1)); CHECK(pair_refit(&cache,8176,1));
    struct iqp_pair_trace trace = {0}; guard=(pair_guard_t){0};
    pair_overrun(&guard,&trace,800000); CHECK(!guard.stop && trace.startup_skip==800000);
    trace.frames++; pair_overrun(&guard,&trace,760000); CHECK(guard.stop==IQP_PAIR_RING && trace.backlog==760000);
    guard=(pair_guard_t){0};
    for(int j=0;j<10;j++) pair_timing(&guard,j%2?80:110,100,0);
    CHECK(!guard.stop);
    for(int j=0;j<10;j++) pair_timing(&guard,j%2?90:120,100,0);
    CHECK(guard.stop==IQP_PAIR_DEADLINE);
    pair_overrun(&guard,&trace,755000); CHECK(guard.stop==IQP_PAIR_DEADLINE);
    guard=(pair_guard_t){0};
    for (int j=0;j<12;j++) pair_guard(&guard,0,1);
    CHECK(guard.stop==IQP_PAIR_LANE);
    uint32_t meters4[4]={40000,40000,1000,1000};
    antenna_t pick={0}; pair_scout_t scout={0};
    CHECK(pair_choose(&scout,&pick,meters4)==0);
    for(int j=0;j<N;j++) out[j]=(uint8_t)(5*j);
    CHECK(pair_bad_picture(out,N)==1);
    for(int j=0;j<12;j++) pair_observed(&scout,0,out,N);
    CHECK(pair_choose(&scout,&pick,meters4)==1);
    for(int j=0, ph=0;j<N;j++) { ph += (j%976 < 72 ? -50 : -8); out[j]=(uint8_t)ph; }
    CHECK(pair_bad_picture(out,N)==0);
    return fails != 0;
}
