// The fields writer on the host: the file's headers and planes, the chroma pairs, the counter, the sidecar, and
// what ends a recording (the request file gone, DJI's clip gone, a full ring). Built with -DFIELD_REC_TEST, which
// adds a gate that makes the writer fall behind and waits short enough for a test.
// Run: pnpm test (or tsx --test mods/analog/test/fieldrec.test.ts)
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "fieldrec.h"
#include "tg_contract.h"
#include "tg_analog_contract.h"

extern void fieldrec_test_stall(int on);
extern void fieldrec_test_waits(unsigned name_ms, unsigned growth_ms);
extern void fieldrec_test_part(long long bytes);

static char g_card[300], g_dcim[320], g_dir[400], g_own[400];
static int g_failures;
static int full, unmounted, short_write, fat32;

int __wrap_fstatfs(int fd, struct statfs *fs) {
    (void)fd;
    *fs = (struct statfs){ .f_type = unmounted ? 0xef53 : fat32 ? 0x4d44 : 0x2011bab0 };
    return 0;
}

int __wrap_fstatvfs(int fd, struct statvfs *v) {
    (void)fd;
    *v = (struct statvfs){ .f_frsize = 4096, .f_bavail = full ? 16 : 1000000 };
    return 0;
}

extern ssize_t __real_write(int, const void *, size_t);
ssize_t __wrap_write(int fd, const void *p, size_t n) {
    if (short_write == 1 && n > 200000) { short_write = 2; return __real_write(fd, p, 100); }
    if (short_write == 2) { short_write = 0; errno = EIO; return -1; }
    return __real_write(fd, p, n);
}

static int side_syncs;
extern int __real_fdatasync(int);
int __wrap_fdatasync(int fd) {
    char link[64], path[512];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const ssize_t n = readlink(link, path, sizeof path - 1);
    if (n > 7 && !memcmp(path + n - 7, ".TG.TXT", 7)) __atomic_add_fetch(&side_syncs, 1, __ATOMIC_RELAXED);
    return __real_fdatasync(fd);
}

static long long waited_to, dropped_to;
extern int __real_sync_file_range(int, off_t, off_t, unsigned);
int __wrap_sync_file_range(int fd, off_t at, off_t n, unsigned flags) {
    if (flags & SYNC_FILE_RANGE_WAIT_AFTER && at + n > waited_to) waited_to = at + n;
    return __real_sync_file_range(fd, at, n, flags);
}
extern int __real_posix_fadvise(int, off_t, off_t, int);
int __wrap_posix_fadvise(int fd, off_t at, off_t n, int advice) {
    if (advice == POSIX_FADV_DONTNEED && at + n > dropped_to) dropped_to = at + n;
    return __real_posix_fadvise(fd, at, n, advice);
}

#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            printf("FAIL line %d: ", __LINE__);           \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
            g_failures++;                                 \
        }                                                 \
    } while (0)

static void path_of(char *out, size_t n, const char *name) { snprintf(out, n, "%s/%s", g_dir, name); }
static void own_of(char *out, size_t n, const char *name) { snprintf(out, n, "%s/%s", g_own, name); }
static void card_of(char *out, size_t n, const char *name) { snprintf(out, n, "%s/%s", g_card, name); }

static int put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    const int k = fputs(text, f) >= 0 ? 0 : -1;
    return fclose(f) == 0 ? k : -1;
}

static char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long k = ftell(f);
    rewind(f);
    char *b = calloc(1, (size_t)k + 1);
    if (!b || fread(b, 1, (size_t)k, f) != (size_t)k) { free(b); fclose(f); return NULL; }
    fclose(f);
    *n = (size_t)k;
    return b;
}

/* A DJI clip of `size` bytes, made `age_s` seconds ago; a name with a leading '+' goes to our own folder */
static void mov(const char *name, unsigned size, int age_s) {
    char p[500];
    if (name[0] == '+') { mkdir(g_card, 0755); snprintf(p, sizeof p, "%s/TINKERGLASS", g_card); mkdir(p, 0755); mkdir(g_own, 0755); own_of(p, sizeof p, name + 1); }
    else path_of(p, sizeof p, name);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { printf("FAIL: %s: cannot create\n", p); g_failures++; return; }
    static char buf[4096];
    memset(buf, 'M', sizeof buf);
    for (unsigned left = size; left;) {
        const unsigned k = left < sizeof buf ? left : (unsigned)sizeof buf;
        if (write(fd, buf, k) != (ssize_t)k) break;
        left -= k;
    }
    close(fd);
    if (age_s) {
        struct timeval tv[2];
        const time_t t = time(NULL) - age_s;
        tv[0].tv_sec = tv[1].tv_sec = t;
        tv[0].tv_usec = tv[1].tv_usec = 0;
        utimes(p, tv);
    }
}

static const char *key(const char *text, const char *k, char *out, size_t n) {
    out[0] = 0;
    for (const char *p = text; p && *p; ) {
        const char *eol = strchr(p, '\n');
        const size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const size_t kl = strlen(k);
        if (len > kl && !memcmp(p, k, kl) && p[kl] == '=') snprintf(out, n, "%.*s", (int)(len - kl - 1), p + kl + 1);
        p = eol ? eol + 1 : NULL;
    }
    return out;
}

