// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include "fieldrec.h"
#include "tg_contract.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum { POLL_MS = 100, REQUEST_MS = 20, STANDBY_RETRY_S = 5 };
#define RING_BYTES ((size_t)TG_LIMIT_ANALOG_REC_RING * FLD_SLOT_BYTES)
/* The ring (shared memory, for the encoder's process too) exists while a take runs and while our own recording is
 * the selected one: then it holds the last fields before a press, so a take starts with the field after the press. */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t more;
    pthread_t thread;
    int started, quit, armed, preroll, accept, ring;
    char request[TG_LIMIT_MAX_PATH], path[TG_LIMIT_MAX_PATH], own[TG_LIMIT_MAX_PATH], from_media[TG_LIMIT_MAX_PATH], channel[16];
    int mhz;
    uint8_t *slots;
    unsigned head, tail, base, seq, dropped, peak, lines;
    int fallback;
    uint64_t since;
} q = { .lock = PTHREAD_MUTEX_INITIALIZER, .ring = -1 };

/* The encoder's process, started while H.264 is the selected recording, before any press (hwenc.c) */
static struct { pid_t pid; int sock; unsigned lines; uint64_t retry; } S = { .sock = -1 };

struct take {
    int dir, spare, fd, side, lines, paired, own, avc, sock;
    pid_t encoder;
    unsigned sent;
    uint64_t press, first_us;
    char name[64], movie[24];
    off_t size, at, flushed;
    uint64_t wall, mono, growth, synced;
};

#ifdef FIELD_REC_TEST
static pthread_mutex_t stall = PTHREAD_MUTEX_INITIALIZER;
static unsigned name_ms = TG_LIMIT_ANALOG_REC_NAME_WAIT_MS, growth_ms = TG_LIMIT_ANALOG_REC_GROWTH_MS;
void fieldrec_test_stall(int on) { if (on) pthread_mutex_lock(&stall); else pthread_mutex_unlock(&stall); }
void fieldrec_test_waits(unsigned name, unsigned growth) { name_ms = name; growth_ms = growth; }
void fieldrec_stats(fieldrec_stats_t *s) {
    pthread_mutex_lock(&q.lock);
    *s = (fieldrec_stats_t){ .recording = q.accept, .written = q.tail - q.base, .dropped = q.dropped, .ring_max = q.peak,
                             .standby = S.pid };
    pthread_mutex_unlock(&q.lock);
}
#else
#define name_ms TG_LIMIT_ANALOG_REC_NAME_WAIT_MS
#define growth_ms TG_LIMIT_ANALOG_REC_GROWTH_MS
#endif

