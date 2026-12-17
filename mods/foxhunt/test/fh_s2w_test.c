// SPDX-License-Identifier: AGPL-3.0-or-later
/* fh_s2w against synthetic records (s2w_synth.h).
 * cc -O2 -Wall -Wextra -Werror -std=gnu11 -I mods/foxhunt/radio -I mods/foxhunt/test -o /tmp/fh_s2w_test \
 *    mods/foxhunt/test/fh_s2w_test.c mods/foxhunt/radio/fh_s2w.c && /tmp/fh_s2w_test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fh_s2w.h"
#include "s2w_synth.h"

static int fails, test_fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; test_fails++; } } while (0)

static const char *cur_test;
static void begin(const char *name) { cur_test = name; test_fails = 0; }
static void finish(void) { printf("%s %s\n", test_fails ? "FAIL" : "PASS", cur_test); }

typedef struct { fh_s2w_level *v; int n, cap; int changed; } res;
typedef struct { res r; uint64_t records, skipped, bad; int mhz; } exp_t;

static void res_add(res *r, const fh_s2w_level *l, int n) {
    if (n <= 0) return;
    if (r->n + n > r->cap) {
        r->cap = (r->n + n) * 2 + 16;
        r->v = realloc(r->v, (size_t)r->cap * sizeof *r->v);
        if (!r->v) abort();
    }
    memcpy(r->v + r->n, l, (size_t)n * sizeof *l);
    r->n += n;
}
static void res_free(res *r) { free(r->v); memset(r, 0, sizeof *r); }

static void feed(fh_s2w *p, const uint8_t *d, size_t n, res *r) {
    int cap = (int)(n / 24) + 2, ch = 0;
    fh_s2w_level *o = malloc((size_t)cap * sizeof *o);
    int k = fh_s2w_feed(p, d, (int)n, o, cap, &ch);
    res_add(r, o, k);
    if (ch) r->changed++;
    free(o);
}

static void end(fh_s2w *p, res *r) {
    fh_s2w_level o[2];
    res_add(r, o, fh_s2w_end(p, o, 2));
}

static void feed_chunks(fh_s2w *p, const uint8_t *d, size_t n, size_t chunk, res *r) {
    for (size_t i = 0; i < n; i += chunk) feed(p, d + i, n - i < chunk ? n - i : chunk, r);
}

static void exp_level(exp_t *e, unsigned tick, int a, int b, int c, int d) {
    fh_s2w_level l = { (uint16_t)tick, { (int8_t)a, (int8_t)b, (int8_t)c, (int8_t)d }, 0 };
    res_add(&e->r, &l, 1);
}

static int same(const exp_t *e, const fh_s2w *p, const res *r, size_t bytes, const char *what) {
    int ok = 1;
    if (r->n != e->r.n) { printf("  %s: %d levels, want %d\n", what, r->n, e->r.n); return 0; }
    for (int i = 0; i < r->n && ok; i++)
        if (memcmp(&r->v[i], &e->r.v[i], sizeof r->v[i])) {
            printf("  %s: level %d is tick %u %d %d %d %d, want tick %u %d %d %d %d\n", what, i, r->v[i].tick, r->v[i].dbm[0],
                   r->v[i].dbm[1], r->v[i].dbm[2], r->v[i].dbm[3], e->r.v[i].tick, e->r.v[i].dbm[0], e->r.v[i].dbm[1],
                   e->r.v[i].dbm[2], e->r.v[i].dbm[3]);
            ok = 0;
        }
    if (p->records != e->records) { printf("  %s: records %llu, want %llu\n", what, (unsigned long long)p->records, (unsigned long long)e->records); ok = 0; }
    if (p->skipped != e->skipped) { printf("  %s: skipped %llu, want %llu\n", what, (unsigned long long)p->skipped, (unsigned long long)e->skipped); ok = 0; }
    if (p->bad != e->bad) { printf("  %s: bad %llu, want %llu\n", what, (unsigned long long)p->bad, (unsigned long long)e->bad); ok = 0; }
    if (p->bytes != bytes) { printf("  %s: bytes %llu, want %zu\n", what, (unsigned long long)p->bytes, bytes); ok = 0; }
    if (p->mhz != e->mhz) { printf("  %s: mhz %d, want %d\n", what, p->mhz, e->mhz); ok = 0; }
    if (p->overflow) { printf("  %s: overflow %llu\n", what, (unsigned long long)p->overflow); ok = 0; }
    if (p->have) { printf("  %s: %d bytes still carried after end\n", what, p->have); ok = 0; }
    return ok;
}

static unsigned rnd(unsigned *s) { return (*s = *s * 1664525u + 1013904223u) >> 8; }

/* A mixed stream and what the parser must say about it. */
static void gen(s2w_buf *b, exp_t *e, unsigned seed, int nticks, unsigned tick0, int rough, int cut_tail) {
    static const unsigned others[] = { 0x5063, 0x509b, 0x1208, 0x1142, 0x7001 };
    static const int mhzs[] = { 5633, 5695, 5733, 5805 };
    static const unsigned badlens[] = { 0, 23, 4097, 65535 };
    unsigned tick = tick0;
    for (int i = 0; i < nticks; i++) {
        unsigned mask = 1 + rnd(&seed) % 7, order[3] = { 0, 1, 2 };
        int best_prio = 0, best[4] = { 0 }, base = -(20 + (int)(rnd(&seed) % 80));
        tick = (tick + 1 + rnd(&seed) % 3) & 0xffff;
        for (int k = 2; k > 0; k--) { unsigned j = rnd(&seed) % (unsigned)(k + 1), t = order[k]; order[k] = order[j]; order[j] = t; }
        for (int k = 0; k < 3; k++) {
            unsigned m = order[k];
            int v[4], valid = 1;
            if (!(mask >> m & 1)) continue;
            for (int l = 0; l < 4; l++) v[l] = base - l - (int)m * 5;
            if (rnd(&seed) % 9 == 0) v[rnd(&seed) % 4] = -127;
            if (rnd(&seed) % 8 == 0) {
                static const int badv[] = { 1, 5, -128, -300 };
                v[rnd(&seed) % 4] = badv[rnd(&seed) % 4];
                valid = 0;
            }
            if (m == 0) s2w_level_6085(b, tick, v); else if (m == 1) s2w_level_6231(b, tick, v); else s2w_level_1020(b, tick, v);
            e->records++;
            if (!valid) { e->bad++; continue; }
            if (3 - (int)m > best_prio) { best_prio = 3 - (int)m; for (int l = 0; l < 4; l++) best[l] = v[l]; }
        }
        if (best_prio) exp_level(e, tick, best[0], best[1], best[2], best[3]);
        if (rnd(&seed) % 6 == 0) {
            int mhz = mhzs[rnd(&seed) % 4];
            if (rnd(&seed) & 1) s2w_chan_6041(b, tick, mhz); else s2w_chan_6044(b, tick, mhz);
            e->mhz = mhz; e->records++;
        }
        if (rnd(&seed) % 5 == 0) {
            s2w_filler(b, tick, others[rnd(&seed) % 5], (int)(rnd(&seed) % 300));
            e->records++;
        }
        if (rough && rnd(&seed) % 10 == 0) {
            int n = 1 + (int)(rnd(&seed) % 40);
            s2w_garbage(b, n, rnd(&seed));
            e->skipped += (uint64_t)n;
        }
        if (rough && rnd(&seed) % 20 == 0) {
            int pad = (int)(rnd(&seed) % 10);
            s2w_badlen(b, badlens[rnd(&seed) % 4], pad, rnd(&seed));
            e->skipped += (uint64_t)(4 + pad);
        }
    }
    if (cut_tail) { s2w_cut(b, tick, 0x5063, 50, 11); e->skipped += 11; }
}