/* Entries of the folder with this suffix, into names[]; the count */
static int listing_in(const char *dir, const char *suffix, char names[][64], int max) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    const size_t sl = strlen(suffix);
    while (n < max && (e = readdir(d))) {
        const size_t l = strlen(e->d_name);
        if (e->d_name[0] != '.' && l > sl && !strcmp(e->d_name + l - sl, suffix)) snprintf(names[n++], 64, "%.63s", e->d_name);
    }
    closedir(d);
    return n;
}
static int listing(const char *suffix, char names[][64], int max) { return listing_in(g_dir, suffix, names, max); }

typedef int (*until_t)(void);

static int wait_ms(until_t done, int ms) {
    for (int i = 0; i < ms; i += 10) {
        if (done()) return 0;
        usleep(10000);
    }
    return done() ? 0 : -1;
}

static int recording(void) { fieldrec_stats_t s; fieldrec_stats(&s); return s.recording; }
static int named(void) { char p[500]; path_of(p, sizeof p, "DJI_1757.TG.FLD"); return access(p, R_OK) == 0; }

static int marked(void) {
    char p[500]; size_t n;
    path_of(p, sizeof p, "DJI_1757.TG.TXT");
    char *s = slurp(p, &n);
    int ready = s && strstr(s, "fields=DJI_1757.TG.FLD\n");
    free(s);
    return ready;
}

static int stopped(void) {
    fieldrec_stats_t s;
    fieldrec_stats(&s);
    return !s.recording;
}

/* A field with each pixel its own value, so a plane written in the wrong place shows */
static void field_fill(field_t *f, int i, int lines) {
    memset(f, 0, sizeof *f);
    f->h = lines;
    f->lower = i & 1;
    f->t_us = 1000000u + (uint64_t)i * 16683u;
    for (int l = 0; l < lines; l++) {
        for (int x = 0; x < FIELD_W; x++) f->y[l][x] = (unsigned char)(l + x + i);
        for (int x = 0; x < FIELD_W / 2; x++) {
            f->c[0][l][x] = (unsigned char)(l * 7 + (i & 1));        /* the pairs differ: the mean is a real one */
            f->c[1][l][x] = (unsigned char)(255 - l * 3 - (i & 1));
        }
        f->noise[l] = (unsigned char)(l < 3 ? 9 : 0);
    }
}

static void open_with_ctl(int fields) {
    char ctl[500];
    card_of(ctl, sizeof ctl, "record");
    put(ctl, fields ? "fields=1\n" : "fields=0\n");
    if (fieldrec_open(ctl, g_dcim, g_own, "R2", 5695) != 0) { printf("FAIL: fieldrec_open\n"); g_failures++; }
}

static void scenario_collision(void) {
    char p[500];
    size_t n = 0;
    path_of(p, sizeof p, "DJI_1757.TG.TXT");
    put(p, "keep this marker");
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "start");
    mov("DJI_1757.MOV", 100, 0);
    CHECK(wait_ms(named, 2000) == 0, "pairing");
    fieldrec_close();
    char *s = slurp(p, &n);
    CHECK(s && !strcmp(s, "keep this marker"), "existing marker changed");
    free(s);
}

static void scenario_taken(void) {
    char p[500], marker[500], names[3][64]; size_t n = 0;
    path_of(p, sizeof p, "DJI_1757.TG.FLD");
    put(p, "original");
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "start");
    mov("DJI_1757.MOV", 100, 0);
    path_of(marker, sizeof marker, "DJI_1757.TG.TXT");
    for (int i = 0; i < 200 && access(marker, F_OK) != 0; i++) usleep(10000);
    fieldrec_close();
    char *s = slurp(p, &n);
    CHECK(s && !strcmp(s, "original"), "existing data changed");
    free(s);
    CHECK(listing(".FLD", names, 3) == 1 && listing_in(g_own, ".FLD", names, 3) == 1, "standalone data missing");
    s = slurp(marker, &n);
    CHECK(s && strstr(s, "fields=../../TINKERGLASS/ANALOG/TG_"), "marker did not name the standalone data: %s", s ? s : "");
    free(s);
}

static void no_start(void) {
    char names[1][64];
    open_with_ctl(1);
    CHECK(wait_ms(recording, 350) < 0, "unexpected recording");
    fieldrec_close();
    CHECK(listing(".FLD", names, 1) == 0 && listing_in(g_own, ".FLD", names, 1) == 0, "a fields file was created");
    char p[500];
    card_of(p, sizeof p, "TINKERGLASS");
    CHECK(access(p, F_OK) < 0, "a folder was made for a take that did not start");
}

static void scenario_full(void) { full = 1; no_start(); }
static void scenario_unmounted(void) { unmounted = 1; no_start(); }
static void scenario_ioerror(void) {
    char names[1][64], path[500];
    short_write = 1;
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "no recording");
    field_t f;
    field_fill(&f, 0, 240);
    fieldrec_offer(&f, 1); fieldrec_offer(&f, 1);
    CHECK(wait_ms(stopped, 2000) == 0, "continued after I/O error");
    fieldrec_close();
    if (listing_in(g_own, ".FLD", names, 1) != 1) { CHECK(0, "missing fields file"); return; }
    own_of(path, sizeof path, names[0]);
    struct stat st;
    CHECK(stat(path, &st) == 0 && st.st_size == sizeof(fld_file_t) + 100, "wrote after a partial failed field");
}