static uint64_t micros(clockid_t clock) {
    struct timespec ts;
    clock_gettime(clock, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

int fieldrec_fallback(void) { return __atomic_load_n(&q.fallback, __ATOMIC_RELAXED); }

int fieldrec_seconds(void) {
    pthread_mutex_lock(&q.lock);
    int seconds = q.accept && q.head != q.base ? (int)((micros(CLOCK_MONOTONIC) - q.since) / 1000000) : -1;
    pthread_mutex_unlock(&q.lock);
    return seconds;
}

static void stamp(char *dst, size_t n, uint64_t us, const char *fmt) {
    time_t t = us / 1000000;
    struct tm tm;
    if (!gmtime_r(&t, &tm) || !strftime(dst, n, fmt, &tm)) dst[0] = 0;
}

static int enough_space(int dir) {
    struct statvfs v;
    if (fstatvfs(dir, &v) < 0) return 0;
    return (uint64_t)v.f_bavail * v.f_frsize >= (uint64_t)TG_LIMIT_ANALOG_REC_MIN_FREE_MB * 1048576;
}

static int put(int fd, const void *data, size_t n) {
    const uint8_t *p = data;
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int create(int dir, const char *name) {
    return openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
}

static int on_card(int dir) {
    struct statfs fs;
    return dir >= 0 && fstatfs(dir, &fs) == 0 && (fs.f_type == 0x2011bab0 || fs.f_type == 0x4d44);
}

static int subdir(int parent, const char *name) {
    if (mkdirat(parent, name, 0755) < 0 && errno != EEXIST) return -1;
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

/* Our own files live outside DJI's DCF tree (DCIM/nnnMEDIA): DJI's scanner took the number of our TGA_nnnn files and
 * reset its clip counter to 1 (2026-12-09). The folder and its parent are made on the card, never elsewhere. */
static int own_dir(void) {
    int d = open(q.own, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d >= 0 && !on_card(d)) { close(d); return -1; }
    if (d >= 0 || errno != ENOENT) return d;
    char path[TG_LIMIT_MAX_PATH];
    snprintf(path, sizeof path, "%s", q.own);
    char *leaf = strrchr(path, '/');
    if (!leaf || leaf == path) return -1;
    *leaf++ = 0;
    char *mid = strrchr(path, '/');
    if (!mid) return -1;
    *mid++ = 0;
    const int card = open(path[0] ? path : "/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    const int parent = on_card(card) ? subdir(card, mid) : -1;
    d = parent >= 0 ? subdir(parent, leaf) : -1;
    if (card >= 0) close(card);
    if (parent >= 0) close(parent);
    return d;
}

/* q.own as seen from q.path, for a sidecar beside DJI's clip that names a file in our folder */
static void relative(char *out, size_t n, const char *from, const char *to) {
    size_t common = 0;
    for (size_t i = 0; from[i] && from[i] == to[i]; i++)
        if (from[i] == '/') common = i + 1;
    size_t k = 0;
    out[0] = 0;
    for (const char *p = from + common; *p; p++)
        if ((p == from + common || p[-1] == '/') && *p != '/' && k + 4 < n) k += (size_t)snprintf(out + k, n - k, "../");
    snprintf(out + k, n - k, "%s/", to + common);
}

static void marker(struct take *t) {
    char marker[40], iso[32], text[256];
    snprintf(marker, sizeof marker, "%.*s.TG.TXT", (int)strcspn(t->movie, "."), t->movie);
    t->side = create(t->dir, marker);
    if (t->side < 0) { perror("fields: create marker"); return; }
    stamp(iso, sizeof iso, t->wall, "%Y-%m-%dT%H:%M:%SZ");
    int n = snprintf(text, sizeof text, "tg=1\nlink=analog\nchannel=%.15s\nfreq_mhz=%d\nstart=%s\n%s=%s%s\n",
                     q.channel, q.mhz, iso, t->avc ? "video" : "fields", t->paired && t->spare >= 0 ? q.from_media : "", t->name);
    if (put(t->side, text, (size_t)n) < 0) perror("fields: write marker");
    if (t->lines && dprintf(t->side, "standard=%s\n", t->lines == 288 ? "PAL" : "NTSC") < 0) perror("fields: standard");
}

static int newest(int dir, char name[16], struct stat *st) {
    int scan = openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (scan < 0) return 0;
    DIR *d = fdopendir(scan);
    if (!d) { close(scan); return 0; }
    name[0] = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *s = e->d_name;
        if (strlen(s) != 12 || strncmp(s, "DJI_", 4) || strspn(s + 4, "0123456789") != 4 || strcmp(s + 8, ".MOV")) continue;
        struct stat v;
        if (fstatat(dir, s, &v, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISREG(v.st_mode)) continue;
        if (name[0] && (v.st_mtime < st->st_mtime || (v.st_mtime == st->st_mtime && strcmp(name, s) >= 0))) continue;
        memcpy(name, s, 13);
        *st = v;
    }
    closedir(d);
    return name[0] != 0;
}

static void pair(struct take *t) {
    char dst[32];
    snprintf(dst, sizeof dst, "%.8s.TG.FLD", t->movie);
    if (syscall(SYS_renameat2, t->spare, t->name, t->dir, dst, RENAME_NOREPLACE) == 0) {
        snprintf(t->name, sizeof t->name, "%s", dst);
        close(t->spare);
        t->spare = -1;
    } else perror("fields: keeping standalone filename");
    t->paired = 1;
    t->growth = micros(CLOCK_MONOTONIC);
    marker(t);
}

static int ring_get(void) {
    if (q.slots) return 0;
    const int fd = (int)syscall(SYS_memfd_create, "analog-fields", MFD_CLOEXEC);
    void *m = fd >= 0 && ftruncate(fd, (off_t)RING_BYTES) == 0 ? mmap(NULL, RING_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    if (m == MAP_FAILED) { if (fd >= 0) close(fd); return -1; }
    pthread_mutex_lock(&q.lock);
    q.ring = fd;
    q.slots = m;
    q.head = q.tail = q.base = 0;
    pthread_mutex_unlock(&q.lock);
    return 0;
}

static void ring_drop(void) {
    pthread_mutex_lock(&q.lock);
    uint8_t *m = q.slots;
    const int fd = q.ring;
    q.slots = NULL;
    q.ring = -1;
    q.preroll = q.accept = 0;
    pthread_mutex_unlock(&q.lock);
    if (m) munmap(m, RING_BYTES);
    if (fd >= 0) close(fd);
}

/* It loads DJI's libraries and opens the encoder for the picture's standard, then waits for a take's file */
static int standby_spawn(unsigned lines) {
    int sv[2];
    if (q.ring < 0 || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) return -1;
    char a[6][16];
    snprintf(a[0], sizeof a[0], "%d", q.ring);
    snprintf(a[1], sizeof a[1], "%d", sv[1]);
    snprintf(a[2], sizeof a[2], "%d", TG_LIMIT_ANALOG_REC_RING);
    snprintf(a[3], sizeof a[3], "%d", TG_LIMIT_ANALOG_REC_AVC_KBPS);
    snprintf(a[4], sizeof a[4], "%u", lines);
    snprintf(a[5], sizeof a[5], "%d", TG_LIMIT_ANALOG_REC_AVC_WARM);
    char *argv[] = { "analog_view", "encode", a[0], a[1], a[2], a[3], a[4], a[5], NULL };
    const pid_t parent = getpid();
    const int ring = q.ring;
    const pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(127);
        fcntl(ring, F_SETFD, 0); fcntl(sv[1], F_SETFD, 0);
        execv("/proc/self/exe", argv);
        _exit(127);
    }
    close(sv[1]);
    if (pid < 0) { close(sv[0]); return -1; }
    S = (typeof(S)){ .pid = pid, .sock = sv[0], .lines = lines };
    return 0;
}

static void standby_stop(void) {
    if (!S.pid) return;
    close(S.sock);
    const uint64_t until = micros(CLOCK_MONOTONIC) + TG_LIMIT_ANALOG_REC_AVC_STOP_MS * 1000ull;
    while (waitpid(S.pid, NULL, WNOHANG) == 0) {
        if (micros(CLOCK_MONOTONIC) > until) { kill(S.pid, SIGKILL); waitpid(S.pid, NULL, 0); break; }
        usleep(10000);
    }
    S = (typeof(S)){ .sock = -1, .retry = S.retry };
}

/* Between takes: the ring and the encoder's process follow the selected recording and the picture's standard */
static void standby_step(void) {
    pthread_mutex_lock(&q.lock);
    const int armed = q.armed;
    const unsigned lines = q.lines ? q.lines : 240;
    pthread_mutex_unlock(&q.lock);
    if (S.pid && waitpid(S.pid, NULL, WNOHANG) != 0) {
        fprintf(stderr, "fields: the waiting encoder ended; again in %d s\n", STANDBY_RETRY_S);
        close(S.sock);
        S = (typeof(S)){ .sock = -1, .retry = micros(CLOCK_MONOTONIC) + STANDBY_RETRY_S * 1000000ull };
    }
    if (S.pid && (armed != FIELDREC_AVC || S.lines != lines)) standby_stop();
    if (!armed) { ring_drop(); return; }
    if (!q.slots && ring_get() == 0) {
        pthread_mutex_lock(&q.lock);
        q.preroll = 1;
        pthread_mutex_unlock(&q.lock);
    }
    if (armed == FIELDREC_AVC && !S.pid && micros(CLOCK_MONOTONIC) >= S.retry && standby_spawn(lines) < 0)
        S.retry = micros(CLOCK_MONOTONIC) + STANDBY_RETRY_S * 1000000ull;
}

/* The take's file to the encoder's process: from then it encodes what the ring holds */
static int encoder(struct take *t) {
    if (!S.pid && standby_spawn(q.lines ? q.lines : 240) < 0) return -1;
    t->encoder = S.pid;
    t->sock = S.sock;
    S = (typeof(S)){ .sock = -1 };
    char buf[CMSG_SPACE(sizeof(int))] = { 0 };
    const uint32_t go = HWENC_GO;
    struct iovec v = { (void *)&go, sizeof go };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = buf, .msg_controllen = sizeof buf };
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &t->fd, sizeof(int));
    if (sendmsg(t->sock, &m, MSG_NOSIGNAL) != sizeof go) return -1;
    fcntl(t->sock, F_SETFL, O_NONBLOCK);
    return 0;
}

/* Our own takes have a prefix of their own: DJI numbers its clips from a counter of its own and gave its next MOV
 * the number of our MP4 (2026-12-09) */
static int own_file(struct take *t) {
    int scan = openat(t->dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (scan < 0) return -1;
    DIR *d = fdopendir(scan);
    if (!d) { close(scan); return -1; }
    int last = 0;
    struct dirent *e;
    errno = 0;
    while ((e = readdir(d))) {
        const char *s = e->d_name;
        if (strncasecmp(s, "TAKE-", 5) || strspn(s + 5, "0123456789") != 4 || s[9] != '.') continue;
        int number = atoi(s + 5);
        if (number > last) last = number;
    }
    int err = errno;
    closedir(d);
    if (err) return -1;
    for (int i = last + 1; i <= 9999; i++) {
        snprintf(t->movie, sizeof t->movie, "TAKE-%04d", i);
        snprintf(t->name, sizeof t->name, "%s.%s", t->movie, t->avc ? "MP4" : "TG.FLD");
        t->fd = create(t->dir, t->name);
        if (t->fd >= 0 || errno != EEXIST) break;
    }
    return t->fd;
}

static int stock_file(struct take *t, int stale) {
    struct stat st;
    if (newest(t->dir, t->movie, &st)) t->size = st.st_size;
    if (stale && (!t->movie[0] || ((uint64_t)st.st_mtime + 1) * 1000000 + growth_ms * 1000 < t->wall)) return -1;
    char date[32];
    stamp(date, sizeof date, t->wall, "%Y%m%d-%H%M%S");
    if ((t->spare = own_dir()) < 0) return -1;
    for (int i = 0; i < 100; i++) {
        if (i) snprintf(t->name, sizeof t->name, "TG_%s-%d.FLD", date, i);
        else snprintf(t->name, sizeof t->name, "TG_%s.FLD", date);
        t->fd = create(t->spare, t->name);
        if (t->fd >= 0 || errno != EEXIST) break;
    }
    return t->fd;
}

static int fields_file(struct take *t) {
    fld_file_t h = { .version = FLD_VERSION, .width = FLD_W, .chroma_width = FLD_CHROMA_W,
                     .chroma_vsub = FLD_CHROMA_VSUB, .start_wall_us = t->wall, .start_mono_us = t->mono };
    memcpy(h.magic, FLD_MAGIC, sizeof h.magic);
    if (put(t->fd, &h, sizeof h) < 0) return -1;
    t->at = sizeof h;
    return 0;
}

/* An encoder that cannot start or ends before its first picture leaves the take to raw fields under the same
 * number: none of its fields has left the ring yet */
static int fall_back(struct take *t) {
    if (t->encoder > 0) { kill(t->encoder, SIGKILL); waitpid(t->encoder, NULL, 0); t->encoder = 0; }
    if (t->sock >= 0) { close(t->sock); t->sock = -1; }
    fprintf(stderr, "fields: %s: the encoder did not start, recording raw fields\n", t->name);
    close(t->fd);
    unlinkat(t->dir, t->name, 0);
    t->avc = 0;
    snprintf(t->name, sizeof t->name, "%s.TG.FLD", t->movie);
    if ((t->fd = create(t->dir, t->name)) < 0 || fields_file(t) < 0) return -1;
    if (t->side >= 0) {
        char side[40];
        snprintf(side, sizeof side, "%s.TG.TXT", t->movie);
        close(t->side);
        unlinkat(t->dir, side, 0);
        marker(t);
    }
    t->sent = q.tail;
    __atomic_store_n(&q.fallback, 1, __ATOMIC_RELAXED);
    return 0;
}

static int start(struct take *t, int stale) {
    t->dir = t->own ? own_dir() : open(q.path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (!on_card(t->dir) || !enough_space(t->dir)) return -1;
    const uint64_t wall = micros(CLOCK_REALTIME), mono = micros(CLOCK_MONOTONIC);
    /* one moment on both clocks: the press, when the request names it */
    t->mono = t->press && t->press <= mono && mono - t->press < 10000000 ? t->press : mono;
    t->wall = wall - (mono - t->mono);
    t->synced = mono;
    if ((t->own ? own_file(t) : stock_file(t, stale)) < 0 || ring_get() < 0) return -1;
    pthread_mutex_lock(&q.lock);
    q.preroll = 0;
    while (q.tail != q.head && ((fld_field_t *)(q.slots + (q.tail % TG_LIMIT_ANALOG_REC_RING) * FLD_SLOT_BYTES))->t_us < t->mono)
        q.tail++;
    q.base = t->sent = q.tail;
    q.dropped = 0;
    q.peak = q.head - q.tail;
    q.since = t->mono;
    q.accept = 1;
    pthread_mutex_unlock(&q.lock);
    __atomic_store_n(&q.fallback, 0, __ATOMIC_RELAXED);
    if (t->avc && encoder(t) < 0 && fall_back(t) < 0) return -1;
    if (!t->avc && t->at == 0 && fields_file(t) < 0) return -1;
    if (t->own) marker(t);
    return 0;
}

static const char *check_card(struct take *t) {
    const uint64_t now = micros(CLOCK_MONOTONIC);
    if (now - t->synced >= TG_LIMIT_ANALOG_REC_SYNC_S * 1000000) {
        if (fdatasync(t->fd) < 0 || !enough_space(t->dir)) return "card full or inaccessible";
        t->synced = now;
    }
    if (t->own) return NULL;
    struct stat st;
    if (t->paired) {
        if (fstatat(t->dir, t->movie, &st, AT_SYMLINK_NOFOLLOW) < 0) return "DJI clip gone";
        if (st.st_size != t->size) { t->size = st.st_size; t->growth = now; }
        return now - t->growth > growth_ms * 1000 ? "DJI clip stopped growing" : NULL;
    }
    char name[16];
    if (newest(t->dir, name, &st) && (strcmp(name, t->movie) ? ((uint64_t)st.st_mtime + 2) * 1000000 >= t->wall : st.st_size > t->size)) {
        strcpy(t->movie, name);
        t->size = st.st_size;
        pair(t);
    }
    return !t->paired && now - t->mono > name_ms * 1000 ? "no active DJI clip" : NULL;
}

/* Writeback starts as each field is written and the file's pages leave the cache a few MB later: with up to two
 * seconds of fields dirty, the periodic sync and the kernel's dirty limit (about 19 MB) held the writer for over
 * 100 ms at a time, and the fields evicted DJI's pages. */
#define FLUSH_LAG ((off_t)TG_LIMIT_ANALOG_REC_FLUSH_LAG_MB << 20)
static int behind(struct take *t, size_t n) {
    if (sync_file_range(t->fd, t->at, (off_t)n, SYNC_FILE_RANGE_WRITE) < 0) return -1;
    t->at += (off_t)n;
    if (t->at - t->flushed <= FLUSH_LAG) return 0;
    const off_t len = t->at - FLUSH_LAG - t->flushed;
    if (sync_file_range(t->fd, t->flushed, len, SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER) < 0)
        return -1;
    posix_fadvise(t->fd, t->flushed, len, POSIX_FADV_DONTNEED);
    t->flushed += len;
    return 0;
}

static const char *standard(struct take *t, const fld_field_t *h) {
    if (t->lines && h->lines != (unsigned)t->lines) return "video standard changed";
    if (!t->lines && t->side >= 0 && dprintf(t->side, "standard=%s\n", h->lines == 288 ? "PAL" : "NTSC") < 0)
        perror("fields: standard");
    t->lines = h->lines;
    return NULL;
}

/* Slots come back in order once their field is in an encoder buffer */
static const char *take_back(struct take *t) {
    uint32_t back;
    for (;;) {
        const ssize_t n = recv(t->sock, &back, sizeof back, 0);
        if (n < 0 && errno == EAGAIN) return NULL;
        const int gone = n == 0 || (n < 0 && errno != EAGAIN);
        if (gone && q.tail == q.base && t->own) return fall_back(t) < 0 ? "encoder stopped, raw fields failed" : NULL;
        if (n != sizeof back || q.tail == t->sent || back != q.tail % TG_LIMIT_ANALOG_REC_RING) return "encoder stopped";
        pthread_mutex_lock(&q.lock);
        q.tail++;
        pthread_mutex_unlock(&q.lock);
    }
}

static const char *hand_over(struct take *t, uint8_t *slots, unsigned end) {
    for (; t->sent != end; t->sent++) {
        const char *why = standard(t, (void *)(slots + (t->sent % TG_LIMIT_ANALOG_REC_RING) * FLD_SLOT_BYTES));
        if (why) return why;
        const uint32_t slot = t->sent % TG_LIMIT_ANALOG_REC_RING;
        const ssize_t n = send(t->sock, &slot, sizeof slot, MSG_NOSIGNAL);
        if (n < 0 && errno == EAGAIN) break;
        if (n != sizeof slot) return take_back(t);
    }
    return take_back(t);
}

static const char *drain(struct take *t, uint8_t *slots, unsigned end) {
#ifdef FIELD_REC_TEST
    pthread_mutex_lock(&stall); pthread_mutex_unlock(&stall);
#endif
    if (t->avc) {
        const char *why = hand_over(t, slots, end);
        if (why || t->avc) return why;
    }
    while (q.tail != end) {
        fld_field_t *h = (void *)(slots + (q.tail % TG_LIMIT_ANALOG_REC_RING) * FLD_SLOT_BYTES);
        const char *why = standard(t, h);
        if (why) return why;
        const size_t n = sizeof *h + FLD_W * h->lines * 3 / 2;
        if (put(t->fd, h, n) < 0 || behind(t, n) < 0) return "field write failed";
        pthread_mutex_lock(&q.lock);
        q.tail++;
        pthread_mutex_unlock(&q.lock);
    }
    return NULL;
}

static const char *stop_encoder(struct take *t, uint8_t *slots, unsigned end) {
    const char *why = NULL;
    const uint64_t until = micros(CLOCK_MONOTONIC) + (TG_LIMIT_ANALOG_REC_AVC_STOP_MS + 1000) * 1000ull;
    while (!why && t->sent != end && micros(CLOCK_MONOTONIC) < until) {
        why = hand_over(t, slots, end);
        struct pollfd p = { t->sock, POLLIN | POLLOUT, 0 };
        if (!why && t->sent != end) poll(&p, 1, 20);
    }
    if (!t->avc) return why;
    shutdown(t->sock, SHUT_WR);
    int status = 0;
    for (;;) {
        const pid_t r = waitpid(t->encoder, &status, WNOHANG);
        if (r == t->encoder) break;
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return "encoder wait failed";
        if (micros(CLOCK_MONOTONIC) > until) {
            kill(t->encoder, SIGKILL);
            waitpid(t->encoder, &status, 0);
            return "encoder did not stop";
        }
        if (!why) take_back(t);
        usleep(10000);
    }
    if (!why) take_back(t);
    t->encoder = 0;
    if (!WIFEXITED(status) || WEXITSTATUS(status)) return "encoder failed";
    return !why && q.tail != end ? "encoder did not drain" : why;
}

static void finish(struct take *t, const char *why, int flush) {
    pthread_mutex_lock(&q.lock);
    uint8_t *slots = q.accept ? q.slots : NULL;
    const unsigned end = q.head;
    q.accept = 0;
    pthread_mutex_unlock(&q.lock);
    if (slots && flush) {
        const char *failure = drain(t, slots, end);
        if (failure) why = failure;
    }
    if (t->encoder > 0) {
        const char *failure = stop_encoder(t, slots, flush && !strcmp(why, "request ended") ? end : t->sent);
        if (failure && !strcmp(why, "request ended")) why = failure;
    }
    if (t->sock >= 0) close(t->sock);
    if (t->fd >= 0) {
        if (fdatasync(t->fd) < 0) perror("fields: final sync");
        if (close(t->fd) < 0) perror("fields: close");
    }
    if (t->side >= 0) {
        char iso[32];
        stamp(iso, sizeof iso, micros(CLOCK_REALTIME), "%Y-%m-%dT%H:%M:%SZ");
        if (dprintf(t->side, "end=%s\n", iso) < 0 || fdatasync(t->side) < 0) perror("fields: end marker");
        close(t->side);
    }
    if (t->dir >= 0) close(t->dir);
    if (t->spare >= 0) close(t->spare);
    pthread_mutex_lock(&q.lock);
    fprintf(stderr, "fields: %s: %s, %u written, %u dropped, ring peak %u of %d\n", t->name, why, slots ? q.tail - q.base : 0,
            slots ? q.dropped : 0, slots ? q.peak : 0, TG_LIMIT_ANALOG_REC_RING);
    if (slots && q.tail != q.base && t->first_us) {
        const fld_field_t *last = (void *)(slots + ((q.tail - 1) % TG_LIMIT_ANALOG_REC_RING) * FLD_SLOT_BYTES);
        fprintf(stderr, "fields: %s: from the press, the first field at %.1f ms, the last at %.3f s\n", t->name,
                ((double)t->first_us - (double)t->mono) / 1000, ((double)last->t_us - (double)t->mono) / 1e6);
    }
    q.tail = q.head;
    q.preroll = q.armed && q.slots;
    pthread_mutex_unlock(&q.lock);
    __atomic_store_n(&q.fallback, 0, __ATOMIC_RELAXED);
}

/* "avc=1 <press>\n", "raw=1 <press>\n" (record.c; the press in CLOCK_MONOTONIC microseconds), or "fields=1\n" */
static int parse_request(const char *text, ssize_t n, int *own, int *avc, uint64_t *press) {
    *own = *avc = 0;
    *press = 0;
    if (n == 9 && !memcmp(text, "fields=1\n", 9)) return 1;
    if (n < 6 || text[n - 1] != '\n' || (text[4] != '1' && text[4] != '2') || (memcmp(text, "avc=", 4) && memcmp(text, "raw=", 4)))
        return 0;
    if (text[5] == ' ') *press = strtoull(text + 6, NULL, 10);
    *own = 1;
    *avc = text[0] == 'a';
    return text[5] == ' ' || n == 6;
}

static void *writer(void *unused) {
    (void)unused;
    struct take t;
    int active = 0, request = -1, confirmed = 0;
    struct stat current = {0};
    uint64_t polled = 0;
    /* At nice 0 among DJI's threads it waited for a core for most of each second and the ring overflowed while a
     * Screen Cast ran (docs: mods/analog/README.md, Full-rate recording) */
    if (setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -20) < 0) perror("fields: writer priority");
    for (;;) {
        pthread_mutex_lock(&q.lock);
        if (active && q.head == q.tail && !q.quit) {
            const uint64_t at = polled + POLL_MS * 1000;
            const struct timespec ts = { (time_t)(at / 1000000), (long)(at % 1000000) * 1000 };
            pthread_cond_timedwait(&q.more, &q.lock, &ts);
        }
        const int quit = q.quit;
        const unsigned end = q.head;
        pthread_mutex_unlock(&q.lock);
        const uint64_t now = micros(CLOCK_MONOTONIC);
        const int check = quit || now - polled >= (active ? POLL_MS : REQUEST_MS) * 1000;
        if (check) {
            polled = now;
            struct stat st;
            int want = !quit && stat(q.request, &st) == 0 && S_ISREG(st.st_mode);
            /* a '!' after our own request ends the take */
            if (want && active && t.own && current.st_ino == st.st_ino && current.st_dev == st.st_dev && st.st_size != current.st_size) want = 0;
            if (request >= 0 && (!want || current.st_ino != st.st_ino || current.st_dev != st.st_dev)) {
                if (active) finish(&t, "request ended", 1);
                close(request);
                request = -1;
                active = 0;
            }
            if (quit) break;
            if (!active) standby_step();
            if (want && request < 0) {
                request = open(q.request, O_RDWR | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
                char text[48];
                const ssize_t n = request >= 0 && fstat(request, &current) == 0 ? read(request, text, sizeof text) : -1;
                int own, avc;
                uint64_t press;
                if (parse_request(text, n, &own, &avc, &press)) {
                    if (own) {
                        if (flock(request, LOCK_EX | LOCK_NB) < 0) continue;
                        if (stat(q.request, &st) < 0 || st.st_size != current.st_size || current.st_ino != st.st_ino || current.st_dev != st.st_dev) {
                            flock(request, LOCK_UN);
                            continue;
                        }
                    }
                    confirmed = 0;
                    t = (struct take){ .dir = -1, .spare = -1, .fd = -1, .side = -1, .sock = -1, .own = own, .avc = avc, .press = press };
                    active = start(&t, ((uint64_t)current.st_mtime + 1) * 1000000 + name_ms * 1000 < micros(CLOCK_REALTIME)) == 0;
                    if (!active) {
                        finish(&t, "could not start", 0);
                        if (t.own) {
                            if (pwrite(request, "0", 1, 4) < 0) perror("fields: refuse");
                            flock(request, LOCK_UN);
                        }
                    }
                }
                continue;
            }
        }
        if (active) {
            if (!t.first_us && end != q.base) t.first_us = ((fld_field_t *)(q.slots + (q.base % TG_LIMIT_ANALOG_REC_RING) * FLD_SLOT_BYTES))->t_us;
            const char *why = drain(&t, q.slots, end);
            if (!why && check) why = check_card(&t);
            if (!why && t.own && end != q.base && !confirmed) {
                if (pwrite(request, "2", 1, 4) == 1) confirmed = 1;
                else why = "could not confirm recording";
            }
            if (why) {
                if (t.own && pwrite(request, "0", 1, 4) < 0) perror("fields: end");
                finish(&t, why, 0); active = 0;
                if (t.own) flock(request, LOCK_UN);
            }
            if (active && t.avc && q.tail != end && t.sent == end) {
                struct pollfd p = { t.sock, POLLIN, 0 };
                poll(&p, 1, 4);
            }
        } else usleep(REQUEST_MS * 1000);
    }
    standby_stop();
    ring_drop();
    return NULL;
}

void fieldrec_offer(const field_t *f, int clear) {
    if (f->h != 240 && f->h != 288) return;
    pthread_mutex_lock(&q.lock);
    q.lines = (unsigned)f->h;
    if (!q.slots || !(q.accept || q.preroll)) { pthread_mutex_unlock(&q.lock); return; }
    unsigned seq = q.seq++;
    if (q.head - q.tail == TG_LIMIT_ANALOG_REC_RING) {
        if (!q.preroll) { q.dropped++; pthread_mutex_unlock(&q.lock); return; }
        q.tail++;
    }
    fld_field_t *h = (void *)(q.slots + (q.head % TG_LIMIT_ANALOG_REC_RING) * FLD_SLOT_BYTES);
    *h = (fld_field_t){ .magic = FLD_FIELD_MAGIC, .seq = seq, .lines = f->h, .t_us = f->t_us,
                        .flags = (f->lower ? FLD_FLAG_LOWER : 0) | (clear ? FLD_FLAG_CLEAR : 0) };
    uint8_t *p = (void *)(h + 1);
    memcpy(p, f->y, f->h * FLD_W);
    p += f->h * FLD_W;
    for (int l = 0; l < f->h; l++) h->torn += f->noise[l] >= BURST_BEGIN;
    for (int plane = 0; plane < 2; plane++)
        for (int l = 0; l < f->h; l += 2)
            for (int x = 0; x < FLD_CHROMA_W; x++)
                *p++ = (f->c[plane][l][x] + f->c[plane][l+1][x] + 1) >> 1;
    q.head++;
    if (!q.preroll && q.head - q.tail > q.peak) q.peak = q.head - q.tail;
    if (!q.preroll) pthread_cond_signal(&q.more);
    pthread_mutex_unlock(&q.lock);
}

void fieldrec_arm(int mode) {
    pthread_mutex_lock(&q.lock);
    q.armed = mode;
    pthread_mutex_unlock(&q.lock);
}

int fieldrec_open(const char *ctl, const char *dir, const char *own, const char *channel, int mhz) {
    if (strlen(ctl) >= sizeof q.request || strlen(dir) >= sizeof q.path || strlen(own) >= sizeof q.own) return -1;
    strcpy(q.request, ctl); strcpy(q.path, dir); strcpy(q.own, own);
    relative(q.from_media, sizeof q.from_media, dir, own);
    snprintf(q.channel, sizeof q.channel, "%s", channel);
    q.mhz = mhz; q.quit = 0;
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&q.more, &a);
    pthread_condattr_destroy(&a);
    q.started = pthread_create(&q.thread, NULL, writer, NULL) == 0;
    return q.started ? 0 : -1;
}

void fieldrec_close(void) {
    if (!q.started) return;
    pthread_mutex_lock(&q.lock);
    q.quit = 1;
    pthread_cond_signal(&q.more);
    pthread_mutex_unlock(&q.lock);
    pthread_join(q.thread, NULL);
    pthread_cond_destroy(&q.more);
    q.started = 0;
}