static void check_feeds(const s2w_buf *b, const exp_t *e, const char *what, int every_cut, int slow) {
    static const size_t chunks[] = { 1, 3, 5, 13, 100, 4096, 65536 };
    fh_s2w p;
    res r;
    for (size_t c = 0; c < sizeof chunks / sizeof *chunks; c++) {
        if (chunks[c] == 1 && !slow) continue;
        memset(&r, 0, sizeof r);
        fh_s2w_init(&p);
        feed_chunks(&p, b->d, b->n, chunks[c], &r);
        end(&p, &r);
        EXPECT(same(e, &p, &r, b->n, what));
        res_free(&r);
    }
    memset(&r, 0, sizeof r);
    fh_s2w_init(&p);
    feed(&p, b->d, b->n, &r);
    end(&p, &r);
    EXPECT(same(e, &p, &r, b->n, what));
    res_free(&r);
    if (!every_cut) return;
    for (size_t k = 0; k <= b->n; k++) {
        memset(&r, 0, sizeof r);
        fh_s2w_init(&p);
        feed(&p, b->d, k, &r);
        feed(&p, b->d + k, b->n - k, &r);
        end(&p, &r);
        if (!same(e, &p, &r, b->n, what)) { printf("  cut at %zu\n", k); EXPECT(0); res_free(&r); break; }
        res_free(&r);
    }
}

