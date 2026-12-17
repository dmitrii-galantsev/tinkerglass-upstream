// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include "tg_contract.h"
#include "tg_foxhunt_contract.h"
#include "fh_log.h"

/* Tests reach these through an extern declaration; zero keeps the default. A "MB" is mb_bytes, so a cap can be a few KB. */
struct {
    long mb_bytes, chunk_bytes, queue_bytes;
    int fsync_ms, meta_ms, statvfs_ms;
    _Atomic long free_mb_override;       /* -1: ask statvfs */
    _Atomic int hold;                    /* 1: the writer does not drain */
} fh_log_tune = { 0, 0, 0, 0, 0, 0, -1, 0 };

#define QUEUE_DEFAULT (4 << 20)
#define OBUF_SIZE (256 << 10)
#define RAW_PIECE (64 << 10)
#define ENT_HEAD 5
#define MARKS_MAX 1024
#define TEXT_KEEP 4096
#define DROP_RAW 0
#define DROP_BAD 19                     /* a rejected call or a failed write */

#define DEF_SESSION_MB TG_LIMIT_FOXHUNT_SESSION_MAX_MB
#define DEF_RAW_MB TG_LIMIT_FOXHUNT_RAW_MAX_MB
#define DEF_FREE_MB TG_LIMIT_FOXHUNT_MIN_FREE_MB

static const char *const TYPE_NAME[FH_REC_TYPES] = {
    "", "HDR", "LVL", "CHAN", "IMU", "BLK", "EST", "POST", "RING", "HUD", "KEY", "MARK", "SYNC", "CFG", "CAL", "SRC",
    "SVC", "STAT", "TXT", "PH"
};

typedef struct { uint16_t number; uint8_t kind; uint64_t t_us; uint64_t wall_ns; } mark_t;

struct fh_log {
    char dir[PATH_MAX], sdir[PATH_MAX + 40], session[32], build[40], fw[24];
    int64_t cap_sess, cap_raw, mb_bytes, chunk_bytes;
    int min_free_mb, raw_on, fsync_ms, meta_ms, statvfs_ms;
    uint64_t start_realtime_ns;

    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t cv, idle_cv;
    uint8_t *q;
    size_t qcap, qhead, qused;
    int stop, flush_req, busy;

    _Atomic uint32_t drops[FH_REC_DROP_N], phase_drops;
    _Atomic int level;
    _Atomic uint64_t bytes;

    uint8_t *dbuf, *obuf;
    size_t olen;
    int fd, raw_fd, chunk, raw_chunk, err_level, hdr_len;
    int64_t fhl_off, raw_off, raw_bytes, total;
    uint32_t counts[FH_REC_DROP_N], werr;
    long free_mb;
    int last_mhz;
    mark_t marks[MARKS_MAX];
    int nmarks, marks_lost;
    char cfg[TEXT_KEEP + 1], cal[TEXT_KEEP + 1];
    int cfg_len, cal_len;
    uint16_t st_q_lvl, st_q_imu;
    uint32_t st_s2w;
    uint16_t st_est;
    int have_stat;
    int64_t t_fsync, t_meta, t_statvfs;
};