static void scenario_layout(void) {
    CHECK(sizeof(fld_file_t) == 56, "file header is %zu bytes", sizeof(fld_file_t));
    CHECK(sizeof(fld_field_t) == 32, "field header is %zu bytes", sizeof(fld_field_t));
    CHECK(FLD_SLOT_BYTES == 32 + 640 * 288 + 2 * 320 * 144, "a slot is %zu bytes", FLD_SLOT_BYTES);
}

static void scenario_record(void) {
    char ctl[500], p[500];
    size_t n = 0;
    mov("DJI_1756.MOV", 100, 60);           /* an old clip: not this recording's */
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "no recording started");

    field_t f;
    for (int i = 0; i < 5; i++) {
        field_fill(&f, i, 240);
        fieldrec_offer(&f, 1);
    }
    mov("DJI_1757.MOV", 1024, 0);           /* DJI's own clip, a second or so after the request */
    CHECK(wait_ms(named, 3000) == 0, "the fields file and sidecar did not join DJI_1757");

    path_of(p, sizeof p, "DJI_1757.TG.FLD");
    char *b = slurp(p, &n);
    CHECK(b != NULL, "%s: not readable", p);
    CHECK(n == sizeof(fld_file_t) + 5 * (sizeof(fld_field_t) + 230400), "incomplete recording");
    if (b && n == sizeof(fld_file_t) + 5 * (sizeof(fld_field_t) + 230400)) {
        const fld_file_t *h = (const fld_file_t *)b;
        CHECK(!memcmp(h->magic, FLD_MAGIC, sizeof h->magic), "magic");
        CHECK(h->version == 1 && h->width == 640 && h->chroma_width == 320 && h->chroma_vsub == 2,
              "header %u %u %u %u", h->version, h->width, h->chroma_width, h->chroma_vsub);
        CHECK(h->start_wall_us > 1700000000000000ull, "start wall %llu", (unsigned long long)h->start_wall_us);
        size_t off = sizeof *h;
        for (int i = 0; i < 5 && off + sizeof(fld_field_t) <= n; i++) {
            const fld_field_t *fh = (const fld_field_t *)(b + off);
            const unsigned char *y = (const unsigned char *)(b + off + sizeof *fh);
            const unsigned char *cb = y + 640 * 240, *cr = cb + 320 * 120;
            CHECK(fh->magic == FLD_FIELD_MAGIC, "field %d magic %08x", i, fh->magic);
            CHECK(fh->seq == (unsigned)i, "field %d seq %u", i, fh->seq);
            CHECK(fh->lines == 240 && fh->t_us == 1000000ull + (uint64_t)i * 16683ull, "field %d lines %u t %llu",
                  i, fh->lines, (unsigned long long)fh->t_us);
            CHECK(fh->flags == (unsigned)(FLD_FLAG_CLEAR | ((i & 1) ? FLD_FLAG_LOWER : 0)), "field %d flags %u", i, fh->flags);
            CHECK(fh->torn == 3, "field %d torn %u", i, fh->torn);
            CHECK(y[0] == (unsigned char)i && y[239 * 640 + 639] == (unsigned char)(239 + 639 + i), "field %d luma", i);
            for (unsigned j = 0; j < 120 && !g_failures; j++) {
                const unsigned char a1 = (unsigned char)(2 * j * 7 + (i & 1)), b1 = (unsigned char)((2 * j + 1) * 7 + (i & 1));
                const unsigned char a2 = (unsigned char)(255 - 2 * j * 3 - (i & 1)), b2 = (unsigned char)(255 - (2 * j + 1) * 3 - (i & 1));
                CHECK(cb[j * 320 + 7] == (unsigned char)((a1 + b1 + 1) >> 1) &&
                          cr[j * 320 + 7] == (unsigned char)((a2 + b2 + 1) >> 1),
                      "field %d chroma row %u: %u %u", i, j, cb[j * 320 + 7], cr[j * 320 + 7]);
            }
            off += sizeof *fh + 640 * 240 + 2 * 320 * 120;
        }
        CHECK(n == off, "%zu bytes, the fields end at %zu", n, off);
    }
    free(b);

    path_of(p, sizeof p, "DJI_1757.TG.TXT");
    CHECK(wait_ms(marked, 1000) == 0, "marker contents");
    size_t sn = 0;
    char *s = slurp(p, &sn);
    CHECK(s != NULL, "%s: not readable", p);
    if (s) {
        char v[80];
        CHECK(!strcmp(key(s, "tg", v, sizeof v), "1"), "tg=%s", v);
        CHECK(!strcmp(key(s, "link", v, sizeof v), "analog"), "link=%s", v);
        CHECK(!strcmp(key(s, "channel", v, sizeof v), "R2"), "channel=%s", v);
        CHECK(!strcmp(key(s, "freq_mhz", v, sizeof v), "5695"), "freq_mhz=%s", v);
        CHECK(!strcmp(key(s, "standard", v, sizeof v), "NTSC"), "standard=%s", v);
        CHECK(!strcmp(key(s, "fields", v, sizeof v), "DJI_1757.TG.FLD"), "fields=%s", v);
        CHECK(strlen(key(s, "start", v, sizeof v)) >= 20, "start=%s", v);
        CHECK(!key(s, "end", v, sizeof v)[0], "end before the stop: %s", v);
        free(s);
    }

    card_of(ctl, sizeof ctl, "record");
    unlink(ctl);
    CHECK(wait_ms(stopped, 3000) == 0, "still recording after the request went");
    fieldrec_close();
    s = slurp(p, &sn);
    CHECK(s != NULL, "%s: not readable after the stop", p);
    if (s) {
        char v[80];
        /* the end line ends where the ISO time ends: no key glued after it (seen on the goggles) */
        CHECK(strlen(key(s, "end", v, sizeof v)) == 20 && v[19] == 'Z', "end=%s", v);
        CHECK(!strcmp(key(s, "fields", v, sizeof v), "DJI_1757.TG.FLD"), "fields after the end: %s", v);
        free(s);
    }
    path_of(p, sizeof p, "DJI_1757.TG.FLD");
    struct stat st;
    CHECK(stat(p, &st) == 0 && (size_t)st.st_size == sizeof(fld_file_t) + 5 * (sizeof(fld_field_t) + 640 * 240 + 2 * 320 * 120),
          "the file is %ld bytes", (long)st.st_size);
}

