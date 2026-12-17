// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include "convert.h"
#include "fieldrec.h"
#include "service.h"
#include "tg_contract.h"
#include "tg_analog_contract.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum { TAKES = 256, SIDECAR_MAX = 4096, BOX_MAX = 1 << 20, TRUN_MAX = 1024, READ_BEHIND = 4 << 20 };
#define HEADER ((off_t)sizeof(fld_file_t))

static struct { int ctl, stop, paced; uint64_t pace_t0, pace_n, said, alive; } K = { .ctl = -1, .paced = 1 };

typedef struct { char stem[32], fields[64]; off_t size; } take_t;
typedef struct { uint64_t first, last, frames, repeats, held; uint32_t seq; unsigned fields; } timeline_t;

static uint64_t micros(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

static void say(const char *fmt, ...) {
    if (K.ctl < 0) return;
    char line[192];
    va_list a;
    va_start(a, fmt);
    const int n = vsnprintf(line, sizeof line - 1, fmt, a);
    va_end(a);
    if (n <= 0) return;
    const size_t k = (size_t)n < sizeof line - 2 ? (size_t)n : sizeof line - 2;
    line[k] = '\n';
    if (send(K.ctl, line, k + 1, MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {}
}

/* The preload kills a converter it has not heard from for analog_convert_silent_s */
static void alive(void) {
    if (micros() - K.alive < 1000000) return;
    K.alive = micros();
    say("k");
}

static void control(void) {
    if (K.ctl < 0) return;
    char b[16];
    for (;;) {
        const ssize_t n = recv(K.ctl, b, sizeof b, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (n <= 0) { K.stop = 1; return; }
        for (ssize_t i = 0; i < n; i++) {
            K.stop |= b[i] == CONVERT_STOP;
            if (b[i] == CONVERT_PACE || b[i] == CONVERT_FAST) { K.paced = b[i] == CONVERT_PACE; K.pace_n = 0; }
        }
    }
}

/* In the long reads of a take of minutes (its headers, its part): the preload hears us, and a press is not kept
 * waiting */
static int busy(void) {
#ifdef FIELD_REC_TEST
    if (getenv("TG_FAKE_STOP_READING")) K.stop = 1;
#endif
    control();
    alive();
    return K.stop;
}

/* Paced while a picture is viewed: DJI's live-view encoder shares the engine, and at 60 pictures a second ours left
 * live view at 29.8-30 fps (mods/analog/README.md) */
static void pace(void) {
    if (!K.paced) return;
    const uint64_t now = micros();
    const uint64_t period = 1000000ull / TG_LIMIT_ANALOG_CONVERT_FPS_VIEWING;
    /* after a slow stretch the count starts again, so it does not run unpaced to catch up */
    if (!K.pace_n || now > K.pace_t0 + (K.pace_n + 4) * period) { K.pace_t0 = now; K.pace_n = 0; }
    const uint64_t due = K.pace_t0 + K.pace_n++ * period;
    if (due > now) usleep((useconds_t)(due - now));
}

static void stamp(char *dst, size_t n) {
    const time_t t = time(NULL);
    struct tm tm;
    if (!gmtime_r(&t, &tm) || !strftime(dst, n, "%Y-%m-%dT%H:%M:%SZ", &tm)) dst[0] = 0;
}

static const char *line_of(const char *text, const char *key) {
    const size_t k = strlen(key);
    for (const char *p = text; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
        if (!strncmp(p, key, k)) return p + k;
    return NULL;
}

static int count_lines(const char *text, const char *key) {
    int n = 0;
    for (const char *p = text; (p = line_of(p, key)); n++) {}
    return n;
}

static long slurp(int dir, const char *name, char *text, size_t n) {
    const int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t k = read(fd, text, n - 1);
    close(fd);
    if (k < 0) return -1;
    text[k] = 0;
    return k;
}

/* The card is the queue: a take waits while its sidecar asks for a conversion and has neither its result nor all
 * its tries. A try is written before the encoder opens, with the field it starts at; a try that ended in neither a
 * stop nor a result counts as a failure, unless the next one starts further on (close_cut_try). */
enum { TAKE_NONE, TAKE_PENDING, TAKE_GIVEN_UP, TAKE_RECLAIM };

static int classify(int dir, const char *side, take_t *t) {
    char text[SIDECAR_MAX];
    const size_t stem = strlen(side) - strlen(".TG.TXT");
    if (stem >= sizeof t->stem || slurp(dir, side, text, sizeof text) < 0) return TAKE_NONE;
    const char *fields = line_of(text, "fields=");
    if (!line_of(text, "convert=1\n") || !fields) return TAKE_NONE;
    const size_t n = strcspn(fields, "\n");
    if (!n || n >= sizeof t->fields || memchr(fields, '/', n)) return TAKE_NONE;
    memcpy(t->stem, side, stem);
    t->stem[stem] = 0;
    memcpy(t->fields, fields, n);
    t->fields[n] = 0;
    struct stat st;
    if (fstatat(dir, t->fields, &st, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISREG(st.st_mode)) return TAKE_NONE;
    t->size = st.st_size;
    if (line_of(text, "converted=")) return line_of(text, "video=") ? TAKE_RECLAIM : TAKE_NONE;
    const int failed = count_lines(text, "convert_failed="), ended = count_lines(text, "convert_try=") - count_lines(text, "convert_stopped=");
    return (failed > ended ? failed : ended) >= TG_LIMIT_ANALOG_CONVERT_FAIL_MAX ? TAKE_GIVEN_UP : TAKE_PENDING;
}

static int by_name(const void *a, const void *b) { return strcmp(((const take_t *)a)->stem, ((const take_t *)b)->stem); }

typedef struct { take_t pending[TAKES], reclaim[TAKES]; int n, reclaims, given_up; } queue_t;

static void scan(int dir, queue_t *q) {
    const int fd = openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) { if (fd >= 0) close(fd); return; }
    for (struct dirent *e; (e = readdir(d));) {
        const size_t l = strlen(e->d_name);
        take_t t;
        const int kind = l > 7 && !strcmp(e->d_name + l - 7, ".TG.TXT") ? classify(dir, e->d_name, &t) : TAKE_NONE;
        if (kind == TAKE_PENDING && q->n < TAKES) q->pending[q->n++] = t;
        if (kind == TAKE_RECLAIM && q->reclaims < TAKES) q->reclaim[q->reclaims++] = t;
        q->given_up += kind == TAKE_GIVEN_UP;
    }
    closedir(d);
    qsort(q->pending, (size_t)q->n, sizeof *q->pending, by_name);
}

static uint64_t periods(uint64_t us, unsigned lines) {
    return lines == 288 ? (us + 10000) / 20000 : (us * 60 + 500500) / 1001000;
}

/* The picture of each field, as host/core FieldTimeline places it for tg analog-export: from its time, at least one
 * after the one before, with no more repeats than the take's length leaves. held: the repeats that stand for fields
 * the ring dropped (holes in the sequence), spent only there, so a field that comes late before a hole keeps its
 * place. */
static const char *timeline_add(timeline_t *t, const fld_field_t *h, uint64_t *index) {
    if (t->fields && (h->t_us < t->last || h->seq <= t->seq)) return "field timestamps out of order";
    if (t->fields && h->t_us - t->last > 60000000) return "a gap of over a minute";
    if (!t->fields) t->first = h->t_us;
    const uint64_t at = periods(h->t_us - t->first, h->lines);
    const uint64_t missing = t->fields ? h->seq - t->seq - 1 : 0, hole = missing < t->held ? missing : t->held;
    uint64_t late = at > t->frames + hole ? at - t->frames - hole : 0;
    if (late > t->repeats - t->held) late = t->repeats - t->held;
    const uint64_t fill = hole + late;
    t->held -= hole;
    t->repeats -= fill;
    *index = t->frames + fill;
    t->frames = *index + 1;
    t->fields++;
    t->last = h->t_us;
    t->seq = h->seq;
    return NULL;
}

static const char *field_at(int fd, off_t at, uint8_t *buf, unsigned lines) {
    fld_field_t *h = (fld_field_t *)buf;
    if (pread(fd, h, sizeof *h, at) != (ssize_t)sizeof *h) return "a short read of the fields";
    if (h->magic != FLD_FIELD_MAGIC) return "a damaged field header";
    if (h->lines != lines) return "the video standard changed";
    const size_t n = (size_t)FLD_W * lines * 3 / 2;
    return pread(fd, buf + sizeof *h, n, at + (off_t)sizeof *h) == (ssize_t)n ? NULL : "a short read of the fields";
}

typedef struct {
    int fd;
    unsigned lines;
    off_t stride;
    uint64_t count;
    timeline_t line;
} source_t;

static const char *source_open(int dir, const take_t *t, source_t *s) {
    *s = (source_t){ .fd = openat(dir, t->fields, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) };
    if (s->fd < 0) return "the fields file cannot be opened";
    fld_file_t h;
    fld_field_t first, last;
    if (pread(s->fd, &h, sizeof h, 0) != (ssize_t)sizeof h || memcmp(h.magic, FLD_MAGIC, sizeof h.magic) ||
        h.version != FLD_VERSION || h.width != FLD_W || h.chroma_width != FLD_CHROMA_W || h.chroma_vsub != FLD_CHROMA_VSUB)
        return "not a fields file";
    if (pread(s->fd, &first, sizeof first, HEADER) != (ssize_t)sizeof first || first.magic != FLD_FIELD_MAGIC ||
        (first.lines != 240 && first.lines != 288))
        return "no complete field";
    s->lines = first.lines;
    s->stride = (off_t)sizeof first + (off_t)FLD_W * s->lines * 3 / 2;
    s->count = (uint64_t)((t->size - HEADER) / s->stride);
    if (!s->count) return "no complete field";
    if (pread(s->fd, &last, sizeof last, HEADER + (off_t)(s->count - 1) * s->stride) != (ssize_t)sizeof last ||
        last.magic != FLD_FIELD_MAGIC || last.t_us < first.t_us)
        return "a damaged field header";
    const uint64_t target = periods(last.t_us - first.t_us, s->lines) + 1;
    s->line.repeats = target > s->count ? target - s->count : 0;
    const uint64_t span = (uint64_t)(last.seq - first.seq) + 1, dropped = span > s->count ? span - s->count : 0;
    s->line.held = dropped < s->line.repeats ? dropped : s->line.repeats;
    return NULL;
}

/* Only the headers: what an MP4 already made of this take must hold */
static const char *source_expect(source_t *s) {
    fld_field_t h;
    uint64_t index;
    for (uint64_t i = 0; i < s->count; i++) {
        if (i % 64 == 0 && busy()) return "stopped";
        if (pread(s->fd, &h, sizeof h, HEADER + (off_t)i * s->stride) != (ssize_t)sizeof h || h.magic != FLD_FIELD_MAGIC)
            return "a damaged field header";
        if (h.lines != s->lines) return "the video standard changed";
        const char *why = timeline_add(&s->line, &h, &index);
        if (why) return why;
    }
    return NULL;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

/* The first child box of this type in [p, p + n): its payload and length */
static const uint8_t *child(const uint8_t *p, size_t n, const char *type, size_t *len) {
    for (size_t at = 0; at + 8 <= n;) {
        const uint32_t size = be32(p + at);
        if (size < 8 || size > n - at) return NULL;
        if (!memcmp(p + at + 4, type, 4)) { *len = size - 8; return p + at + 8; }
        at += size;
    }
    return NULL;
}

static const uint8_t *avcc(const uint8_t *moov, size_t n, size_t *len) {
    static const char *const path[] = { "trak", "mdia", "minf", "stbl", "stsd" };
    const uint8_t *p = moov;
    *len = n;
    for (unsigned i = 0; i < 5; i++)
        if (!(p = child(p, *len, path[i], len))) return NULL;
    if (*len < 8 || !(p = child(p + 8, *len - 8, "avc1", len)) || *len < 78 || !(p = child(p + 78, *len - 78, "avcC", len)))
        return NULL;
    return *len >= 8 && (p[5] & 31) >= 1 && be32(p + 4) >> 16 >= 1 ? p : NULL;
}

typedef struct { uint32_t n, offset, size[TRUN_MAX]; } run_t;

static const char *fragment_run(const uint8_t *moof, size_t n, size_t moof_size, uint64_t units, run_t *r, uint64_t *sum) {
    size_t len;
    const uint8_t *traf = child(moof, n, "traf", &len), *x;
    size_t tl = len;
    if (!child(moof, n, "mfhd", &len) || !traf) return "a fragment without its header";
    if (!(x = child(traf, tl, "tfhd", &len)) || len < 8 || be32(x + 4) != 1) return "a fragment of another track";
    if (!(x = child(traf, tl, "tfdt", &len)) || len < 12 || x[0] != 1 || be64(x + 4) != units) return "a fragment out of time";
    if (!(x = child(traf, tl, "trun", &len)) || len < 12 || (be32(x) & 0xffffff) != 0x701) return "a fragment's samples are unreadable";
    r->n = be32(x + 4);
    r->offset = be32(x + 8);
    if (!r->n || r->n > TRUN_MAX || len != 12 + 12 * (size_t)r->n) return "a fragment's sample count is wrong";
    if (r->offset != moof_size + 8) return "a fragment's data is not where it says";
    *sum = 0;
    for (uint32_t i = 0; i < r->n; i++) {
        const uint8_t *e = x + 12 + 12 * i;
        if (!be32(e)) return "a sample without duration";
        if (!i && be32(e + 8) != 0x02000000) return "a fragment that does not begin with a key picture";
        *sum += be32(e);
        r->size[i] = be32(e + 4);
    }
    return NULL;
}

static const char *samples_tile(int fd, off_t at, const run_t *r, uint8_t **buf, size_t *cap) {
    for (uint32_t i = 0; i < r->n; i++) {
        const size_t n = r->size[i];
        if (n > *cap) { free(*buf); *cap = n; if (!(*buf = malloc(n))) { *cap = 0; return "out of memory"; } }
        if (pread(fd, *buf, n, at) != (ssize_t)n) return "a short read of the MP4";
        int key = 0, first = 1;
        size_t p = 0;
        while (p < n) {
            if (n - p < 5) return "a sample's pictures do not fill it";
            const uint32_t len = be32(*buf + p);
            if (!len || len > n - p - 4) return "a sample's pictures do not fill it";
            const int type = (*buf)[p + 4] & 31;
            if (first && type != 6 && type != 9) { key = type == 5; first = 0; }
            p += 4 + len;
        }
        if (!i && !key) return "a fragment that does not begin with a key picture";
        at += (off_t)n;
    }
    return NULL;
}

/* The read-back of a long take takes seconds: a press must not wait for it */
static const char *checking_stopped(void) {
#ifdef FIELD_REC_TEST
    if (getenv("TG_FAKE_STOP_CHECKING")) K.stop = 1;
#endif
    control();
    alive();
    return K.stop ? "stopped" : NULL;
}

typedef struct {
    int fd, stage;
    uint8_t *box, *pic;
    size_t cap;
    run_t run;
    uint64_t samples, units;
    uint8_t sps[128], pps[64];
    size_t sps_n, pps_n;
} walk_t;

/* The SPS and PPS an MP4 was made with: a resumed conversion needs an encoder that makes the same */
static int avcc_params(walk_t *w, const uint8_t *p, size_t len) {
    const size_t sn = len >= 8 ? (size_t)p[6] << 8 | p[7] : 0;
    if (!sn || sn > sizeof w->sps || 11 + sn > len || !p[8 + sn]) return -1;
    const size_t pn = (size_t)p[9 + sn] << 8 | p[10 + sn];
    if (!pn || pn > sizeof w->pps || 11 + sn + pn > len) return -1;
    memcpy(w->sps, p + 8, sn);
    memcpy(w->pps, p + 11 + sn, pn);
    w->sps_n = sn;
    w->pps_n = pn;
    return 0;
}

/* One top-level box in the order our writer makes them: ftyp, moov, then moof and mdat pairs */
static const char *walk_box(walk_t *w, off_t at, uint32_t size, const uint8_t *type) {
    static const char *const order[] = { "ftyp", "moov", "moof", "mdat" };
    if (memcmp(type, order[w->stage], 4)) return !memcmp(type, "free", 4) ? "an unpublished fragment" : "a box out of place";
    const int stage = w->stage;
    w->stage = stage == 3 ? 2 : stage + 1;
    if (stage == 0) return NULL;
    if (stage == 3) {
        uint64_t bytes = 8;
        for (uint32_t i = 0; i < w->run.n; i++) bytes += w->run.size[i];
        if (bytes != size) return "a fragment's data does not match its samples";
        const char *why = samples_tile(w->fd, at + 8, &w->run, &w->pic, &w->cap);
        posix_fadvise(w->fd, at, size, POSIX_FADV_DONTNEED);
        return why;
    }
    if (size > BOX_MAX || pread(w->fd, w->box, size - 8, at + 8) != (ssize_t)(size - 8)) return "a short read of the MP4";
    size_t len;
    const uint8_t *config = stage == 1 ? avcc(w->box, size - 8, &len) : NULL;
    if (stage == 1) return config && avcc_params(w, config, len) == 0 ? NULL : "no codec configuration";
    uint64_t sum = 0;
    const char *why = fragment_run(w->box, size - 8, size, w->units, &w->run, &sum);
    w->samples += why ? 0 : w->run.n;
    w->units += why ? 0 : sum;
    return why;
}

int convert_verify(int fd, convert_check_t *c) {
    struct stat st;
    walk_t *w = calloc(1, sizeof *w);
    uint8_t h[8];
    c->why = w && (w->box = malloc(BOX_MAX)) ? NULL : "out of memory";
    if (!c->why && fstat(fd, &st) < 0) c->why = "the MP4 cannot be read";
    if (w) w->fd = fd;
    for (off_t at = 0; !c->why && at < st.st_size;) {
        const uint32_t size = pread(fd, h, 8, at) == 8 ? be32(h) : 0;
        c->why = size < 8 || size > st.st_size - at ? "a box runs past the end" : walk_box(w, at, size, h + 4);
        at += size;
        if (c->stoppable && !c->why) c->why = checking_stopped();
    }
    if (!c->why && w->stage != 2) c->why = "the MP4 ends inside a fragment";
    if (!c->why && w->samples != c->samples) c->why = "the MP4 has another number of pictures";
    if (!c->why && w->units != c->units) c->why = "the MP4 lasts another time";
    if (w) {
        c->samples = w->samples;
        c->units = w->units;
        free(w->box);
        free(w->pic);
        free(w);
    }
    return c->why ? -1 : 0;
}

static int enough_space(int dir, off_t size) {
    struct statvfs v;
    if (fstatvfs(dir, &v) < 0) return 0;
    return (uint64_t)v.f_bavail * v.f_frsize >= (uint64_t)size / 8 + (uint64_t)TG_LIMIT_ANALOG_CONVERT_FREE_MB * 1048576;
}

static int dir_sync(int dir) { return fsync(dir); }

/* What a stopped or killed conversion left: its published fragments, up to the first that is not */
typedef struct { off_t cut; uint64_t samples, units; unsigned fragments; walk_t *w; } resume_t;

static void part_scan(int fd, resume_t *r) {
    struct stat st;
    uint8_t h[8];
    walk_t *w = calloc(1, sizeof *w);
    *r = (resume_t){ .w = w };
    if (!w || !(w->box = malloc(BOX_MAX)) || fstat(fd, &st) < 0) return;
    w->fd = fd;
    for (off_t at = 0; at < st.st_size;) {
        const uint32_t size = pread(fd, h, 8, at) == 8 ? be32(h) : 0;
        if (size < 8 || size > st.st_size - at || walk_box(w, at, size, h + 4) || busy()) break;
        at += size;
        if (w->stage != 2 || !w->samples) continue;
        r->cut = at;
        r->samples = w->samples;
        r->units = w->units;
        r->fragments++;
    }
}

static void resume_free(resume_t *r) {
    if (r->w) { free(r->w->box); free(r->w->pic); }
    free(r->w);
    r->w = NULL;
}

/* The timeline over the fields the part holds; the next field must start where its last picture ends */
static int source_resume(source_t *s, uint64_t from, uint64_t units) {
    fld_field_t h;
    uint64_t index = 0;
    for (uint64_t i = 0; i <= from; i++) {
        if (i % 64 == 0 && busy()) return -1;
        if (pread(s->fd, &h, sizeof h, HEADER + (off_t)i * s->stride) != (ssize_t)sizeof h || h.magic != FLD_FIELD_MAGIC ||
            h.lines != s->lines)
            return -1;
        timeline_t next = s->line;
        if (timeline_add(&next, &h, &index)) return -1;
        if (i < from) s->line = next;
    }
    return index * (s->lines == 288 ? 1 : 1001) == units ? 0 : -1;
}

static const char *verify_file(int dir, const char *name, const source_t *s) {
    const int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return "the MP4 cannot be read";
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    convert_check_t c = { .samples = s->line.fields, .units = s->line.frames * (s->lines == 288 ? 1 : 1001), .stoppable = 1 };
    convert_verify(fd, &c);
    close(fd);
    return c.why;
}

/* Only after the MP4 is in place under its name and the sidecar says so on the card may the fields go */
static const char *publish(int dir, const take_t *t, const char *mp4, const source_t *s, int keep) {
    char side[48], iso[32];
    snprintf(side, sizeof side, "%.31s.TG.TXT", t->stem);
    const int fd = openat(dir, side, O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return "the sidecar cannot be written";
    stamp(iso, sizeof iso);
    const int ok = dprintf(fd, "video=%s\nconverted=%s pictures=%u holes=%llu\n", mp4, iso, s->line.fields,
                           (unsigned long long)(s->line.frames - s->line.fields)) > 0 && fdatasync(fd) == 0;
    close(fd);
    if (!ok) return "the sidecar cannot be written";
    if (!keep && (unlinkat(dir, t->fields, 0) < 0 || dir_sync(dir) < 0)) perror("convert: removing the fields");
    return NULL;
}

static uint64_t done_bytes, total_bytes;

static const char *encode(source_t *s, const take_t *t, int out, const resume_t *r, uint64_t from, unsigned left) {
    const off_t cut = r ? r->cut : 0;
    if (ftruncate(out, cut) < 0 || lseek(out, cut, SEEK_SET) != cut) return "the MP4 cannot be written";
    if (hwenc_open(out, s->lines, TG_LIMIT_ANALOG_REC_AVC_KBPS) < 0) return "the encoder did not start";
    if (r && hwenc_append((uint64_t)cut, r->fragments, r->w->sps, r->w->sps_n, r->w->pps, r->w->pps_n) < 0) {
        hwenc_end();
        return "the encoder did not start";
    }
    uint8_t *buf = malloc(FLD_SLOT_BYTES);
    posix_fadvise(s->fd, 0, 0, POSIX_FADV_SEQUENTIAL);
    off_t dropped = HEADER + (off_t)from * s->stride;
    const char *why = buf ? NULL : "out of memory";
    for (uint64_t i = from; !why && i < s->count; i++) {
        control();
        if (K.stop) break;
        pace();
        const off_t at = HEADER + (off_t)i * s->stride;
        uint64_t index;
        if (!(why = field_at(s->fd, at, buf, s->lines)) && !(why = timeline_add(&s->line, (fld_field_t *)buf, &index)) &&
            hwenc_picture(buf, index) < 0)
            why = "the encoder failed";
        if (at - dropped >= READ_BEHIND) { posix_fadvise(s->fd, dropped, at - dropped, POSIX_FADV_DONTNEED); dropped = at; }
        if (micros() - K.said >= 1000000) {
            K.said = micros();
            say("p %s %u %llu %llu", t->stem, left, (unsigned long long)(done_bytes + (uint64_t)at), (unsigned long long)total_bytes);
        }
    }
    free(buf);
    const int ended = hwenc_end() == 0;
    return !why && !K.stop && !ended ? "the encoder did not finish" : why;
}

/* One line appended to the take's sidecar and synced: key=<time>, the reason after it */
static int side_line(int dir, const take_t *t, const char *key, const char *why) {
    char side[48], iso[32];
    snprintf(side, sizeof side, "%.31s.TG.TXT", t->stem);
    const int fd = openat(dir, side, O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    stamp(iso, sizeof iso);
    const int ok = dprintf(fd, "%s=%s%s%s\n", key, iso, why ? " " : "", why ? why : "") > 0 && fdatasync(fd) == 0;
    close(fd);
    if (!ok) perror("convert: sidecar");
    return ok ? 0 : -1;
}

/* A try without its end that the part has since grown past was cut by a power-off or a kill, not by the take: it is
 * closed as stopped, so a long take converted across several sessions is not given up */
static void close_cut_try(int dir, const take_t *t, uint64_t from) {
    char side[48], text[SIDECAR_MAX];
    snprintf(side, sizeof side, "%.31s.TG.TXT", t->stem);
    if (slurp(dir, side, text, sizeof text) < 0) return;
    const char *last = NULL;
    for (const char *p = text; (p = line_of(p, "convert_try=")); last = p) {}
    if (!last || line_of(last, "convert_stopped=") || line_of(last, "convert_failed=")) return;
    const char *number = memchr(last, ' ', strcspn(last, "\n"));
    if (from > (number ? strtoull(number, NULL, 10) : 0)) side_line(dir, t, "convert_stopped", "cut");
}

static int stopped(int dir, const take_t *t, int tried, source_t *s) {
    if (tried) side_line(dir, t, "convert_stopped", NULL);
    close(s->fd);
    return CONVERT_STOPPED;
}

static int convert_take(int dir, const take_t *t, int keep, unsigned left, const char **why) {
    char mp4[48], part[56];
    snprintf(mp4, sizeof mp4, "%.31s.MP4", t->stem);
    snprintf(part, sizeof part, "%.31s.MP4.part", t->stem);
    source_t s;
    const uint64_t t0 = micros();
    say("p %s %u %llu %llu", t->stem, left, (unsigned long long)done_bytes, (unsigned long long)total_bytes);
    K.said = t0;
    if ((*why = source_open(dir, t, &s))) { if (s.fd >= 0) close(s.fd); return CONVERT_FAILED; }
    if (faccessat(dir, mp4, F_OK, AT_SYMLINK_NOFOLLOW) == 0) {
        *why = source_expect(&s);
        if (!*why) *why = verify_file(dir, mp4, &s);
        if (*why && !strcmp(*why, "stopped")) return stopped(dir, t, 0, &s);
        if (*why) *why = "an MP4 of this take is already there";
        if (!*why) *why = publish(dir, t, mp4, &s, keep);
        close(s.fd);
        return *why ? CONVERT_FAILED : CONVERT_DONE;
    }
    if (!enough_space(dir, t->size)) { *why = "card full"; close(s.fd); return CONVERT_FAILED; }
    const int out = openat(dir, part, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (out < 0) { *why = "the MP4 cannot be created"; close(s.fd); return CONVERT_FAILED; }
    const timeline_t start = s.line;
    resume_t r;
    part_scan(out, &r);
    /* a part that holds every field (a stop during its check) only needs the check */
    const int whole = r.samples && r.samples == s.count && !source_expect(&s);
    if (!whole) s.line = start;
    const uint64_t from = !whole && r.samples && r.samples < s.count && source_resume(&s, r.samples, r.units) == 0 ? r.samples : 0;
    if (!whole && !from) s.line = start;
    if (whole) fprintf(stderr, "convert: %s: the part holds every field, checking it\n", t->stem);
    if (from) fprintf(stderr, "convert: %s: resumed at field %llu\n", t->stem, (unsigned long long)from);
    /* a stop during those reads: nothing was learnt about the part, so it is not cut */
    if (K.stop) {
        resume_free(&r);
        close(out);
        return stopped(dir, t, 0, &s);
    }
    char at[24];
    snprintf(at, sizeof at, "%llu", (unsigned long long)from);
    if (!whole) close_cut_try(dir, t, from);
    if (!whole && side_line(dir, t, "convert_try", at) < 0) *why = "the sidecar cannot be written";
    if (!whole && !*why) *why = encode(&s, t, out, from ? &r : NULL, from, left);
    if (from && *why && !K.stop && hwenc_mismatch()) {
        fprintf(stderr, "convert: %s: the encoder's parameters differ, from the start\n", t->stem);
        s.line = start;
        *why = encode(&s, t, out, NULL, 0, left);
    }
    resume_free(&r);
    /* a stop that came while the encoder failed is a stop */
    control();
    if (K.stop) {
        if (fdatasync(out) < 0) perror("convert: sync the part");
        close(out);
        return stopped(dir, t, !whole, &s);
    }
    if (!*why && fdatasync(out) < 0) *why = "the MP4 could not be synced";
    close(out);
    if (*why && !strcmp(*why, "the encoder did not start")) { close(s.fd); return CONVERT_FAILED; }
    if (!*why) *why = verify_file(dir, part, &s);
    if (*why && !strcmp(*why, "stopped")) return stopped(dir, t, !whole, &s);
    if (!*why && syscall(SYS_renameat2, dir, part, dir, mp4, RENAME_NOREPLACE) < 0) *why = "the MP4 cannot be named";
    if (!*why && dir_sync(dir) < 0) *why = "the MP4 cannot be named";
    if (*why) {
        unlinkat(dir, part, 0);
        close(s.fd);
        return CONVERT_FAILED;
    }
    *why = publish(dir, t, mp4, &s, keep);
    close(s.fd);
    if (*why) return CONVERT_FAILED;
    const double secs = (double)(micros() - t0) / 1e6, real = (double)s.line.frames * (s.lines == 288 ? 0.02 : 1001.0 / 60000);
    fprintf(stderr, "convert: %s: %u pictures, %llu holes, %.1f s, %.2fx real time\n", t->stem, s.line.fields,
            (unsigned long long)(s.line.frames - s.line.fields), secs, secs > 0 ? real / secs : 0);
    return CONVERT_DONE;
}

/* keep_raw off: fields whose take says converted= and whose MP4 still checks out, left by a cut between the
 * sidecar and the removal */
static int reclaim(int dir, const take_t *t) {
    char mp4[48];
    snprintf(mp4, sizeof mp4, "%.31s.MP4", t->stem);
    source_t s;
    const char *why = source_open(dir, t, &s);
    if (!why) why = source_expect(&s);
    if (!why) why = verify_file(dir, mp4, &s);
    if (s.fd >= 0) close(s.fd);
    if (why) return !strcmp(why, "stopped") ? -1 : 0;
    char side[48];
    snprintf(side, sizeof side, "%.31s.TG.TXT", t->stem);
    const int fd = openat(dir, side, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    const int synced = fd >= 0 && fdatasync(fd) == 0;
    if (fd >= 0) close(fd);
    if (!synced) return 0;
    if (unlinkat(dir, t->fields, 0) < 0 || dir_sync(dir) < 0) perror("convert: removing the fields");
    fprintf(stderr, "convert: %s: the fields of a converted take removed\n", t->stem);
    return 0;
}

/* The service caps the log it shares with us; with analog off nothing else does */
static char service_lock[TG_LIMIT_MAX_PATH];
static void log_cap(void) {
    const int fd = open(service_lock, O_RDWR | O_CLOEXEC);
    const int running = fd >= 0 && flock(fd, LOCK_SH | LOCK_NB) != 0;
    if (fd >= 0) close(fd);
    struct stat st;
    if (!running && fstat(STDERR_FILENO, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > TG_LIMIT_LOG_BYTES &&
        ftruncate(STDERR_FILENO, 0) == 0)
        lseek(STDERR_FILENO, 0, SEEK_SET);
}

/* What the preload sent is read before the end: a socket closed with unread bytes resets the other end, which then
 * loses the lines below */
static int finish(int code) {
    control();
    say("x %d", code);
    return code;
}

int convert_main(int argc, char **argv) {
    if (argc != 6) return 2;
    K.ctl = atoi(argv[4]);
    const int keep = atoi(argv[5]) != 0;
    if (K.ctl >= 0) fcntl(K.ctl, F_SETFD, FD_CLOEXEC);
    say("h %d", (int)getpid());
    const char *slash = strrchr(argv[3], '/');
    snprintf(service_lock, sizeof service_lock, "%.*s/" SERVICE_LOCK, slash ? (int)(slash - argv[3]) : 1, slash ? argv[3] : ".");
    log_cap();
    const int lock = open(argv[3], O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) return finish(CONVERT_STOPPED);
    if (ftruncate(lock, 0) < 0 || dprintf(lock, "%d\n", (int)getpid()) < 0) perror("convert: lock");
    /* Before DJI's libraries start their threads, which inherit it; not idle: a starved thread of ours could hold
     * the encoder core while DJI's live view waits (the VC8000E reference driver reserves the core from user space) */
    if (setpriority(PRIO_PROCESS, 0, TG_LIMIT_ANALOG_CONVERT_NICE) < 0) perror("convert: priority");
    const int dir = open(argv[2], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    queue_t *q = calloc(1, sizeof *q);
    if (!q) return finish(CONVERT_FAILED);
    if (dir >= 0) scan(dir, q);
    if (q->given_up) say("g %d", q->given_up);
    for (int i = 0; !keep && i < q->reclaims; i++) {
        control();
        if (K.stop || reclaim(dir, &q->reclaim[i]) < 0) return finish(CONVERT_STOPPED);
    }
    const int n = q->n;
    if (!n) return finish(CONVERT_DONE);
    for (int i = 0; i < n; i++) total_bytes += (uint64_t)q->pending[i].size;
    /* not even DJI's libraries for a card that cannot take the MP4 */
    if (!enough_space(dir, q->pending[0].size)) { say("e full"); return finish(CONVERT_FAILED); }
    control();
    if (K.stop) return finish(CONVERT_STOPPED);
    if (hwenc_libs() < 0) { say("e encoder"); return finish(CONVERT_FAILED); }
    int code = CONVERT_DONE;
    for (int i = 0; i < n && code != CONVERT_STOPPED; i++) {
        control();
        if (K.stop) { code = CONVERT_STOPPED; break; }
        const char *why = NULL;
        const take_t *t = &q->pending[i];
        const int r = convert_take(dir, t, keep, (unsigned)(n - i), &why);
        done_bytes += (uint64_t)t->size;
        log_cap();
        if (r == CONVERT_STOPPED) code = r;
        if (r != CONVERT_FAILED) continue;
        fprintf(stderr, "convert: %s: %s\n", t->stem, why);
        code = CONVERT_FAILED;
        if (!strcmp(why, "card full")) { say("e full"); break; }
        side_line(dir, t, "convert_failed", why);
        if (!strcmp(why, "the encoder did not start")) { say("e encoder"); break; }
        say("e failed");
    }
    say("p - 0 %llu %llu", (unsigned long long)done_bytes, (unsigned long long)total_bytes);
    return finish(code);
}