static uint64_t clock_ns(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static uint64_t mono_us(void) { return clock_ns(CLOCK_MONOTONIC) / 1000; }
static int64_t mono_ms(void) { return (int64_t)(clock_ns(CLOCK_MONOTONIC) / 1000000); }

static void utc_string(uint64_t realtime_ns, char *out, size_t n) {
    time_t s = (time_t)(realtime_ns / 1000000000ull);
    struct tm tm;
    gmtime_r(&s, &tm);
    strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static int level_allows(int level, int type) {
    if (level >= 3) return type == FH_REC_LVL || type == FH_REC_IMU || type == FH_REC_SYNC || type == FH_REC_MARK;
    if (level >= 2) return type != FH_REC_POST && type != FH_REC_HUD;
    return 1;
}

static int mkdirs(const char *path) {
    char t[PATH_MAX];
    struct stat st;
    if (strlen(path) >= sizeof t) return -1;
    strcpy(t, path);
    for (char *c = t + 1; *c; c++) {
        if (*c != '/') continue;
        *c = 0;
        if (mkdir(t, 0755) < 0 && errno != EEXIST) return -1;
        *c = '/';
    }
    if (mkdir(t, 0755) < 0 && errno != EEXIST) return -1;
    return stat(t, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}

static int is_session_name(const char *n) {
    if (strlen(n) != 20) return 0;
    for (int i = 0; i < 20; i++) {
        if (i == 8 || i == 15) { if (n[i] != '-') return 0; }
        else if (i < 15) { if (n[i] < '0' || n[i] > '9') return 0; }
        else if (!((n[i] >= '0' && n[i] <= '9') || (n[i] >= 'a' && n[i] <= 'f'))) return 0;
    }
    return 1;
}

static int is_ours(const char *n) {
    int k;
    char tail;
    if (sscanf(n, "fh-%d.fh%c", &k, &tail) == 2 && tail == 'l') return 1;
    if (sscanf(n, "raw-%d.bi%c", &k, &tail) == 2 && tail == 'n') return 1;
    return !strcmp(n, "meta.txt") || !strcmp(n, "meta.txt.tmp");
}

static int64_t dir_bytes(const char *path) {
    DIR *d = opendir(path);
    if (!d) return 0;
    int64_t sum = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        char p[PATH_MAX + 300];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", path, e->d_name);
        if (lstat(p, &st) == 0 && S_ISREG(st.st_mode)) sum += st.st_size;
    }
    closedir(d);
    return sum;
}

static int cmp_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

/* Deletes the oldest sessions without a keep file until the others fit in `room` bytes; returns what is left.
 * Only the recorder's own files are removed, and a directory that holds anything else stays. */
static int64_t prune(const char *dir, int64_t room) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    char (*names)[24] = NULL;
    int n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!is_session_name(e->d_name)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 32;
            char (*nn)[24] = realloc(names, (size_t)cap * sizeof *names);
            if (!nn) break;
            names = nn;
        }
        strcpy(names[n++], e->d_name);
    }
    closedir(d);
    if (n) qsort(names, (size_t)n, sizeof *names, cmp_name);
    int64_t total = 0, size[n ? n : 1];
    for (int i = 0; i < n; i++) {
        char p[PATH_MAX + 40];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        size[i] = lstat(p, &st) == 0 && S_ISDIR(st.st_mode) ? dir_bytes(p) : 0;
        total += size[i];
    }
    for (int i = 0; i < n && total > room; i++) {
        char p[PATH_MAX + 80];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        if (lstat(p, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        char kp[PATH_MAX + 100];
        snprintf(kp, sizeof kp, "%s/keep", p);
        if (access(kp, F_OK) == 0) continue;
        DIR *sd = opendir(p);
        if (!sd) continue;
        while ((e = readdir(sd))) {
            if (!is_ours(e->d_name)) continue;
            char f[PATH_MAX + 400];
            if (snprintf(f, sizeof f, "%s/%s", p, e->d_name) < (int)sizeof f) unlink(f);
        }
        closedir(sd);
        if (rmdir(p) == 0) total -= size[i];
    }
    free(names);
    return total;
}

static int wr_all(int fd, const uint8_t *p, size_t n) {
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, p + done, n - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        done += (size_t)w;
    }
    return 0;
}

static size_t encode(uint8_t *out, int type, uint64_t t_us, const void *payload, int len) {
    out[0] = FH_REC_MAGIC0;
    out[1] = FH_REC_MAGIC1;
    out[2] = (uint8_t)type;
    out[3] = 0;
    out[4] = (uint8_t)len;
    out[5] = (uint8_t)(len >> 8);
    for (int i = 0; i < 8; i++) out[6 + i] = (uint8_t)(t_us >> (8 * i));
    if (len > 0) memcpy(out + FH_REC_HEAD, payload, (size_t)len);
    uint16_t crc = fh_crc16(out, (size_t)(FH_REC_HEAD + len), 0xffff);
    out[FH_REC_HEAD + len] = (uint8_t)crc;
    out[FH_REC_HEAD + len + 1] = (uint8_t)(crc >> 8);
    return (size_t)(FH_REC_HEAD + len + FH_REC_TAIL);
}

static void drop(fh_log *l, int idx) { atomic_fetch_add_explicit(&l->drops[idx], 1, memory_order_relaxed); }
static void drop_record(fh_log *l, int type) {
    if (type == FH_REC_PH) atomic_fetch_add_explicit(&l->phase_drops, 1, memory_order_relaxed);
    else drop(l, type);
}