static void scenario_drops(void) {
    char ctl[500], p[500];
    struct stat st;
    mov("DJI_1757.MOV", 4096, 0);
    fieldrec_test_stall(1);                 /* the card does not answer: the ring fills */
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "no recording started");
    field_t f;
    for (int i = 0; i < 40; i++) {
        field_fill(&f, i, 240);
        fieldrec_offer(&f, 1);
    }
    fieldrec_stats_t s;
    fieldrec_stats(&s);
    CHECK(s.dropped == 8, "dropped %u of 40", s.dropped);
    CHECK(s.ring_max == TG_LIMIT_ANALOG_REC_RING, "ring reached %u", s.ring_max);
    fieldrec_test_stall(0);
    for (int i = 0; i < 500; i++) {
        fieldrec_stats(&s);
        if (s.written == 32) break;
        usleep(10000);
    }
    CHECK(s.written == 32, "written %u", s.written);
    mov("DJI_1757.MOV", 8192, 0);
    CHECK(wait_ms(named, 2000) == 0, "a growing movie is paired");
    fieldrec_offer(&f, 1);
    card_of(ctl, sizeof ctl, "record");
    unlink(ctl);
    CHECK(wait_ms(stopped, 3000) == 0, "still recording");
    path_of(p, sizeof p, "DJI_1757.TG.FLD");
    fieldrec_close();
    size_t stride = sizeof(fld_field_t) + 640 * 240 * 3 / 2;
    CHECK(stat(p, &st) == 0 && (size_t)st.st_size == sizeof(fld_file_t) + 33 * stride, "33 fields");
    int fd = open(p, O_RDONLY);
    fld_field_t h;
    CHECK(fd >= 0 && pread(fd, &h, sizeof h, sizeof(fld_file_t) + 32 * stride) == sizeof h && h.seq == 40, "eight sequence holes");
    if (fd >= 0) close(fd);
}

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* A field is on its way to the card as soon as it arrives, not at the writer's next poll */
static void scenario_prompt(void) {
    mov("DJI_1757.MOV", 4096, 0);
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "no recording started");
    field_t f;
    field_fill(&f, 0, 240);
    int quick = 0;
    for (int i = 0; i < 10; i++) {
        usleep(30000);
        fieldrec_stats_t s;
        fieldrec_stats(&s);
        const unsigned before = s.written;
        const uint64_t t0 = now_us();
        fieldrec_offer(&f, 1);
        while (s.written == before && now_us() - t0 < 500000) { usleep(500); fieldrec_stats(&s); }
        quick += now_us() - t0 < 25000;
    }
    CHECK(quick >= 8, "%d of 10 fields written within 25 ms", quick);
}

/* Written fields reach the card and leave the page cache a few MB behind the newest */
static void scenario_behind(void) {
    mov("DJI_1757.MOV", 4096, 0);
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "no recording started");
    field_t f;
    field_fill(&f, 0, 240);
    fieldrec_stats_t s = {0};
    for (int i = 0; i < 40; i++) {
        fieldrec_offer(&f, 1);
        usleep(5000);
    }
    for (int i = 0; i < 300 && s.written < 40; i++) { usleep(10000); fieldrec_stats(&s); }
    CHECK(s.written == 40 && s.dropped == 0, "written %u, dropped %u", s.written, s.dropped);
    const long long end = (long long)sizeof(fld_file_t) + 40LL * (long long)(sizeof(fld_field_t) + 640 * 240 * 3 / 2);
    const long long lag = (long long)TG_LIMIT_ANALOG_REC_FLUSH_LAG_MB << 20;
    CHECK(waited_to == end - lag, "synced to %lld of %lld", waited_to, end);
    CHECK(dropped_to == waited_to, "dropped from the cache to %lld, synced to %lld", dropped_to, waited_to);
}