static void test_single(void) {
    const int q[4] = { -48, -49, -51, -47 };
    begin("one message alone, held until end");
    for (int m = 0; m < 3; m++) {
        s2w_buf b; fh_s2w p; res r = { 0 };
        s2w_init(&b); fh_s2w_init(&p);
        if (m == 0) s2w_level_6085(&b, 28, q); else if (m == 1) s2w_level_6231(&b, 28, q); else s2w_level_1020(&b, 28, q);
        feed(&p, b.d, b.n, &r);
        EXPECT(r.n == 0);
        EXPECT(p.records == 1 && p.skipped == 0 && p.have == 0 && p.bytes == b.n);
        end(&p, &r);
        EXPECT(r.n == 1 && r.v[0].tick == 28);
        EXPECT(r.v[0].dbm[0] == -48 && r.v[0].dbm[1] == -49 && r.v[0].dbm[2] == -51 && r.v[0].dbm[3] == -47);
        end(&p, &r);
        EXPECT(r.n == 1);
        s2w_free(&b); res_free(&r);
    }
    finish();
}

static void test_next_tick_releases(void) {
    const int a[4] = { -40, -41, -42, -43 }, c[4] = { -60, -61, -62, -63 };
    s2w_buf b; fh_s2w p; res r = { 0 };
    begin("a level of another tick releases the held one");
    s2w_init(&b); fh_s2w_init(&p);
    s2w_level_6085(&b, 100, a);
    s2w_filler(&b, 101, 0x5063, 50);
    feed(&p, b.d, b.n, &r);
    EXPECT(r.n == 0);
    s2w_clear(&b);
    s2w_level_6085(&b, 101, c);
    feed(&p, b.d, b.n, &r);
    EXPECT(r.n == 1 && r.v[0].tick == 100 && r.v[0].dbm[0] == -40 && r.v[0].dbm[3] == -43);
    end(&p, &r);
    EXPECT(r.n == 2 && r.v[1].tick == 101 && r.v[1].dbm[0] == -60);
    s2w_free(&b); res_free(&r);
    finish();
}