/* Producer side. The queue gives the cheap records up first: raw and the cheapest types at half full, BLK at three
 * quarters, everything else only when it cannot fit. */
static int enqueue(fh_log *l, int kind, int type, const uint8_t *data, size_t n) {
    size_t need = n + ENT_HEAD;
    pthread_mutex_lock(&l->mu);
    size_t limit = l->qcap;
    if (kind == 1 || type == FH_REC_HUD || type == FH_REC_POST) limit = l->qcap / 2;
    else if (type == FH_REC_BLK) limit = l->qcap / 4 * 3;
    if (l->qused + need > limit) {
        pthread_mutex_unlock(&l->mu);
        return 0;
    }
    uint8_t head[ENT_HEAD] = { (uint8_t)kind, (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)(n >> 16), (uint8_t)(n >> 24) };
    size_t pos = (l->qhead + l->qused) % l->qcap;
    const uint8_t *parts[2] = { head, data };
    size_t lens[2] = { ENT_HEAD, n };
    for (int i = 0; i < 2; i++) {
        size_t first = l->qcap - pos < lens[i] ? l->qcap - pos : lens[i];
        memcpy(l->q + pos, parts[i], first);
        if (first < lens[i]) memcpy(l->q, parts[i] + first, lens[i] - first);
        pos = (pos + lens[i]) % l->qcap;
    }
    l->qused += need;
    if (l->qused > l->qcap / 8) pthread_cond_signal(&l->cv);
    pthread_mutex_unlock(&l->mu);
    return 1;
}

static void put_common(fh_log *l, int type, uint64_t t_us, const void *payload, int len) {
    if (!l) return;
    if (type < 1 || type >= FH_REC_TYPES || len < 0 || len > FH_REC_PAYLOAD_MAX || (len > 0 && !payload)) {
        drop(l, DROP_BAD);
        return;
    }
    if (!level_allows(atomic_load_explicit(&l->level, memory_order_relaxed), type)) {
        drop_record(l, type);
        return;
    }
    uint8_t rec[FH_REC_HEAD + FH_REC_PAYLOAD_MAX + FH_REC_TAIL];
    size_t n = encode(rec, type, t_us, payload, len);
    if (!enqueue(l, 0, type, rec, n)) drop_record(l, type);
}

void fh_log_put(fh_log *l, int type, const void *payload, int len) { put_common(l, type, mono_us(), payload, len); }
void fh_log_put_at(fh_log *l, int type, uint64_t t_mono_us, const void *payload, int len) {
    put_common(l, type, t_mono_us, payload, len);
}

void fh_log_raw(fh_log *l, const void *bytes, int len) {
    if (!l || !l->raw_on || len <= 0 || !bytes) return;
    if (atomic_load_explicit(&l->level, memory_order_relaxed) >= 1) {
        drop(l, DROP_RAW);
        return;
    }
    const uint8_t *p = bytes;
    while (len > 0) {
        int n = len < RAW_PIECE ? len : RAW_PIECE;
        if (!enqueue(l, 1, 0, p, (size_t)n)) {
            drop(l, DROP_RAW);
            return;
        }
        p += n;
        len -= n;
    }
}

void fh_log_flush(fh_log *l) {
    if (!l) return;
    pthread_mutex_lock(&l->mu);
    l->flush_req = 1;
    pthread_cond_signal(&l->cv);
    pthread_mutex_unlock(&l->mu);
}

/* Test helper: returns once everything queued so far has been handed to the files. */
void fh_log_wait_idle(fh_log *l);
void fh_log_wait_idle(fh_log *l) {
    if (!l) return;
    pthread_mutex_lock(&l->mu);
    pthread_cond_signal(&l->cv);
    while ((l->qused > 0 || l->busy) && !l->stop) pthread_cond_wait(&l->idle_cv, &l->mu);
    pthread_mutex_unlock(&l->mu);
}

void fh_log_stats(const fh_log *l, uint64_t *bytes, uint32_t drops[FH_REC_DROP_N], int *level) {
    if (!l) {
        if (bytes) *bytes = 0;
        if (drops) memset(drops, 0, FH_REC_DROP_N * sizeof *drops);
        if (level) *level = 0;
        return;
    }
    if (bytes) *bytes = atomic_load(&l->bytes);
    if (drops) for (int i = 0; i < FH_REC_DROP_N; i++) drops[i] = atomic_load(&l->drops[i]);
    if (level) *level = atomic_load(&l->level);
}