static void scenario_stale(void) {
    char ctl[500];
    struct timeval tv[2];
    const time_t t = time(NULL) - 30;
    tv[0].tv_sec = tv[1].tv_sec = t;
    tv[0].tv_usec = tv[1].tv_usec = 0;
    card_of(ctl, sizeof ctl, "record");
    put(ctl, "fields=1\n");
    utimes(ctl, tv);
    if (fieldrec_open(ctl, g_dcim, g_own, "R2", 5695) != 0) { printf("FAIL: fieldrec_open\n"); g_failures++; }
    usleep(600000);
    char names[1][64];
    CHECK(listing(".FLD", names, 1) == 0 && listing_in(g_own, ".FLD", names, 1) == 0, "stale request created a recording");
    CHECK(recording() == 0, "recording a request that is asked for no longer");
}

static void scenario_noname(void) {
    char ctl[500], p[500];
    char names[16][64] = {{0}};
    mov("DJI_1756.MOV", 100, 60);           /* DJI's clip never appears after it */
    fieldrec_test_waits(400, 2000);
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "no recording started");
    CHECK(wait_ms(stopped, 3000) == 0, "recording without a DJI clip");
    CHECK(listing(".TG.TXT", names, 16) == 0, "a sidecar without a clip");
    CHECK(listing_in(g_own, ".FLD", names, 16) == 1, "the fields file of its own is missing");
    if (names[0][0]) {
        own_of(p, sizeof p, names[0]);
        struct stat st;
        CHECK(stat(p, &st) == 0 && (size_t)st.st_size == sizeof(fld_file_t), "%s is %ld bytes", p, (long)st.st_size);
    }
    /* the request is still there, and refused: one log line, no second file */
    usleep(500000);
    CHECK(listing_in(g_own, ".FLD", names, 16) == 1, "a second recording without a request");
    card_of(ctl, sizeof ctl, "record");
    unlink(ctl);
    (void)p;
}

static void scenario_djistop(void) {
    char ctl[500], p[500];
    mov("DJI_1757.MOV", 1024, 0);           /* DJI's clip is already there, made just now */
    fieldrec_test_waits(2000, 600);
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "start");
    mov("DJI_1757.MOV", 2048, 0);
    CHECK(wait_ms(named, 3000) == 0, "the fields file did not join the clip that was already there");
    field_t f;
    for (int i = 0; i < 3; i++) {
        field_fill(&f, i, 240);
        fieldrec_offer(&f, 1);
    }
    CHECK(wait_ms(stopped, 3000) == 0, "recording on after DJI's clip stopped growing");
    fieldrec_close();
    path_of(p, sizeof p, "DJI_1757.TG.TXT");
    size_t n = 0;
    char *s = slurp(p, &n);
    CHECK(s != NULL, "%s: not readable", p);
    if (s) {
        char v[80];
        CHECK(key(s, "end", v, sizeof v)[0] != 0, "no end after DJI stopped");
        free(s);
    }
    card_of(ctl, sizeof ctl, "record");
    unlink(ctl);
}

static void scenario_restart(void) {
    /* the picture process restarted in the middle of DJI's recording: the request is old, but DJI's clip is
     * growing, so it is kept and the fields file still joins that clip */
    char ctl[500], p[500];
    struct timeval tv[2];
    const time_t t = time(NULL) - 30;
    tv[0].tv_sec = tv[1].tv_sec = t;
    tv[0].tv_usec = tv[1].tv_usec = 0;
    mov("DJI_1757.MOV", 8192, 0);           /* modified just now: DJI is recording */
    card_of(ctl, sizeof ctl, "record");
    put(ctl, "fields=1\n");
    utimes(ctl, tv);
    fieldrec_test_waits(2000, 5000);
    fieldrec_open(ctl, g_dcim, g_own, "R2", 5695);
    CHECK(wait_ms(recording, 2000) == 0, "no recording restarted");
    mov("DJI_1757.MOV", 16384, 0);
    CHECK(wait_ms(named, 3000) == 0, "the fields file did not join the clip that is being recorded");
    CHECK(access(ctl, F_OK) == 0, "the live request was removed");
    fieldrec_stats_t s;
    fieldrec_stats(&s);
    CHECK(s.recording, "the recording did not start");
    path_of(p, sizeof p, "DJI_1757.TG.TXT");
    CHECK(wait_ms(marked, 1000) == 0, "no sidecar");
    unlink(ctl);
    CHECK(wait_ms(stopped, 3000) == 0, "still recording");
}