static void test_priority(void) {
    static const int perm[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };
    const int v[3][4] = { { -10, -11, -12, -13 }, { -20, -21, -22, -23 }, { -30, -31, -32, -33 } };
    begin("0x6085 wins over 0x6231 over 0x1020 in any order");
    for (int o = 0; o < 6; o++)
        for (unsigned mask = 1; mask < 8; mask++) {
            s2w_buf b; fh_s2w p; res r = { 0 };
            int win = -1;
            s2w_init(&b); fh_s2w_init(&p);
            for (int k = 0; k < 3; k++) {
                int m = perm[o][k];
                if (!(mask >> m & 1)) continue;
                if (m == 0) s2w_level_6085(&b, 777, v[0]); else if (m == 1) s2w_level_6231(&b, 777, v[1]); else s2w_level_1020(&b, 777, v[2]);
            }
            for (int m = 0; m < 3 && win < 0; m++) if (mask >> m & 1) win = m;
            feed(&p, b.d, b.n, &r);
            end(&p, &r);
            EXPECT(r.n == 1 && p.records == (uint64_t)__builtin_popcount(mask));
            if (r.n == 1) for (int l = 0; l < 4; l++) EXPECT(r.v[0].dbm[l] == v[win][l]);
            s2w_free(&b); res_free(&r);
        }
    {
        s2w_buf b; fh_s2w p; res r = { 0 };
        const int x[4] = { -1, -2, -3, -4 }, y[4] = { -5, -6, -7, -8 };
        s2w_init(&b); fh_s2w_init(&p);
        s2w_level_6085(&b, 5, x); s2w_level_6085(&b, 5, y);
        feed(&p, b.d, b.n, &r); end(&p, &r);
        EXPECT(r.n == 1 && r.v[0].dbm[0] == -5);
        s2w_free(&b); res_free(&r);
    }
    finish();
}

static void test_lanes(void) {
    begin("-127 lanes pass, other values outside -127..0 are dropped and counted");
    {
        const int q[4] = { -127, -50, -127, 0 }, all[4] = { -127, -127, -127, -127 };
        s2w_buf b; fh_s2w p; res r = { 0 };
        s2w_init(&b); fh_s2w_init(&p);
        s2w_level_6085(&b, 1, q); s2w_level_6231(&b, 2, q); s2w_level_1020(&b, 3, q); s2w_level_6085(&b, 4, all); s2w_level_1020(&b, 5, all);
        feed(&p, b.d, b.n, &r); end(&p, &r);
        EXPECT(r.n == 5 && p.bad == 0);
        for (int i = 0; i < 3 && i < r.n; i++)
            EXPECT(r.v[i].dbm[0] == -127 && r.v[i].dbm[1] == -50 && r.v[i].dbm[2] == -127 && r.v[i].dbm[3] == 0);
        if (r.n == 5) for (int i = 3; i < 5; i++) for (int l = 0; l < 4; l++) EXPECT(r.v[i].dbm[l] == FH_S2W_NOT_LISTENING);
        s2w_free(&b); res_free(&r);
    }
    {
        static const int badv[] = { 1, 5, 127, 128, -128, -200, -300, 100000, -100000 };
        for (unsigned i = 0; i < sizeof badv / sizeof *badv; i++)
            for (int m = 0; m < 3; m++) {
                int q[4] = { -50, -51, -52, -53 };
                s2w_buf b; fh_s2w p; res r = { 0 };
                q[i % 4] = badv[i];
                s2w_init(&b); fh_s2w_init(&p);
                if (m == 0) s2w_level_6085(&b, 9, q); else if (m == 1) s2w_level_6231(&b, 9, q); else s2w_level_1020(&b, 9, q);
                feed(&p, b.d, b.n, &r); end(&p, &r);
                EXPECT(r.n == 0 && p.bad == 1 && p.records == 1);
                s2w_free(&b); res_free(&r);
            }
    }
    {
        const int bad[4] = { -50, 3, -52, -53 }, good[4] = { -60, -61, -62, -63 };
        s2w_buf b; fh_s2w p; res r = { 0 };
        s2w_init(&b); fh_s2w_init(&p);
        s2w_level_6085(&b, 9, bad); s2w_level_6231(&b, 9, good);
        feed(&p, b.d, b.n, &r); end(&p, &r);
        EXPECT(r.n == 1 && r.v[0].dbm[0] == -60 && p.bad == 1);
        s2w_free(&b); res_free(&r);
    }
    finish();
}