const char *fh_log_session_dir(const fh_log *l) { return l ? l->sdir : NULL; }

/* Writer side from here on. */

static void cstr(char *dst, size_t n, const char *src) {
    size_t k = strlen(src);
    if (k > n - 1) k = n - 1;
    memcpy(dst, src, k);
    dst[k] = 0;
}

static void obuf_flush(fh_log *l) {
    if (!l->olen) return;
    if (l->fd < 0 || wr_all(l->fd, l->obuf, l->olen) < 0) {
        l->err_level = 3;
        l->werr++;
        drop(l, DROP_BAD);
        l->total -= (int64_t)l->olen < l->total ? (int64_t)l->olen : l->total;
        atomic_store(&l->bytes, l->total);
    } else {
        l->err_level = 0;
    }
    l->olen = 0;
}

static void sync_dir(const char *p) {
    int fd = open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
}

static int open_chunk(fh_log *l, const char *fmt, int idx, int *fd_out) {
    char p[PATH_MAX + 80];
    snprintf(p, sizeof p, "%s/", l->sdir);
    snprintf(p + strlen(p), sizeof p - strlen(p), fmt, idx);
    int fd = open(p, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    sync_dir(l->sdir);
    *fd_out = fd;
    return 0;
}

static void put_buf(fh_log *l, const uint8_t *rec, size_t n) {
    if (l->olen + n > OBUF_SIZE) obuf_flush(l);
    memcpy(l->obuf + l->olen, rec, n);
    l->olen += n;
    l->fhl_off += n;
    l->total += n;
    atomic_store(&l->bytes, l->total);
}

static void write_hdr(fh_log *l) {
    fh_rec_hdr h;
    memset(&h, 0, sizeof h);
    h.fmt = FH_REC_FMT;
    h.chunk = (uint16_t)l->chunk;
    cstr(h.session, sizeof h.session, l->session);
    h.realtime_ns = clock_ns(CLOCK_REALTIME);
    h.mono_ns = clock_ns(CLOCK_MONOTONIC);
    h.boot_ns = clock_ns(CLOCK_BOOTTIME);
    cstr(h.build, sizeof h.build, l->build);
    cstr(h.mod, sizeof h.mod, "foxhunt");
    cstr(h.fw, sizeof h.fw, l->fw);
    uint8_t rec[FH_REC_HEAD + sizeof h + FH_REC_TAIL];
    size_t n = encode(rec, FH_REC_HDR, h.mono_ns / 1000, &h, (int)sizeof h);
    put_buf(l, rec, n);
    l->counts[FH_REC_HDR]++;
    l->hdr_len = (int)n;
}

static int next_chunk(fh_log *l) {
    obuf_flush(l);
    if (l->fd >= 0) {
        fsync(l->fd);
        close(l->fd);
        l->fd = -1;
    }
    int fd;
    if (open_chunk(l, "fh-%03d.fhl", l->chunk + 1, &fd) < 0) {
        l->err_level = 3;
        return -1;
    }
    l->fd = fd;
    l->chunk++;
    l->fhl_off = 0;
    write_hdr(l);
    return 0;
}

static void keep_text(char *dst, int *len, const uint8_t *p, int n) {
    if (n > TEXT_KEEP) n = TEXT_KEEP;
    memcpy(dst, p, (size_t)n);
    *len = n;
}

static void note_record(fh_log *l, int type, const uint8_t *pay, int len, uint64_t t_us) {
    switch (type) {
    case FH_REC_CHAN:
        if (len >= (int)sizeof(fh_rec_chan)) {
            fh_rec_chan c;
            memcpy(&c, pay, sizeof c);
            l->last_mhz = c.mhz;
        }
        break;
    case FH_REC_MARK:
        if (len >= (int)sizeof(fh_rec_mark)) {
            if (l->nmarks == MARKS_MAX) { l->marks_lost++; break; }
            fh_rec_mark m;
            memcpy(&m, pay, sizeof m);
            uint64_t now_m = mono_us(), now_r = clock_ns(CLOCK_REALTIME);
            uint64_t age = t_us <= now_m ? (now_m - t_us) * 1000 : 0;
            l->marks[l->nmarks++] = (mark_t){ m.number, m.kind, t_us, now_r - age };
        }
        break;
    case FH_REC_CFG: keep_text(l->cfg, &l->cfg_len, pay, len); break;
    case FH_REC_CAL: keep_text(l->cal, &l->cal_len, pay, len); break;
    case FH_REC_STAT:
        if (len >= (int)sizeof(fh_rec_stat)) {
            fh_rec_stat s;
            memcpy(&s, pay, sizeof s);
            l->st_q_lvl = s.q_lvl;
            l->st_q_imu = s.q_imu;
            l->st_s2w = s.s2w_skipped;
            l->st_est = s.est_us_d10;
            l->have_stat = 1;
        }
        break;
    }
}

static void write_rec(fh_log *l, const uint8_t *rec, size_t n) {
    int type = rec[2], len = rec[4] | rec[5] << 8;
    if (type < 1 || type >= FH_REC_TYPES) { drop(l, DROP_BAD); return; }
    if (!level_allows(atomic_load_explicit(&l->level, memory_order_relaxed), type) || l->fd < 0 ||
        (int64_t)(l->total + n) > l->cap_sess) {
        drop_record(l, type);
        return;
    }
    if ((int64_t)(l->fhl_off + n) > l->chunk_bytes && l->fhl_off > l->hdr_len && next_chunk(l) < 0) {
        drop_record(l, type);
        return;
    }
    uint64_t t_us = 0;
    for (int i = 0; i < 8; i++) t_us |= (uint64_t)rec[6 + i] << (8 * i);
    put_buf(l, rec, n);
    l->counts[type]++;
    note_record(l, type, rec + FH_REC_HEAD, len, t_us);
}

static void write_raw(fh_log *l, const uint8_t *p, size_t n) {
    int64_t room = l->cap_raw - (int64_t)l->raw_bytes;
    int64_t room_sess = l->cap_sess / 10 * 8 - (int64_t)l->total;
    if (room_sess < room) room = room_sess;
    if (l->raw_fd < 0 || room <= 0) { drop(l, DROP_RAW); return; }
    size_t take = (int64_t)n > room ? (size_t)room : n;
    if (take < n) drop(l, DROP_RAW);
    while (take > 0) {
        size_t space = (size_t)(l->chunk_bytes - (int64_t)l->raw_off);
        if (space == 0) {
            fsync(l->raw_fd);
            close(l->raw_fd);
            l->raw_fd = -1;
            int fd;
            if (open_chunk(l, "raw-%03d.bin", l->raw_chunk + 1, &fd) < 0) {
                if (l->err_level < 1) l->err_level = 1;
                drop(l, DROP_RAW);
                return;
            }
            l->raw_fd = fd;
            l->raw_chunk++;
            l->raw_off = 0;
            continue;
        }
        size_t w = take < space ? take : space;
        if (wr_all(l->raw_fd, p, w) < 0) {
            if (l->err_level < 1) l->err_level = 1;
            l->werr++;
            drop(l, DROP_BAD);
            return;
        }
        l->raw_off += w;
        l->raw_bytes += w;
        l->total += w;
        atomic_store(&l->bytes, l->total);
        p += w;
        take -= w;
    }
}

static void recompute_level(fh_log *l) {
    int lv = l->err_level;
    if ((int64_t)l->raw_bytes >= l->cap_raw && l->raw_on && lv < 1) lv = 1;
    if (l->total >= l->cap_sess / 10 * 8 && lv < 1) lv = 1;
    if (l->total >= l->cap_sess / 10 * 9 && lv < 2) lv = 2;
    if (l->total >= l->cap_sess / 100 * 95 && lv < 3) lv = 3;
    if (l->free_mb >= 0) {
        if (l->free_mb < l->min_free_mb && lv < 1) lv = 1;
        if (l->free_mb < l->min_free_mb / 2 && lv < 2) lv = 2;
        if (l->free_mb < l->min_free_mb / 4 && lv < 3) lv = 3;
    }
    atomic_store(&l->level, lv);
}

static void refresh_free(fh_log *l) {
    long ov = fh_log_tune.free_mb_override;
    if (ov >= 0) {
        l->free_mb = ov;
    } else {
        struct statvfs sv;
        if (statvfs(l->sdir, &sv) == 0) l->free_mb = (long)((uint64_t)sv.f_bavail * sv.f_frsize / (1 << 20));
    }
    if (l->free_mb >= l->min_free_mb || l->free_mb < 0) {
        if (l->fd < 0) {
            int fd;
            if (open_chunk(l, "fh-%03d.fhl", l->chunk + 1, &fd) == 0) {
                l->fd = fd;
                l->chunk++;
                l->fhl_off = 0;
                write_hdr(l);
                l->err_level = 0;
            }
        }
        if (l->raw_on && l->raw_fd < 0) {
            int fd;
            if (open_chunk(l, "raw-%03d.bin", l->raw_chunk + 1, &fd) == 0) {
                l->raw_fd = fd;
                l->raw_chunk++;
                l->raw_off = 0;
            }
        }
    }
}

static void text_lines(FILE *f, const char *prefix, const char *text, int len, int skip_fit) {
    int i = 0;
    while (i < len) {
        int j = i;
        while (j < len && text[j] != '\n') j++;
        int skip = skip_fit && (!strncmp(text + i, "ant.", 4) || !strncmp(text + i, "mask.", 5) || !strncmp(text + i, "crc=", 4));
        if (j > i && !skip) {
            fputs(prefix, f);
            for (int k = i; k < j; k++) fputc((unsigned char)text[k] < 0x20 ? ' ' : text[k], f);
            fputc('\n', f);
        }
        i = j + 1;
    }
}

static void write_meta(fh_log *l, int closing) {
    char tmp[PATH_MAX + 80], fin[PATH_MAX + 80];
    snprintf(tmp, sizeof tmp, "%s/meta.txt.tmp", l->sdir);
    snprintf(fin, sizeof fin, "%s/meta.txt", l->sdir);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    char ts[40];
    fprintf(f, "session=%s\nfmt=%d\nmod=foxhunt\nbuild=%s\nfw=%s\n", l->session, FH_REC_FMT, l->build, l->fw);
    utc_string(l->start_realtime_ns, ts, sizeof ts);
    fprintf(f, "start_utc=%s\n", ts);
    utc_string(clock_ns(CLOCK_REALTIME), ts, sizeof ts);
    fprintf(f, closing ? "end_utc=%s\nrunning=0\n" : "updated_utc=%s\nrunning=1\n", ts);
    fprintf(f, "chunks=%d\nraw_chunks=%d\nbytes=%llu\nraw_bytes=%llu\nlevel=%d\nfree_mb=%ld\nchannel_mhz=%d\nwrite_errors=%u\n",
            l->chunk + 1, l->raw_on ? l->raw_chunk + 1 : 0, (unsigned long long)l->total,
            (unsigned long long)l->raw_bytes, atomic_load(&l->level), l->free_mb, l->last_mhz, l->werr);
    for (int t = 1; t < FH_REC_TYPES; t++) {
        uint32_t d = atomic_load(t == FH_REC_PH ? &l->phase_drops : &l->drops[t]);
        if (l->counts[t]) fprintf(f, "count.%s=%u\n", TYPE_NAME[t], l->counts[t]);
        if (d) fprintf(f, "drop.%s=%u\n", TYPE_NAME[t], d);
    }
    if (atomic_load(&l->drops[DROP_RAW])) fprintf(f, "drop.raw=%u\n", atomic_load(&l->drops[DROP_RAW]));
    if (atomic_load(&l->drops[DROP_BAD])) fprintf(f, "drop.bad=%u\n", atomic_load(&l->drops[DROP_BAD]));
    for (int i = 0; i < l->nmarks; i++) {
        utc_string(l->marks[i].wall_ns, ts, sizeof ts);
        fprintf(f, "mark.%u=%s kind=%u t_us=%llu\n", l->marks[i].number, ts, l->marks[i].kind,
                (unsigned long long)l->marks[i].t_us);
    }
    if (l->marks_lost) fprintf(f, "marks_not_listed=%d\n", l->marks_lost);
    if (l->have_stat)
        fprintf(f, "stat.q_lvl=%u\nstat.q_imu=%u\nstat.s2w_skipped=%u\nstat.est_us=%u\n", l->st_q_lvl, l->st_q_imu,
                l->st_s2w, l->st_est / 10u);
    text_lines(f, "cfg.", l->cfg, l->cfg_len, 0);
    text_lines(f, "cal.", l->cal, l->cal_len, 1);
    fflush(f);
    fsync(fileno(f));
    int bad = ferror(f);
    fclose(f);
    if (!bad) rename(tmp, fin);
    else unlink(tmp);
}

static void do_fsync(fh_log *l) {
    obuf_flush(l);
    if (l->fd >= 0) fsync(l->fd);
    if (l->raw_fd >= 0) fsync(l->raw_fd);
}

static void periodic(fh_log *l, int flush) {
    int64_t now = mono_ms();
    if (flush || now >= l->t_fsync) {
        do_fsync(l);
        l->t_fsync = now + l->fsync_ms;
    }
    if (now >= l->t_statvfs) {
        refresh_free(l);
        l->t_statvfs = now + l->statvfs_ms;
    }
    if (now >= l->t_meta) {
        write_meta(l, 0);
        l->t_meta = now + l->meta_ms;
    }
    recompute_level(l);
}

static void process(fh_log *l, const uint8_t *p, size_t n) {
    size_t i = 0;
    while (i + ENT_HEAD <= n) {
        uint32_t len = p[i + 1] | p[i + 2] << 8 | p[i + 3] << 16 | (uint32_t)p[i + 4] << 24;
        const uint8_t *d = p + i + ENT_HEAD;
        if (i + ENT_HEAD + len > n) break;
        if (p[i] == 0) write_rec(l, d, len);
        else write_raw(l, d, len);
        i += ENT_HEAD + len;
    }
    obuf_flush(l);
}

static void *writer_main(void *arg) {
    fh_log *l = arg;
    pthread_mutex_lock(&l->mu);
    for (;;) {
        size_t n = 0;
        int flush = l->flush_req;
        l->flush_req = 0;
        if (!fh_log_tune.hold && l->qused > 0) {
            n = l->qused;
            size_t first = l->qcap - l->qhead < n ? l->qcap - l->qhead : n;
            memcpy(l->dbuf, l->q + l->qhead, first);
            if (first < n) memcpy(l->dbuf + first, l->q, n - first);
            l->qhead = 0;
            l->qused = 0;
            l->busy = 1;
        }
        pthread_mutex_unlock(&l->mu);
        if (n) process(l, l->dbuf, n);
        periodic(l, flush);
        pthread_mutex_lock(&l->mu);
        if (l->qused == 0) {
            l->busy = 0;
            pthread_cond_broadcast(&l->idle_cv);
            if (l->stop) break;
        }
        if (!l->flush_req && (l->qused == 0 || fh_log_tune.hold)) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 20 * 1000000;
            if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&l->cv, &l->mu, &ts);
        }
    }
    pthread_mutex_unlock(&l->mu);
    return NULL;
}