static void own_take(int avc) {
    char ctl[500], path[500], names[2][64];
    mov("DJI_1758.MOV", 128, 20); mov("DJI_1759.TG.TXT", 8, 30); mov("dji_1760.jpg", 1, 60);
    mov("DJI_99999.MOV", 64, 20);
    mov("TGA_0006.TG.TXT", 8, 30); mov("+TAKE-0006.TG.TXT", 8, 30); mov("+take-0007.mp4", 8, 30); mov("+TAKE-00099.MP4", 8, 30);
    mov("+TGA_0042.MP4", 8, 30);
    card_of(ctl, sizeof ctl, "record");
    put(ctl, avc ? "avc=1\n" : "raw=1\n");
    struct timeval old[2] = {{12345, 0}, {12345, 0}};
    utimes(ctl, old);
    fieldrec_test_waits(50, 50);
    fieldrec_open(ctl, g_dcim, g_own, "R2", 5695);
    CHECK(wait_ms(recording, 750) == 0, "standalone request did not start");
    if (!recording()) return;
    usleep(240000);
    CHECK(recording(), "stopped waiting for a DJI clip");
    CHECK(fieldrec_seconds() < 0, "timer before a field");
    field_t f;
    for (int i = 0; i < 65 && recording(); i++) {
        field_fill(&f, i, 240);
        if (i >= 9) f.t_us += 2 * 16683;
        fieldrec_offer(&f, 1);
        usleep(6000);
    }
    CHECK(recording() && fieldrec_seconds() >= 0, "no active take timer");
    usleep(1000000);
    CHECK(fieldrec_seconds() >= 1, "timer did not advance");
    for (int i = 0; i < 150 && !__atomic_load_n(&side_syncs, __ATOMIC_RELAXED); i++) usleep(20000);
    CHECK(__atomic_load_n(&side_syncs, __ATOMIC_RELAXED) >= 1, "the sidecar is not on the card while the take runs");
    fieldrec_stats_t stats;
    fieldrec_stats(&stats);
    size_t n = 0;
    char *s = slurp(ctl, &n);
    CHECK(s && n == 6 && s[4] == '2', "request feedback: %s", s ? s : "missing");
    free(s);
    int owner = open(ctl, O_RDWR);
    CHECK(owner >= 0 && pwrite(owner, "!", 1, 6) == 1, "stop request");
    CHECK(wait_ms(stopped, 1000) == 0, "stop without unlinking the request");
    close(owner);
    fieldrec_close(); unlink(ctl);
    CHECK(fieldrec_seconds() < 0, "timer after stop");
    CHECK(stats.dropped == 0 && stats.written == 65, "written %u, dropped %u", stats.written, stats.dropped);
    CHECK(listing(".MOV", names, 2) == 2, "missing existing movie");
    char all[16][64];
    CHECK(listing("", all, 16) == 5, "%d files in DJI's folder", listing("", all, 16));
    const int mine = listing_in(g_own, "", all, 16);
    for (int i = 0; i < mine; i++)
        CHECK(!strncmp(all[i], "TGA_", 4) || strspn(all[i] + 4, "0123456789") != 4 || all[i][8] != '.', "DCF-shaped own name %s", all[i]);
    path_of(path, sizeof path, "DJI_1761.TG.TXT");
    CHECK(access(path, F_OK) < 0, "an own take took a number of DJI's");
    own_of(path, sizeof path, "TAKE-0008.TG.FLD");
    struct stat st;
    CHECK(stat(path, &st) == 0 && st.st_size == (off_t)(sizeof(fld_file_t) + 65 * (230400 + sizeof(fld_field_t))), "own file missing or incomplete");
    own_of(path, sizeof path, "TAKE-0008.MP4");
    CHECK(access(path, F_OK) < 0, "an MP4 at the take");
    own_of(path, sizeof path, "TAKE-0008.TG.TXT");
    s = slurp(path, &n);
    CHECK(s && strstr(s, "fields=TAKE-0008.TG.FLD\n") && strstr(s, "end=") && strstr(s, "standard=NTSC\n"), "own marker");
    CHECK(s && !strstr(s, "convert=1\n") == !avc, "H.264 asks for a conversion, raw does not: %s", s ? s : "");
    free(s);
}

static void scenario_raw(void) { own_take(0); }
static void scenario_avc(void) { own_take(1); }

