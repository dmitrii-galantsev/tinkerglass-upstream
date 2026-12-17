// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_meter.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const uint8_t MAGIC[4] = { 'A', 'N', 'L', '1' };

void fh_meter_init(fh_meter *m, const char *path) {
    memset(m, 0, sizeof *m);
    m->fd = -1;
    if (path) snprintf(m->path, sizeof m->path, "%s", path);
}

int fh_meter_is_open(const fh_meter *m) { return m && m->fd >= 0; }

int fh_meter_open(fh_meter *m) {
    if (!m || !m->path[0]) return -1;
    if (m->fd >= 0) return 0;
    m->fd = open(m->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (m->fd < 0) return -1;
    m->have = 0;
    return 0;
}

void fh_meter_close(fh_meter *m) {
    if (!m) return;
    if (m->fd >= 0) close(m->fd);
    m->fd = -1;
    m->have = 0;
}

static void take_bytes(fh_meter *m, int n) {
    if (n <= 0) return;
    if (n >= m->have) { m->have = 0; return; }
    memmove(m->buf, m->buf + n, (size_t)(m->have - n));
    m->have -= n;
}

int fh_meter_read(fh_meter *m, fh_meter_rec *out, int max) {
    if (!m || !out || max <= 0) return 0;
    if (m->fd < 0 && fh_meter_open(m) < 0) return 0;
    int n = 0;
    for (int tries = 0; tries < 8 && n < max; tries++) {
        if (m->have >= (int)sizeof m->buf) {
            m->skipped += (uint64_t)m->have;
            m->have = 0;
        }
        const int space = (int)sizeof m->buf - m->have;
        if (space <= 0) break;
        ssize_t r;
        do r = read(m->fd, m->buf + m->have, (size_t)space);
        while (r < 0 && errno == EINTR);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            fh_meter_close(m);
            break;
        }
        if (r == 0) break;                  /* no writer yet, or it let go */
        m->have += (int)r;
        for (;;) {
            if (m->have >= 4) {
                if (memcmp(m->buf, MAGIC, 4)) {
                    int i = 1;
                    for (; i + 4 <= m->have; i++) if (!memcmp(m->buf + i, MAGIC, 4)) break;
                    if (i + 4 <= m->have) { m->skipped += (uint64_t)i; take_bytes(m, i); continue; }
                    const int old = m->have;
                    const int keep = (old >= 3 && !memcmp(m->buf + old - 3, MAGIC, 3)) ? 3 : 0;
                    m->skipped += (uint64_t)(old - keep);
                    if (keep) memmove(m->buf, m->buf + old - keep, (size_t)keep);
                    m->have = keep;
                    break;
                }
                if (m->have < FH_METER_REC_SIZE) break;
                fh_meter_rec rec;
                memcpy(&rec, m->buf, sizeof rec);
                if (rec.version != FH_METER_VERSION) {
                    m->bad++;
                    m->skipped++;
                    take_bytes(m, 1);
                    continue;
                }
                take_bytes(m, FH_METER_REC_SIZE);
                if (n < max) out[n++] = rec;
                m->records++;
                m->last_seq = rec.seq;
                if (n >= max) break;
            } else if (m->have > 0 && m->buf[0] != MAGIC[0]) {
                m->skipped++;
                take_bytes(m, 1);
            } else break;
        }
    }
    return n;
}

int fh_meter_dbm(uint32_t p, int gain) {
    if (!p) return FH_S2W_NOT_LISTENING;
    const double ref = 2047.0 * 2047.0;
    double db = 10.0 * log10((double)p / ref) - (double)gain - (double)FH_METER_K_DB;
    long v = lround(db);
    if (v < -126) v = -126;
    if (v > 0) v = 0;
    return (int)v;
}

fh_s2w_level fh_meter_level(const fh_meter_rec *r) {
    fh_s2w_level l = { (uint16_t)((r->t_mono_us / 1000u) & 0xffffu), { 0, 0, 0, 0 }, (uint16_t)((r->flags & FH_METER_FLAG_HB) ? FH_METER_HB_OF(r->flags) : 0u) };
    for (int a = 0; a < 4; a++) l.dbm[a] = (int8_t)fh_meter_dbm(r->p[a], r->gain);
    return l;
}