static void test_channel(void) {
    begin("channel messages 0x6041 and 0x6044, MHz = nf + 3186");
    {
        s2w_buf b; fh_s2w p; res r = { 0 };
        int ch;
        fh_s2w_level o[4];
        s2w_init(&b); fh_s2w_init(&p);
        EXPECT(p.mhz == 0);
        s2w_chan_6041(&b, 26, 5633);
        fh_s2w_feed(&p, b.d, (int)b.n, o, 4, &ch);
        EXPECT(ch == 1 && p.mhz == 5633 && p.mhz_tick == 26);
        s2w_clear(&b); s2w_chan_6044(&b, 927, 5633);
        fh_s2w_feed(&p, b.d, (int)b.n, o, 4, &ch);
        EXPECT(ch == 0 && p.mhz == 5633 && p.mhz_tick == 26);
        s2w_clear(&b); s2w_chan_6044(&b, 930, 5695);
        fh_s2w_feed(&p, b.d, (int)b.n, o, 4, &ch);
        EXPECT(ch == 1 && p.mhz == 5695 && p.mhz_tick == 930);
        s2w_clear(&b); s2w_chan_6041(&b, 940, 5733);
        fh_s2w_feed(&p, b.d, (int)b.n, o, 4, &ch);
        EXPECT(ch == 1 && p.mhz == 5733 && p.mhz_tick == 940);
        s2w_clear(&b); s2w_filler(&b, 941, 0x5063, 50);
        fh_s2w_feed(&p, b.d, (int)b.n, o, 4, &ch);
        EXPECT(ch == 0 && p.mhz == 5733);
        s2w_clear(&b); s2w_filler(&b, 942, 0x6041, 14); s2w_filler(&b, 943, 0x6044, 16);
        fh_s2w_feed(&p, b.d, (int)b.n, o, 4, &ch);
        EXPECT(ch == 0 && p.mhz == 5733 && p.records == 7);
        s2w_free(&b); res_free(&r);
    }
    finish();
}

static void test_other_and_junk(void) {
    s2w_buf b; exp_t e = { { 0 }, 0, 0, 0, 0 };
    uint8_t stray = 0xf6;
    begin("other ids, wrong lengths, garbage, stray magic bytes");
    s2w_init(&b);
    s2w_filler(&b, 1, 0x5063, 50); e.records++;
    s2w_garbage(&b, 17, 1); e.skipped += 17;
    s2w_badlen(&b, 23, 5, 2); e.skipped += 9;
    s2w_badlen(&b, 4097, 3, 3); e.skipped += 7;
    s2w_filler(&b, 2, 0x509b, 4); e.records++;
    s2w_badlen(&b, 0, 0, 4); e.skipped += 4;
    s2w_badlen(&b, 65535, 8, 5); e.skipped += 12;
    s2w_filler(&b, 3, 0x6085, 20); e.records++;
    s2w_filler(&b, 4, 0x1208, 0); e.records++;
    s2w_filler(&b, 5, 0x7001, 4072); e.records++;
    s2w_filler(&b, 6, 0x6231, 10); e.records++;
    s2w_filler(&b, 7, 0x1020, 7); e.records++;
    s2w_put(&b, &stray, 1); e.skipped++;
    s2w_filler(&b, 8, 0x5063, 50); e.records++;
    s2w_put(&b, &stray, 1); s2w_put(&b, &stray, 1); e.skipped += 2;
    s2w_filler(&b, 9, 0x5063, 50); e.records++;
    check_feeds(&b, &e, "junk", 1, 1);
    s2w_free(&b); res_free(&e.r);
    finish();
}