static uint64_t micros_wall(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static uint64_t mono_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static void live_field(field_t *f, int i) { field_fill(f, i, 240); f->t_us = mono_us(); fieldrec_offer(f, 1); usleep(16683); }

/* Our own recording selected: the press, not the writer's next look at the request, is where the take begins.
 * Three fields before the press stay out; five after it, before the writer sees the request, are in. */
static void preroll_take(int avc) {
    char ctl[500], path[500], text[48];
    card_of(ctl, sizeof ctl, "record");
    fieldrec_open(ctl, g_dcim, g_own, "R2", 5695);
    fieldrec_arm(avc ? FIELDREC_AVC : FIELDREC_RAW);
    usleep(100000);
    field_t f;
    int i = 0;
    for (; i < 3; i++) live_field(&f, i);
    const uint64_t press = mono_us();
    for (; i < 8; i++) live_field(&f, i);
    snprintf(text, sizeof text, "%s=1 %llu\n", avc ? "avc" : "raw", (unsigned long long)press);
    put(ctl, text);
    CHECK(wait_ms(recording, 750) == 0, "the request did not start a take");
    for (; i < 28; i++) live_field(&f, i);
    usleep(200000);
    fieldrec_stats_t st;
    fieldrec_stats(&st);
    CHECK(st.written == 25 && st.dropped == 0, "from the press: written %u, dropped %u", st.written, st.dropped);
    unlink(ctl);
    CHECK(wait_ms(stopped, 3000) == 0, "the take did not end");
    {
        own_of(path, sizeof path, "TAKE-0001.TG.FLD");
        size_t n = 0;
        char *b = slurp(path, &n);
        const fld_file_t *h = (const fld_file_t *)b;
        const fld_field_t *first = b && n > sizeof *h + sizeof *first ? (const fld_field_t *)(b + sizeof *h) : NULL;
        CHECK(first && first->seq == 3 && first->t_us >= press, "the first field is not the one after the press: %u", first ? first->seq : 0);
        CHECK(h && h->start_mono_us == press, "the file's start is not the press");
        free(b);
    }
    own_of(path, sizeof path, "TAKE-0001.TG.TXT");
    size_t n = 0;
    char *side = slurp(path, &n), iso[32];
    const time_t at = (time_t)((micros_wall() - (mono_us() - press)) / 1000000);
    struct tm tm;
    gmtime_r(&at, &tm);
    strftime(iso, sizeof iso, "start=%Y-%m-%dT%H:%M:%S", &tm);
    CHECK(side && strstr(side, iso), "the sidecar's start is not the press: %s", side ? side : "missing");
    CHECK(side && !strstr(side, "convert=1\n") == !avc, "convert=1 only for H.264: %s", side ? side : "missing");
    free(side);
    fieldrec_arm(FIELDREC_OFF);
    fieldrec_close();
}

/* On FAT32 a part of a take is at most analog_rec_part_mb: here three fields, so eight fields are TAKE-0001 to 0003.
 * exFAT has no such limit: one file. */
static void parts(int fat) {
    char ctl[500], text[48];
    const long long field = (long long)sizeof(fld_field_t) + 640 * 240 * 3 / 2;
    fieldrec_test_part((long long)sizeof(fld_file_t) + 3 * field);
    card_of(ctl, sizeof ctl, "record");
    fieldrec_open(ctl, g_dcim, g_own, "R2", 5695);
    fieldrec_arm(FIELDREC_AVC);
    usleep(100000);
    snprintf(text, sizeof text, "avc=1 %llu\n", (unsigned long long)mono_us());
    put(ctl, text);
    CHECK(wait_ms(recording, 750) == 0, "the request did not start a take");
    field_t f;
    for (int i = 0; i < 8; i++) live_field(&f, i);
    usleep(200000);
    unlink(ctl);
    CHECK(wait_ms(stopped, 3000) == 0, "the take did not end");
    fieldrec_close();
    const int fields[] = { 3, 3, 2 }, one[] = { 8 };
    const int *expect = fat ? fields : one;
    for (int i = 0; i < (fat ? 3 : 1); i++) {
        char name[32], path[500];
        snprintf(name, sizeof name, "TAKE-%04d.TG.FLD", i + 1);
        own_of(path, sizeof path, name);
        struct stat st;
        CHECK(stat(path, &st) == 0 && st.st_size == (off_t)sizeof(fld_file_t) + expect[i] * field, "%s: %lld bytes", name, (long long)st.st_size);
        snprintf(name, sizeof name, "TAKE-%04d.TG.TXT", i + 1);
        own_of(path, sizeof path, name);
        size_t n = 0;
        char *s = slurp(path, &n), want[48];
        snprintf(want, sizeof want, "continues=TAKE-%04d\n", i);
        CHECK(s && strstr(s, "convert=1\n") && strstr(s, "end=") && strstr(s, "standard=NTSC\n") && !strstr(s, "continues=") == !i &&
              (!i || strstr(s, want)), "%s: %s", name, s ? s : "missing");
        free(s);
    }
    char path[500];
    own_of(path, sizeof path, fat ? "TAKE-0004.TG.FLD" : "TAKE-0002.TG.FLD");
    CHECK(access(path, F_OK) < 0, "a part too many");
}
/* DJI's folder is full and its next clip goes into 101MEDIA, made with it: the fields join that clip there */
static void scenario_rollover(void) {
    char ctl[500], p[500], d101[400], names[4][64];
    mov("DJI_0999.MOV", 100, 60);
    fieldrec_test_waits(3000, 5000);
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "no recording started");
    usleep(300000);
    snprintf(d101, sizeof d101, "%s/101MEDIA", g_dcim);
    mkdir(d101, 0755);
    snprintf(g_dir, sizeof g_dir, "%s", d101);
    mov("DJI_1000.MOV", 1024, 0);
    path_of(p, sizeof p, "DJI_1000.TG.FLD");
    for (int i = 0; i < 300 && access(p, F_OK) != 0; i++) usleep(10000);
    CHECK(access(p, F_OK) == 0, "the fields did not join DJI_1000 in 101MEDIA");
    CHECK(recording(), "the recording ended");
    path_of(p, sizeof p, "DJI_1000.TG.TXT");
    size_t n = 0;
    char *s = NULL;
    for (int i = 0; i < 100 && !(s && strstr(s, "fields=")); i++) { free(s); usleep(10000); s = slurp(p, &n); }
    char v[80];
    CHECK(s && !strcmp(key(s, "fields", v, sizeof v), "DJI_1000.TG.FLD"), "sidecar in 101MEDIA: %s", s ? s : "missing");
    free(s);
    card_of(ctl, sizeof ctl, "record");
    unlink(ctl);
    CHECK(wait_ms(stopped, 3000) == 0, "still recording after the request went");
    fieldrec_close();
    CHECK(listing_in(g_own, ".FLD", names, 4) == 0, "a stray fields file of our own is left");
    snprintf(p, sizeof p, "%s/100MEDIA", g_dcim);
    CHECK(listing_in(p, ".FLD", names, 4) + listing_in(p, ".TXT", names, 4) == 0, "a file of ours in 100MEDIA");
}

