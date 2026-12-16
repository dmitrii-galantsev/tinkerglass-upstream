// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * spectrum.h — Frequency-sorted tunable 5.8 GHz channel table and seqlocked
 * live sweep snapshot shared between `analog_view scan ... live` (writer) and
 * `channels` Search tab's live spectrum mode (reader).
 *
 * Stored under $TG_RUN_ROOT/analog/spectrum.live (fixed-size mmap, no flash
 * rewrites during continuous sweeps).
 */
#ifndef ANALOG_SPECTRUM_H
#define ANALOG_SPECTRUM_H

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg_contract.h"

#define SPEC_MAGIC      0x43455053u /* "SPEC" */
#define SPEC_VERSION    3u
#define SPEC_REL        "analog/spectrum.live"

#define SPEC_MAX        64          /* 39 unique common (A B E F R), 63 unique all tunable */
#define SPEC_BANDS      11
#define SPEC_RADIO_MIN  5472        /* Sparrow2 tunable range (matches view/scan.c) */
#define SPEC_RADIO_MAX  5967
#define SPEC_DBM_NONE   (-127)

static const char SPEC_BANDS_LETTER[SPEC_BANDS + 1] = "ABEFRLDUOHX";
static const unsigned short SPEC_BAND_MHZ[SPEC_BANDS][8] = {
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 }, /* A */
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 }, /* B */
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 }, /* E */
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 }, /* F */
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 }, /* R */
    { 5333, 5373, 5413, 5453, 5493, 5533, 5573, 5613 }, /* L */
    { 5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621 }, /* D */
    { 5325, 5348, 5371, 5394, 5417, 5440, 5463, 5486 }, /* U */
    { 5474, 5492, 5510, 5528, 5546, 5564, 5582, 5600 }, /* O */
    { 5653, 5703, 5753, 5803, 5853, 5903, 5953, 6003 }, /* H */
    { 4990, 5020, 5050, 5080, 5110, 5140, 5170, 5200 }, /* X */
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t seq;               /* odd while writing, even when stable */
    uint32_t sweeps;            /* completed full sweeps */
    uint64_t req_id;            /* request token binding snapshot to active Search session */
    int64_t  ts_ms;             /* CLOCK_MONOTONIC ms of last update */
    int32_t  common;            /* 1 = common bands (A B E F R), 0 = all tunable */
    int32_t  count;             /* number of frequency-sorted slots in [0..SPEC_MAX] */
    int32_t  cursor;            /* slot index currently being measured, or -1 */
    uint16_t freq[SPEC_MAX];    /* strictly ascending frequency in MHz */
    uint8_t  band[SPEC_MAX];    /* band index 0..10 in SPEC_BANDS_LETTER */
    uint8_t  ch[SPEC_MAX];      /* 0-based channel index 0..7 */
    int16_t  dbm[SPEC_MAX];     /* latest est_dbm, or SPEC_DBM_NONE */
    int16_t  peak[SPEC_MAX];    /* peak-hold est_dbm, or SPEC_DBM_NONE */
    uint8_t  valid[SPEC_MAX];   /* 1 once measured at least once */
    uint8_t  hit[SPEC_MAX];     /* optional video-hit marker from last scan */
} analog_spec_t;

/* Populate a strictly frequency-sorted table of unique tunable channels
 * (5472..5967 MHz, skipping untunable L1-L4 / D1-D3 / U1-U7 / H8 / X).
 * On shared frequencies (e.g. R7 == F8 == 5880 MHz), Raceband / common bands win. */
static inline void spec_build_table(analog_spec_t *s, int common)
{
    static const int ORDER[SPEC_BANDS] = { 4, 3, 2, 1, 0, 5, 6, 7, 8, 9, 10 };
    memset(s, 0, sizeof *s);
    s->magic = SPEC_MAGIC;
    s->version = SPEC_VERSION;
    s->common = common ? 1 : 0;
    s->cursor = -1;

    int n = 0;
    for (int oi = 0; oi < SPEC_BANDS; oi++) {
        const int b = ORDER[oi];
        if (common && b > 4) continue;
        for (int c = 0; c < 8; c++) {
            const uint16_t f = SPEC_BAND_MHZ[b][c];
            if (f < SPEC_RADIO_MIN || f > SPEC_RADIO_MAX) continue;
            int dup = 0;
            for (int i = 0; i < n; i++) {
                if (s->freq[i] == f) { dup = 1; break; }
            }
            if (dup || n >= SPEC_MAX) continue;
            /* insertion sort ascending by frequency */
            int at = n;
            while (at > 0 && s->freq[at - 1] > f) {
                s->freq[at] = s->freq[at - 1];
                s->band[at] = s->band[at - 1];
                s->ch[at] = s->ch[at - 1];
                at--;
            }
            s->freq[at] = f;
            s->band[at] = (uint8_t)b;
            s->ch[at] = (uint8_t)c;
            n++;
        }
    }
    s->count = n;
    for (int i = 0; i < SPEC_MAX; i++) {
        s->dbm[i] = SPEC_DBM_NONE;
        s->peak[i] = SPEC_DBM_NONE;
    }
}

/* Index [0..count-1] of the cleanest (lowest RF level) measured channel, or -1. */
static inline int spec_cleanest(const analog_spec_t *s)
{
    int best = -1;
    for (int i = 0; i < s->count && i < SPEC_MAX; i++) {
        if (!s->valid[i]) continue;
        if (best < 0 || s->dbm[i] < s->dbm[best] ||
            (s->dbm[i] == s->dbm[best] && s->peak[i] < s->peak[best])) {
            best = i;
        }
    }
    return best;
}