static void test_tick_wrap(void) {
    s2w_buf b; exp_t e = { { 0 }, 0, 0, 0, 0 };
    begin("tick wrap");
    s2w_init(&b);
    for (int i = 0; i < 12; i++) {
        unsigned tick = (65530u + (unsigned)i) & 0xffff;
        int q[4] = { -30 - i, -40 - i, -50 - i, -60 + i };
        s2w_level_6085(&b, tick, q); e.records++;
        exp_level(&e, tick, q[0], q[1], q[2], q[3]);
    }
    check_feeds(&b, &e, "wrap", 1, 1);
    EXPECT(e.r.v[5].tick == 65535 && e.r.v[6].tick == 0);
    s2w_free(&b); res_free(&e.r);
    finish();
}

static void test_mixed_every_cut(void) {
    begin("mixed stream, cut at every byte, feeds of 1 byte to 64 KB");
    for (unsigned seed = 1; seed <= 4; seed++) {
        s2w_buf b; exp_t e = { { 0 }, 0, 0, 0, 0 };
        s2w_init(&b);
        gen(&b, &e, seed, seed == 4 ? 200 : 25, seed == 2 ? 65520 : 100, 1, 1);
        check_feeds(&b, &e, "mixed", 1, 1);
        s2w_free(&b); res_free(&e.r);
    }
    {
        s2w_buf b; exp_t e = { { 0 }, 0, 0, 0, 0 };
        s2w_init(&b);
        gen(&b, &e, 9, 30, 10, 0, 0);
        check_feeds(&b, &e, "clean", 1, 1);
        s2w_free(&b); res_free(&e.r);
    }
    finish();
}

static void test_large(void) {
    begin("large stream, 64 KB feeds and one feed");
    {
        s2w_buf b; exp_t e = { { 0 }, 0, 0, 0, 0 };
        s2w_init(&b);
        gen(&b, &e, 77, 30000, 65000, 1, 1);
        EXPECT(b.n > 3000000);
        check_feeds(&b, &e, "large", 0, 0);
        s2w_free(&b); res_free(&e.r);
    }
    {
        s2w_buf b; exp_t e = { { 0 }, 0, 0, 0, 0 };
        s2w_init(&b);
        gen(&b, &e, 78, 2000, 5, 1, 1);
        check_feeds(&b, &e, "mid", 0, 1);
        s2w_free(&b); res_free(&e.r);
    }
    finish();
}

static void test_overflow_end(void) {
    s2w_buf b; fh_s2w p; fh_s2w_level o[3], one[1];
    int ch;
    begin("out[] too small drops and counts; end drops a cut record");
    s2w_init(&b); fh_s2w_init(&p);
    for (unsigned t = 1; t <= 10; t++) { int q[4] = { -(int)t, -2, -3, -4 }; s2w_level_6085(&b, t, q); }
    s2w_cut(&b, 11, 0x5063, 50, 9);
    EXPECT(fh_s2w_feed(&p, b.d, (int)b.n, o, 3, &ch) == 3);
    EXPECT(o[0].tick == 1 && o[2].tick == 3);
    EXPECT(p.overflow == 6 && p.have == 9 && p.skipped == 0);
    EXPECT(fh_s2w_end(&p, one, 1) == 1 && one[0].tick == 10);
    EXPECT(p.skipped == 9 && p.have == 0 && p.overflow == 6);
    EXPECT(fh_s2w_end(&p, one, 1) == 0);
    EXPECT(fh_s2w_feed(&p, b.d, 0, o, 3, &ch) == 0 && ch == 0);
    s2w_free(&b);
    finish();
}

int main(void) {
    test_single();
    test_next_tick_releases();
    test_priority();
    test_lanes();
    test_channel();
    test_other_and_junk();
    test_tick_wrap();
    test_mixed_every_cut();
    test_large();
    test_overflow_end();
    printf(fails ? "FAIL fh_s2w_test: %d\n" : "PASS fh_s2w_test\n", fails);
    return fails != 0;
}