/* 101MEDIA is the current folder before the take: the clip there is the one, not 100MEDIA's; its fields file is
 * not left beside a stray own one */
static void scenario_rollover_current(void) {
    char ctl[500], p[500], names[4][64];
    mov("DJI_0999.MOV", 100, 0);
    snprintf(g_dir, sizeof g_dir, "%s/101MEDIA", g_dcim);
    mkdir(g_dir, 0755);
    mov("DJI_1000.MOV", 100, 60);
    fieldrec_test_waits(3000, 5000);
    open_with_ctl(1);
    CHECK(wait_ms(recording, 2000) == 0, "no recording started");
    usleep(300000);
    mov("DJI_1001.MOV", 1024, 0);
    path_of(p, sizeof p, "DJI_1001.TG.FLD");
    for (int i = 0; i < 300 && access(p, F_OK) != 0; i++) usleep(10000);
    CHECK(access(p, F_OK) == 0, "the fields did not join DJI_1001 in 101MEDIA");
    path_of(p, sizeof p, "DJI_1001.TG.TXT");
    size_t n = 0;
    char *s = NULL;
    for (int i = 0; i < 100 && !(s && strstr(s, "fields=")); i++) { free(s); usleep(10000); s = slurp(p, &n); }
    char v[80];
    CHECK(s && !strcmp(key(s, "fields", v, sizeof v), "DJI_1001.TG.FLD"), "sidecar: %s", s ? s : "missing");
    free(s);
    card_of(ctl, sizeof ctl, "record");
    unlink(ctl);
    CHECK(wait_ms(stopped, 3000) == 0, "still recording after the request went");
    fieldrec_close();
    CHECK(listing_in(g_own, ".FLD", names, 4) == 0, "a stray fields file of our own is left");
    snprintf(p, sizeof p, "%s/100MEDIA", g_dcim);
    CHECK(listing_in(p, ".FLD", names, 4) + listing_in(p, ".TXT", names, 4) == 0, "a file of ours in 100MEDIA");
}

static void scenario_parts(void) { fat32 = 1; parts(1); }
static void scenario_parts_exfat(void) { parts(0); }

static void scenario_preroll(void) { preroll_take(0); }
static void scenario_preroll_avc(void) { preroll_take(1); }

int main(int argc, char **argv) {
    if (argc != 3) {
        printf("usage: %s <scenario> <dir>\n", argv[0]);
        return 2;
    }
    snprintf(g_card, sizeof g_card, "%s", argv[2]);
    snprintf(g_dcim, sizeof g_dcim, "%s/DCIM", g_card);
    mkdir(g_dcim, 0755);
    snprintf(g_dir, sizeof g_dir, "%s/DCIM/100MEDIA", g_card);
    snprintf(g_own, sizeof g_own, "%s/TINKERGLASS/ANALOG", g_card);
    struct stat st;
    if (mkdir(g_dir, 0755) != 0 || stat(g_dir, &st) != 0 || !S_ISDIR(st.st_mode)) { printf("not a directory: %s\n", g_dir); return 2; }

    const char *what = argv[1];
    const struct { const char *name; void (*run)(void); } scenarios[] = {
        {"collision", scenario_collision}, {"layout", scenario_layout}, {"record", scenario_record}, {"drops", scenario_drops},
        {"stale", scenario_stale}, {"restart", scenario_restart}, {"noname", scenario_noname}, {"djistop", scenario_djistop},
        {"full", scenario_full}, {"unmounted", scenario_unmounted}, {"ioerror", scenario_ioerror},
        {"taken", scenario_taken}, {"prompt", scenario_prompt}, {"behind", scenario_behind},
        {"raw", scenario_raw}, {"avc", scenario_avc}, {"preroll", scenario_preroll}, {"preroll-avc", scenario_preroll_avc}, {"parts", scenario_parts}, {"parts-exfat", scenario_parts_exfat},
        {"rollover", scenario_rollover}, {"rollover-current", scenario_rollover_current},
    };
    unsigned i = 0;
    while (i < sizeof scenarios / sizeof *scenarios && strcmp(what, scenarios[i].name)) i++;
    if (i == sizeof scenarios / sizeof *scenarios) return 2;
    scenarios[i].run();
    fieldrec_close();
    fflush(stdout);
    if (g_failures) { printf("%d check(s) failed\n", g_failures); return 1; }
    return 0;
}
