// SPDX-License-Identifier: AGPL-3.0-or-later
#include <string.h>
#include "fh_s2w.h"

#define HDR 24
#define LANES 4

typedef struct { fh_s2w_level *out; int max, n; } sink;

static unsigned rd16(const uint8_t *b) { return (unsigned)b[0] | (unsigned)b[1] << 8; }
static int32_t rd32(const uint8_t *b) {
    return (int32_t)((uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24);
}

static void emit(fh_s2w *p, sink *s) {
    if (!p->pend_valid) return;
    p->pend_valid = 0;
    if (s->n < s->max) s->out[s->n++] = p->pend;
    else p->overflow++;
}

static void level(fh_s2w *p, sink *s, unsigned tick, int prio, const int32_t v[LANES]) {
    fh_s2w_level l = { (uint16_t)tick, { 0 }, 0 };
    for (int i = 0; i < LANES; i++) {
        if (v[i] < -127 || v[i] > 0) { p->bad++; return; }
        l.dbm[i] = (int8_t)v[i];
    }
    if (p->pend_valid && p->pend.tick == l.tick) {
        if (prio < p->pend_prio) return;
    } else {
        emit(p, s);
    }
    p->pend = l; p->pend_prio = (uint8_t)prio; p->pend_valid = 1;
}

static void channel(fh_s2w *p, unsigned tick, unsigned nf, int *changed) {
    int mhz = (int)nf + FH_S2W_MHZ_BASE;
    if (mhz != p->mhz) { p->mhz = mhz; p->mhz_tick = (uint16_t)tick; *changed = 1; }
}

static void record(fh_s2w *p, sink *s, const uint8_t *r, int len, int *changed) {
    unsigned tick = rd16(r + 4), msg = rd16(r + 16), plen = rd16(r + 18);
    int have = len - HDR;
    const uint8_t *q = r + HDR;
    int32_t v[LANES];
    p->records++;
    if ((int)plen < have) have = (int)plen;
    switch (msg) {
    case FH_S2W_MSG_LVL_6085:
        if (have < 10 + 4 * LANES) break;
        for (int i = 0; i < LANES; i++) v[i] = rd32(q + 10 + 4 * i);
        level(p, s, tick, 3, v);
        break;
    case FH_S2W_MSG_LVL_6231:
        if (have < 4 + 4 * LANES) break;
        for (int i = 0; i < LANES; i++) v[i] = rd32(q + 4 + 4 * i);
        level(p, s, tick, 2, v);
        break;
    case FH_S2W_MSG_LVL_1020:
        if (have < 6 + 2 * LANES) break;
        for (int i = 0; i < LANES; i++) v[i] = (int16_t)rd16(q + 6 + 2 * i) - 96;
        level(p, s, tick, 1, v);
        break;
    case FH_S2W_MSG_CHAN_6041:
        if (have >= 16) channel(p, tick, rd16(q + 14), changed);
        break;
    case FH_S2W_MSG_CHAN_6044:
        if (have >= 20) channel(p, tick, rd16(q + 18), changed);
        break;
    default:
        break;
    }
}

/* Parses whole records from b; returns the offset where an incomplete candidate starts (len when none). */
static int scan(fh_s2w *p, sink *s, const uint8_t *b, int len, int *changed) {
    int i = 0;
    while (i < len) {
        const uint8_t *m = memchr(b + i, FH_S2W_MAGIC0, (size_t)(len - i));
        int rem, ln;
        if (!m) { p->skipped += (uint64_t)(len - i); return len; }
        p->skipped += (uint64_t)(m - (b + i));
        i = (int)(m - b);
        rem = len - i;
        if (rem < 2) break;
        if (b[i + 1] != FH_S2W_MAGIC1) { p->skipped++; i++; continue; }
        if (rem < 4) break;
        ln = (int)rd16(b + i + 2);
        if (ln < FH_S2W_LEN_MIN || ln > FH_S2W_LEN_MAX) { p->skipped++; i++; continue; }
        if (ln > rem) break;
        record(p, s, b + i, ln, changed);
        i += ln;
    }
    return i;
}

void fh_s2w_init(fh_s2w *p) { memset(p, 0, sizeof *p); }

int fh_s2w_feed(fh_s2w *p, const uint8_t *data, int n, fh_s2w_level *out, int max, int *chan_changed) {
    sink s = { out, max, 0 };
    int changed = 0;
    if (n > 0) p->bytes += (uint64_t)n;
    while (n > 0) {
        if (p->have > 0) {
            int target = p->have < 4 ? 4 : (int)rd16(p->buf + 2);
            int take = target - p->have;
            int used;
            if (target < FH_S2W_LEN_MIN || target > FH_S2W_LEN_MAX) take = 1;
            if (take > n) take = n;
            memcpy(p->buf + p->have, data, (size_t)take);
            p->have += take; data += take; n -= take;
            used = scan(p, &s, p->buf, p->have, &changed);
            p->have -= used;
            if (p->have > 0) memmove(p->buf, p->buf + used, (size_t)p->have);
        } else {
            int used = scan(p, &s, data, n, &changed);
            p->have = n - used;
            memcpy(p->buf, data + used, (size_t)p->have);
            n = 0;
        }
    }
    if (chan_changed) *chan_changed = changed;
    return s.n;
}

int fh_s2w_end(fh_s2w *p, fh_s2w_level *out, int max) {
    sink s = { out, max, 0 };
    emit(p, &s);
    p->skipped += (uint64_t)p->have;
    p->have = 0;
    return s.n;
}