fh_log *fh_log_open(const fh_log_opt *o, const char *build, const char *fw) {
    if (!o || !o->dir || !*o->dir || strlen(o->dir) >= PATH_MAX - 64) return NULL;
    if (mkdirs(o->dir) < 0) return NULL;
    fh_log *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    snprintf(l->dir, sizeof l->dir, "%s", o->dir);
    snprintf(l->build, sizeof l->build, "%s", build ? build : "");
    snprintf(l->fw, sizeof l->fw, "%s", fw ? fw : "");
    l->fd = l->raw_fd = -1;
    l->mb_bytes = fh_log_tune.mb_bytes > 0 ? fh_log_tune.mb_bytes : 1 << 20;
    l->chunk_bytes = fh_log_tune.chunk_bytes > 0 ? fh_log_tune.chunk_bytes : (int64_t)TG_LIMIT_FOXHUNT_CHUNK_MB * (1 << 20);
    int64_t sess_mb = o->cap_session_mb > 0 ? o->cap_session_mb : DEF_SESSION_MB;
    int64_t raw_mb = o->cap_raw_mb > 0 ? o->cap_raw_mb : DEF_RAW_MB;
    int64_t total_mb = o->cap_total_mb > 0 ? o->cap_total_mb : 8192;
    l->cap_sess = sess_mb * l->mb_bytes;
    l->cap_raw = raw_mb * l->mb_bytes;
    l->min_free_mb = o->min_free_mb > 0 ? o->min_free_mb : DEF_FREE_MB;
    l->raw_on = o->raw != 0;
    l->fsync_ms = fh_log_tune.fsync_ms > 0 ? fh_log_tune.fsync_ms : 5000;
    l->meta_ms = fh_log_tune.meta_ms > 0 ? fh_log_tune.meta_ms : 10000;
    l->statvfs_ms = fh_log_tune.statvfs_ms > 0 ? fh_log_tune.statvfs_ms : 5000;
    l->qcap = fh_log_tune.queue_bytes > 0 ? (size_t)fh_log_tune.queue_bytes : QUEUE_DEFAULT;
    l->free_mb = -1;

    int64_t total_cap = total_mb * l->mb_bytes;
    int64_t room = total_cap - l->cap_sess;
    int64_t others = prune(l->dir, room > 0 ? room : 0);
    if (total_cap - others < l->cap_sess) l->cap_sess = total_cap - others;
    if (l->cap_sess <= 0) goto fail;

    l->q = malloc(l->qcap);
    l->dbuf = malloc(l->qcap);
    l->obuf = malloc(OBUF_SIZE);
    if (!l->q || !l->dbuf || !l->obuf) goto fail;

    uint64_t rt = clock_ns(CLOCK_REALTIME);
    l->start_realtime_ns = rt;
    unsigned rnd = 0;
    int rfd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (rfd >= 0) {
        if (read(rfd, &rnd, sizeof rnd) != (ssize_t)sizeof rnd) rnd = 0;
        close(rfd);
    }
    rnd ^= (unsigned)getpid() * 2654435761u ^ (unsigned)clock_ns(CLOCK_MONOTONIC);
    int made = 0;
    for (int tries = 0; tries < 64 && !made; tries++, rnd = rnd * 1664525u + 1013904223u) {
        time_t s = (time_t)(rt / 1000000000ull);
        struct tm tm;
        gmtime_r(&s, &tm);
        char stamp[24];
        strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
        snprintf(l->session, sizeof l->session, "%s-%04x", stamp, (rnd >> 8) & 0xffff);
        snprintf(l->sdir, sizeof l->sdir, "%s/%s", l->dir, l->session);
        if (mkdir(l->sdir, 0755) == 0) made = 1;
        else if (errno != EEXIST) goto fail;
    }
    if (!made) goto fail;
    sync_dir(l->dir);

    if (open_chunk(l, "fh-%03d.fhl", 0, &l->fd) < 0) goto fail_dir;
    if (l->raw_on && open_chunk(l, "raw-%03d.bin", 0, &l->raw_fd) < 0) goto fail_dir;
    write_hdr(l);
    obuf_flush(l);
    if (l->fd >= 0) fsync(l->fd);
    refresh_free(l);
    recompute_level(l);
    write_meta(l, 0);
    int64_t now = mono_ms();
    l->t_fsync = now + l->fsync_ms;
    l->t_meta = now + l->meta_ms;
    l->t_statvfs = now + l->statvfs_ms;

    pthread_mutex_init(&l->mu, NULL);
    pthread_cond_init(&l->cv, NULL);
    pthread_cond_init(&l->idle_cv, NULL);
    if (pthread_create(&l->th, NULL, writer_main, l) != 0) {
        pthread_mutex_destroy(&l->mu);
        pthread_cond_destroy(&l->cv);
        pthread_cond_destroy(&l->idle_cv);
        goto fail_dir;
    }
    return l;

fail_dir:
    if (l->fd >= 0) close(l->fd);
    if (l->raw_fd >= 0) close(l->raw_fd);
    {
        char p[PATH_MAX + 120];
        snprintf(p, sizeof p, "%s/fh-000.fhl", l->sdir);
        unlink(p);
        snprintf(p, sizeof p, "%s/raw-000.bin", l->sdir);
        unlink(p);
        snprintf(p, sizeof p, "%s/meta.txt", l->sdir);
        unlink(p);
        rmdir(l->sdir);
    }
fail:
    free(l->q);
    free(l->dbuf);
    free(l->obuf);
    free(l);
    return NULL;
}

void fh_log_close(fh_log *l) {
    if (!l) return;
    fh_log_tune.hold = 0;
    pthread_mutex_lock(&l->mu);
    l->stop = 1;
    pthread_cond_signal(&l->cv);
    pthread_mutex_unlock(&l->mu);
    pthread_join(l->th, NULL);
    do_fsync(l);
    recompute_level(l);
    write_meta(l, 1);
    if (l->fd >= 0) close(l->fd);
    if (l->raw_fd >= 0) close(l->raw_fd);
    pthread_mutex_destroy(&l->mu);
    pthread_cond_destroy(&l->cv);
    pthread_cond_destroy(&l->idle_cv);
    free(l->q);
    free(l->dbuf);
    free(l->obuf);
    free(l);
}