/* Find slot matching (band, ch), falling back to exact or nearest frequency. */
static inline int spec_find_slot(const analog_spec_t *s, int band, int ch, int freq)
{
    for (int i = 0; i < s->count && i < SPEC_MAX; i++)
        if (s->band[i] == band && s->ch[i] == ch) return i;
    int best = -1, best_d = 10000;
    for (int i = 0; i < s->count && i < SPEC_MAX; i++) {
        int d = abs((int)s->freq[i] - freq);
        if (d < best_d) { best_d = d; best = i; }
    }
    return best >= 0 ? best : 0;
}

static inline void analog_spec_path(char *out, size_t n)
{
    const char *root = getenv("TG_RUN_ROOT");
    snprintf(out, n, "%s/%s", root && *root ? root : TG_PATH_RUN, SPEC_REL);
}

typedef struct {
    analog_spec_t *map;
    char path[256];
} analog_spec_writer_t;

static inline void analog_spec_write(analog_spec_writer_t *w, const analog_spec_t *in)
{
    if (!w || !w->map) return;
    analog_spec_t *m = w->map;
    uint32_t seq = __atomic_load_n(&m->seq, __ATOMIC_RELAXED);
    if (seq & 1u) seq++;
    uint32_t odd = seq + 1u;
    if (odd == 0) odd = 1u;
    __atomic_store_n(&m->seq, odd, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    m->magic = SPEC_MAGIC;
    m->version = SPEC_VERSION;
    m->sweeps = in->sweeps;
    m->req_id = in->req_id;
    m->ts_ms = in->ts_ms;
    m->common = in->common;
    m->count = in->count;
    m->cursor = in->cursor;
    memcpy(m->freq, in->freq, sizeof m->freq);
    memcpy(m->band, in->band, sizeof m->band);
    memcpy(m->ch, in->ch, sizeof m->ch);
    memcpy(m->dbm, in->dbm, sizeof m->dbm);
    memcpy(m->peak, in->peak, sizeof m->peak);
    memcpy(m->valid, in->valid, sizeof m->valid);
    memcpy(m->hit, in->hit, sizeof m->hit);

    uint32_t next = odd + 1u;
    if (next == 0) next = 2u;
    __atomic_store_n(&m->seq, next, __ATOMIC_RELEASE);
}

static inline int analog_spec_writer_open(analog_spec_writer_t *w, const char *path, int common, uint64_t req_id)
{
    memset(w, 0, sizeof *w);
    if (path && *path) snprintf(w->path, sizeof w->path, "%s", path);
    else analog_spec_path(w->path, sizeof w->path);
    char dir[256];
    snprintf(dir, sizeof dir, "%s", w->path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; mkdir(dir, 0755); }

    int fd = open(w->path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    if (posix_fallocate(fd, 0, (off_t)sizeof(analog_spec_t)) != 0) {
        if (ftruncate(fd, (off_t)sizeof(analog_spec_t)) < 0) { close(fd); return -1; }
    }
    analog_spec_t *m = mmap(NULL, sizeof(analog_spec_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return -1;
    /* Preserve any existing m->seq across reopens and publish initial table through the seqlock. */
    w->map = m;
    analog_spec_t init;
    spec_build_table(&init, common);
    init.req_id = req_id;
    analog_spec_write(w, &init);
    return 0;
}

static inline void analog_spec_writer_close(analog_spec_writer_t *w)
{
    if (!w || !w->map) return;
    munmap(w->map, sizeof(analog_spec_t));
    w->map = NULL;
}

typedef struct {
    const analog_spec_t *map;
    ino_t ino;
    char path[256];
} analog_spec_reader_t;

static inline void analog_spec_reader_init(analog_spec_reader_t *r, const char *path)
{
    memset(r, 0, sizeof *r);
    if (path && *path) snprintf(r->path, sizeof r->path, "%s", path);
    else analog_spec_path(r->path, sizeof r->path);
}

static inline void analog_spec_reader_close(analog_spec_reader_t *r)
{
    if (r && r->map) {
        munmap((void *)r->map, sizeof(analog_spec_t));
        r->map = NULL;
        r->ino = 0;
    }
}

static inline int analog_spec_read(analog_spec_reader_t *r, analog_spec_t *out)
{
    if (!r || !out) return 0;
    struct stat st;
    if (stat(r->path, &st) < 0 || (size_t)st.st_size < sizeof(analog_spec_t)) {
        analog_spec_reader_close(r);
        return 0;
    }
    if (!r->map || st.st_ino != r->ino) {
        analog_spec_reader_close(r);
        int fd = open(r->path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return 0;
        const analog_spec_t *m = mmap(NULL, sizeof(analog_spec_t), PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (m == MAP_FAILED) return 0;
        r->map = m;
        r->ino = st.st_ino;
    }
    const analog_spec_t *m = r->map;
    for (int tries = 0; tries < 4; tries++) {
        uint32_t s1 = __atomic_load_n(&m->seq, __ATOMIC_ACQUIRE);
        if (!s1 || (s1 & 1u)) continue;
        analog_spec_t snap = *m;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&m->seq, __ATOMIC_RELAXED);
        if (s1 != s2) continue;
        if (snap.magic != SPEC_MAGIC || snap.version != SPEC_VERSION) return 0;
        if (snap.count < 0 || snap.count > SPEC_MAX) return 0;
        *out = snap;
        return 1;
    }
    return 0;
}

#endif /* ANALOG_SPECTRUM_H */
