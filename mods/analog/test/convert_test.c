// The converter on the host (convert.c with hwenc.c's fake encoder): which takes it converts and in what order,
// what it checks before the raw fields go, a stop, a kill, a full card. convert.test.ts runs each scenario.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "convert.h"
#include "fieldrec.h"
#include "tg_contract.h"
#include "tg_analog_contract.h"

static char g_own[400], g_lock[450], g_log[450];
static int g_failures;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            printf("FAIL line %d: ", __LINE__);           \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
            g_failures++;                                 \
        }                                                 \
    } while (0)

int __wrap_fstatvfs(int fd, struct statvfs *v) {
    (void)fd;
    *v = (struct statvfs){ .f_frsize = 4096, .f_bavail = getenv("TG_FAKE_FULL") ? 16 : 1000000 };
    return 0;
}

/* The take of this sidecar already has its MP4: the window between the rename and the sidecar's lines */
static int mp4_there(const char *side) {
    char mp4[512];
    const size_t n = strlen(side);
    if (n < 7 || n + 1 > sizeof mp4) return 0;
    snprintf(mp4, sizeof mp4, "%.*s.MP4", (int)(n - 7), side);
    return access(mp4, F_OK) == 0;
}

static int fd_path(int fd, char *path, size_t n) {
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const ssize_t k = readlink(link, path, n - 1);
    if (k <= 0) return -1;
    path[k] = 0;
    return 0;
}

static int path_ends(int fd, const char *suffix) {
    char link[64], path[512];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const ssize_t n = readlink(link, path, sizeof path - 1);
    if (n <= 0) return 0;
    path[n] = 0;
    const size_t l = strlen(suffix);
    return (size_t)n >= l && !strcmp(path + n - l, suffix);
}

/* The order on the card: the sidecar's sync before the fields go */
static int sidecar_synced;
extern int __real_fdatasync(int);
int __wrap_fdatasync(int fd) {
    if (getenv("TG_FAKE_PART_SYNC_FAIL") && path_ends(fd, ".MP4.part")) { errno = EIO; return -1; }
    if (path_ends(fd, ".TG.TXT")) {
        char path[512];
        if (getenv("TG_FAKE_SIDE_SYNC_FAIL") && fd_path(fd, path, sizeof path) == 0 && mp4_there(path)) { errno = EIO; return -1; }
        const int r = __real_fdatasync(fd);
        sidecar_synced |= r == 0;
        return r;
    }
    return __real_fdatasync(fd);
}
extern int __real_openat(int, const char *, int, ...);
int __wrap_openat(int dir, const char *name, int flags, ...) {
    char path[512];
    if (getenv("TG_FAKE_SIDE_OPEN_FAIL") && (flags & O_APPEND)) {
        snprintf(path, sizeof path, "%s/%s", g_own, name);
        if (mp4_there(path)) { errno = EIO; return -1; }
    }
    return __real_openat(dir, name, flags, 0644);
}
/* How far the MP4's pages were dropped: by the writer (read-write) and by the read-back (read-only) */
static long long dropped[2];
extern int __real_posix_fadvise(int, off_t, off_t, int);
int __wrap_posix_fadvise(int fd, off_t at, off_t n, int advice) {
    const int mode = fcntl(fd, F_GETFL) & O_ACCMODE;
    if (advice == POSIX_FADV_DONTNEED && n > 0 && (path_ends(fd, ".MP4.part") || path_ends(fd, ".MP4")) && at + n > dropped[mode == O_RDONLY])
        dropped[mode == O_RDONLY] = at + n;
    return __real_posix_fadvise(fd, at, n, advice);
}
extern int __real_unlinkat(int, const char *, int);
int __wrap_unlinkat(int dir, const char *name, int flags) {
    const size_t l = strlen(name);
    if (l > 7 && !strcmp(name + l - 7, ".TG.FLD") && !sidecar_synced) {
        fprintf(stderr, "ORDER: %s removed before its sidecar was synced\n", name);
        _exit(77);
    }
    return __real_unlinkat(dir, name, flags);
}

static void own_of(char *out, size_t n, const char *name) { snprintf(out, n, "%s/%s", g_own, name); }

static int exists(const char *name) { char p[500]; own_of(p, sizeof p, name); return access(p, F_OK) == 0; }

static char *slurp(const char *name, size_t *n) {
    char p[500];
    own_of(p, sizeof p, name);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long k = ftell(f);
    rewind(f);
    char *b = calloc(1, (size_t)k + 1);
    if (!b || fread(b, 1, (size_t)k, f) != (size_t)k) { free(b); fclose(f); return NULL; }
    fclose(f);
    if (n) *n = (size_t)k;
    return b;
}

static int count_of(const char *text, const char *needle) {
    int n = 0;
    for (const char *p = text; p && (p = strstr(p, needle)); p++) n++;
    return n;
}

/* A take of `fields` fields; field k is at k periods plus its jitter, `skip` lists periods with no field. cut: the
 * last field is half written. late: that period's field comes over half a period late. */
typedef struct { int number, fields, lines, cut, convert, end; const char *extra; const int *skip; int nskip, late; } take_spec;

static uint64_t at_period(int k, int lines) {
    const uint64_t base = 7000000;
    return lines == 288 ? base + (uint64_t)k * 20000 : base + ((uint64_t)k * 1001000 + 30) / 60 + (k % 7 == 3 ? 2500 : 0);
}

static void make_take(const take_spec *s) {
    char name[64], p[500];
    snprintf(name, sizeof name, "TAKE-%04d.TG.FLD", s->number);
    own_of(p, sizeof p, name);
    FILE *f = fopen(p, "wb");
    fld_file_t h = { .version = FLD_VERSION, .width = FLD_W, .chroma_width = FLD_CHROMA_W, .chroma_vsub = FLD_CHROMA_VSUB,
                     .start_wall_us = 1765300000000000ull, .start_mono_us = 6990000 };
    memcpy(h.magic, FLD_MAGIC, sizeof h.magic);
    fwrite(&h, sizeof h, 1, f);
    static uint8_t pic[FLD_W * 288 * 3 / 2];
    int k = 0;
    for (int i = 0; i < s->fields; i++, k++) {
        for (int j = 0; j < s->nskip; j++) if (s->skip[j] == k) k++;
        fld_field_t fh = { .magic = FLD_FIELD_MAGIC, .seq = (uint32_t)k, .lines = (uint32_t)s->lines, .t_us = at_period(k, s->lines) + (s->late && k == s->late ? 11000 : 0) };
        for (size_t b = 0; b < sizeof pic; b++) pic[b] = (uint8_t)(b * 7 + (size_t)i * 13 + (b >> 9));
        const size_t n = (size_t)FLD_W * (size_t)s->lines * 3 / 2;
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(pic, 1, s->cut && i == s->fields - 1 ? n / 2 : n, f);
    }
    fclose(f);
    snprintf(name, sizeof name, "TAKE-%04d.TG.TXT", s->number);
    own_of(p, sizeof p, name);
    f = fopen(p, "w");
    fprintf(f, "tg=1\nlink=analog\nchannel=R2\nfreq_mhz=5695\nstart=2026-12-09T20:00:00Z\nfields=TAKE-%04d.TG.FLD\n%sstandard=%s\n%s%s",
            s->number, s->convert ? "convert=1\n" : "", s->lines == 288 ? "PAL" : "NTSC", s->end ? "end=2026-12-09T20:00:05Z\n" : "",
            s->extra ? s->extra : "");
    fclose(f);
}

typedef struct { int status, signal; double ms; char said[8192]; } run_t;

/* The preload's side: start the converter, send `first` at once, a stop that many ms after its first progress line,
 * or close the socket after the first progress line */
static run_t run(int keep, const char *first, int stop_after_progress, int close_after_progress) {
    run_t r = { 0 };
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) { r.status = -1; return r; }
    if (getenv("TG_TEST_SEND_EARLY") && send(sv[0], "P", 1, 0) < 0) {}
    const pid_t pid = fork();
    if (pid == 0) {
        close(sv[0]);
        fcntl(sv[1], F_SETFD, 0);
        char fd[16], k[4];
        snprintf(fd, sizeof fd, "%d", sv[1]);
        snprintf(k, sizeof k, "%d", keep);
        char *argv[] = { "analog_view", "convert", g_own, g_lock, fd, k, NULL };
        const int log = g_log[0] ? open(g_log, O_WRONLY | O_APPEND) : -1;
        if (log >= 0) dup2(log, STDERR_FILENO);
        const int code = convert_main(6, argv);
        char p[500];
        own_of(p, sizeof p, "cache");
        FILE *f = fopen(p, "w");
        if (f) { fprintf(f, "%lld %lld\n", dropped[0], dropped[1]); fclose(f); }
        _exit(code);
    }
    close(sv[1]);
    if (first && send(sv[0], first, strlen(first), 0) < 0) {}
    if (getenv("TG_TEST_SEND_EARLY")) usleep(300000);         /* read only after the converter has ended */
    struct timespec t0 = { 0 }, t1;
    size_t at = 0;
    for (;;) {
        char line[256];
        const ssize_t n = recv(sv[0], line, sizeof line - 1, 0);
        if (n < 0 && errno == ECONNRESET && !getenv("TG_TEST_NO_RESET")) continue;
        if (n <= 0) break;
        if (at + (size_t)n < sizeof r.said) { memcpy(r.said + at, line, (size_t)n); at += (size_t)n; r.said[at] = 0; }
        if (line[0] == 'p' && (stop_after_progress || close_after_progress) && !t0.tv_sec) {
            if (stop_after_progress) usleep((useconds_t)stop_after_progress * 1000);
            clock_gettime(CLOCK_MONOTONIC, &t0);
            if (stop_after_progress && send(sv[0], "S", 1, 0) < 0) {}
            if (close_after_progress) { close(sv[0]); sv[0] = -1; break; }
        }
    }
    int status = 0;
    waitpid(pid, &status, 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (t0.tv_sec) r.ms = (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    if (sv[0] >= 0) close(sv[0]);
    r.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    r.signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    return r;
}

static const int SKIP[] = { 9, 10, 40, 41, 42 };

static int verify_name(const char *name, uint64_t samples, uint64_t units, const char **why) {
    char p[500];
    own_of(p, sizeof p, name);
    const int fd = open(p, O_RDONLY);
    if (fd < 0) { *why = "missing"; return -1; }
    convert_check_t c = { .samples = samples, .units = units };
    const int r = convert_verify(fd, &c);
    close(fd);
    *why = c.why;
    return r;
}

static void scenario_queue(void) {
    make_take(&(take_spec){ .number = 3, .fields = 50, .lines = 240, .convert = 1, .end = 1 });
    make_take(&(take_spec){ .number = 1, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    make_take(&(take_spec){ .number = 2, .fields = 45, .lines = 288, .convert = 1, .end = 1 });
    make_take(&(take_spec){ .number = 4, .fields = 20, .lines = 240, .convert = 0, .end = 1 });
    make_take(&(take_spec){ .number = 5, .fields = 20, .lines = 240, .convert = 1, .end = 1, .extra = "video=TAKE-0005.MP4\nconverted=2026-12-09T20:01:00Z pictures=20 holes=0\n" });
    make_take(&(take_spec){ .number = 6, .fields = 20, .lines = 240, .convert = 1, .end = 1,
                            .extra = "convert_failed=a x\nconvert_failed=b x\nconvert_failed=c x\n" });
    make_take(&(take_spec){ .number = 7, .fields = 31, .lines = 240, .convert = 1, .cut = 1 });
    const run_t r = run(1, "U", 0, 0);
    CHECK(r.status == CONVERT_DONE, "exit %d: %s", r.status, r.said);
    const char *a = strstr(r.said, "p TAKE-0001 4 "), *b = strstr(r.said, "p TAKE-0002 3 "), *c = strstr(r.said, "p TAKE-0003 2 "),
               *d = strstr(r.said, "p TAKE-0007 1 ");
    CHECK(a && b && c && d && a < b && b < c && c < d, "not oldest first: %s", r.said);
    CHECK(strstr(r.said, "x 0\n") != NULL, "no exit line");
    const int pictures[] = { 0, 40, 45, 50, 0, 0, 0, 30 };
    for (int i = 1; i <= 7; i++) {
        char mp4[32], side[32];
        snprintf(mp4, sizeof mp4, "TAKE-%04d.MP4", i);
        snprintf(side, sizeof side, "TAKE-%04d.TG.TXT", i);
        CHECK(exists(mp4) == (pictures[i] > 0), "%s %s", mp4, pictures[i] ? "missing" : "made");
        if (!pictures[i]) continue;
        char *s = slurp(side, NULL), want[64];
        snprintf(want, sizeof want, "pictures=%d holes=0\n", pictures[i]);
        CHECK(s && strstr(s, "video=TAKE-") && strstr(s, want), "%s: %s", side, s ? s : "");
        free(s);
        snprintf(side, sizeof side, "TAKE-%04d.TG.FLD", i);
        CHECK(exists(side), "%s removed with keep_raw on", side);
        snprintf(side, sizeof side, "TAKE-%04d.MP4.part", i);
        CHECK(!exists(side), "%s left", side);
        const char *why;
        CHECK(verify_name(mp4, (uint64_t)pictures[i], (uint64_t)pictures[i] * (i == 2 ? 1 : 1001), &why) == 0, "%s: %s", mp4, why);
    }
    DIR *dir = opendir(g_own);
    for (struct dirent *e; dir && (e = readdir(dir));)
        CHECK(e->d_name[0] == '.' || strspn(e->d_name + 4, "0123456789") != 4 || e->d_name[8] != '.', "DCF-shaped %s", e->d_name);
    if (dir) closedir(dir);
    const run_t again = run(1, "U", 0, 0);
    CHECK(again.status == CONVERT_DONE && !strstr(again.said, "p TAKE"), "a second run found work: %s", again.said);
}

static void scenario_holes(void) {
    make_take(&(take_spec){ .number = 1, .fields = 70, .lines = 240, .convert = 1, .skip = SKIP, .nskip = 5 });
    make_take(&(take_spec){ .number = 2, .fields = 70, .lines = 288, .convert = 1, .skip = SKIP, .nskip = 5 });
    const run_t r = run(1, "U", 0, 0);
    CHECK(r.status == CONVERT_DONE, "exit %d: %s", r.status, r.said);
    char *s = slurp("TAKE-0001.TG.TXT", NULL);
    CHECK(s && strstr(s, "pictures=70 holes=5\n"), "%s", s ? s : "");
    free(s);
}

static void delete_raw(int keep) {
    make_take(&(take_spec){ .number = 1, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    const run_t r = run(keep, "U", 0, 0);
    CHECK(r.status == CONVERT_DONE && exists("TAKE-0001.MP4"), "exit %d: %s", r.status, r.said);
    CHECK(exists("TAKE-0001.TG.FLD") == keep, "raw %s with keep_raw %d", keep ? "removed" : "kept", keep);
}
static void scenario_delete(void) { delete_raw(0); }
static void scenario_keep(void) { delete_raw(1); }

static void scenario_syncfail(void) {
    make_take(&(take_spec){ .number = 1, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_PART_SYNC_FAIL", "1", 1);
    for (int i = 1; i <= 4; i++) {
        const run_t r = run(0, "U", 0, 0);
        CHECK(r.status == (i <= 3 ? CONVERT_FAILED : CONVERT_DONE), "run %d: exit %d", i, r.status);
        char *s = slurp("TAKE-0001.TG.TXT", NULL);
        const int marks = s ? count_of(s, "convert_failed=") : -1;
        CHECK(marks == (i < 3 ? i : 3), "run %d: %d failure lines", i, marks);
        free(s);
        CHECK(exists("TAKE-0001.TG.FLD") && !exists("TAKE-0001.MP4") && !exists("TAKE-0001.MP4.part"), "run %d: files", i);
    }
}

/* The sidecar's sync fails between the MP4's name and the removal of the fields: the fields stay (the unlinkat
 * wrapper ends the test if they go first). Stopped before the sidecar is written at all, the next run checks the MP4
 * that is there, finishes the sidecar and only then removes them. */
static void scenario_order(void) {
    make_take(&(take_spec){ .number = 1, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_SIDE_SYNC_FAIL", "1", 1);
    run_t r = run(0, "U", 0, 0);
    CHECK(r.status == CONVERT_FAILED && exists("TAKE-0001.MP4") && exists("TAKE-0001.TG.FLD"), "exit %d", r.status);
    unsetenv("TG_FAKE_SIDE_SYNC_FAIL");
    make_take(&(take_spec){ .number = 2, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_SIDE_OPEN_FAIL", "1", 1);
    r = run(0, "U", 0, 0);
    CHECK(r.status == CONVERT_FAILED && exists("TAKE-0002.MP4") && exists("TAKE-0002.TG.FLD"), "exit %d", r.status);
    unsetenv("TG_FAKE_SIDE_OPEN_FAIL");
    r = run(0, "U", 0, 0);
    CHECK(r.status == CONVERT_DONE && exists("TAKE-0002.MP4") && !exists("TAKE-0002.TG.FLD"), "exit %d: %s", r.status, r.said);
    char *s = slurp("TAKE-0002.TG.TXT", NULL);
    CHECK(s && count_of(s, "converted=") == 1, "%s", s ? s : "");
    free(s);
}

static void copy_damaged(const char *from, const char *to, long at, const void *bytes, size_t n, long truncate_to) {
    size_t len;
    char *b = slurp(from, &len), p[500];
    if (!b) { CHECK(0, "no %s", from); return; }
    if (at >= 0) memcpy(b + at, bytes, n);
    if (truncate_to >= 0) len = (size_t)truncate_to;
    own_of(p, sizeof p, to);
    FILE *f = fopen(p, "wb");
    fwrite(b, 1, len, f);
    fclose(f);
    free(b);
}

static long find(const char *name, const char *type, int last) {
    size_t len;
    char *b = slurp(name, &len);
    long found = -1;
    for (size_t at = 0; b && at + 8 <= len;) {
        const uint32_t size = (uint32_t)(uint8_t)b[at] << 24 | (uint32_t)(uint8_t)b[at + 1] << 16 | (uint32_t)(uint8_t)b[at + 2] << 8 | (uint8_t)b[at + 3];
        if (!memcmp(b + at + 4, type, 4)) { found = (long)at; if (!last) break; }
        if (size < 8) break;
        at += size;
    }
    free(b);
    return found;
}

static void scenario_verify(void) {
    make_take(&(take_spec){ .number = 1, .fields = 70, .lines = 240, .convert = 1, .end = 1 });
    CHECK(run(1, "U", 0, 0).status == CONVERT_DONE, "conversion");
    const char *why;
    CHECK(verify_name("TAKE-0001.MP4", 70, 70 * 1001, &why) == 0, "good file: %s", why);
    CHECK(verify_name("TAKE-0001.MP4", 71, 71 * 1001, &why) < 0, "one picture too few passed");
    CHECK(verify_name("TAKE-0001.MP4", 70, 72 * 1001, &why) < 0, "another duration passed");
    size_t len;
    free(slurp("TAKE-0001.MP4", &len));
    copy_damaged("TAKE-0001.MP4", "cut.MP4", -1, NULL, 0, (long)len - 100);
    CHECK(verify_name("cut.MP4", 70, 70 * 1001, &why) < 0, "a truncated file passed");
    const long moof = find("TAKE-0001.MP4", "moof", 1);
    copy_damaged("TAKE-0001.MP4", "free.MP4", moof + 4, "free", 4, -1);
    CHECK(verify_name("free.MP4", 70, 70 * 1001, &why) < 0, "an unpublished fragment passed");
    const uint8_t big[4] = { 0, 0, 0x7f, 0 };
    copy_damaged("TAKE-0001.MP4", "size.MP4", moof + 92, big, 4, -1);
    CHECK(verify_name("size.MP4", 70, 70 * 1001, &why) < 0, "a flipped sample size passed");
}

static int same_file(const char *a, const char *b) {
    size_t na, nb;
    char *x = slurp(a, &na), *y = slurp(b, &nb);
    const int same = x && y && na == nb && !memcmp(x, y, na);
    free(x);
    free(y);
    return same;
}

/* Killed at picture 45: the next start goes on from the fragment published at picture 30, to the same bytes as a run
 * that was not killed (the fake encoder makes a key picture every 30 from its start) */
static void scenario_kill(void) {
    make_take(&(take_spec){ .number = 1, .fields = 90, .lines = 240, .convert = 1, .end = 1, .skip = SKIP, .nskip = 5 });
    CHECK(run(1, "U", 0, 0).status == CONVERT_DONE, "clean run");
    char from[500], to[500];
    own_of(from, sizeof from, "TAKE-0001.MP4");
    own_of(to, sizeof to, "clean.MP4");
    rename(from, to);
    make_take(&(take_spec){ .number = 1, .fields = 90, .lines = 240, .convert = 1, .end = 1, .skip = SKIP, .nskip = 5 });
    setenv("TG_FAKE_ENC_CRASH", "45", 1);
    const run_t killed = run(1, "U", 0, 0);
    CHECK(killed.signal == SIGKILL, "not killed: %d", killed.status);
    CHECK(exists("TAKE-0001.MP4.part") && !exists("TAKE-0001.MP4"), "after the kill");
    unsetenv("TG_FAKE_ENC_CRASH");
    const run_t again = run(1, "U", 0, 0);
    CHECK(again.status == CONVERT_DONE && same_file("TAKE-0001.MP4", "clean.MP4"), "after the restart: %d", again.status);
    CHECK(!exists("TAKE-0001.MP4.part"), "part left");
}

/* A press: the converter stops within a picture, leaves a .part that holds together, and the next start goes on
 * from its last fragment (convert.test.ts reads the log) */
static void scenario_stop(void) {
    make_take(&(take_spec){ .number = 1, .fields = 300, .lines = 240, .convert = 1, .end = 1 });
    const run_t r = run(0, NULL, 800, 0);
    CHECK(r.status == CONVERT_STOPPED && r.ms < 300, "exit %d after %.0f ms", r.status, r.ms);
    CHECK(exists("TAKE-0001.MP4.part") && !exists("TAKE-0001.MP4") && exists("TAKE-0001.TG.FLD"), "after the stop");
    const char *why;
    verify_name("TAKE-0001.MP4.part", 0, 0, &why);
    CHECK(why && !strcmp(why, "the MP4 has another number of pictures"), "the stopped part: %s", why ? why : "complete");
    char *s = slurp("TAKE-0001.TG.TXT", NULL);
    CHECK(s && !strstr(s, "convert_failed=") && !strstr(s, "converted="), "sidecar after a stop: %s", s ? s : "");
    free(s);
    const run_t again = run(0, "U", 0, 0);
    CHECK(again.status == CONVERT_DONE && exists("TAKE-0001.MP4") && !exists("TAKE-0001.MP4.part"), "the next start: %d", again.status);
}

/* A resumed encoder whose SPS differs from the part's: the take is converted again from its first field */
static void scenario_params(void) {
    make_take(&(take_spec){ .number = 1, .fields = 90, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_ENC_CRASH", "45", 1);
    CHECK(run(1, "U", 0, 0).signal == SIGKILL, "not killed");
    unsetenv("TG_FAKE_ENC_CRASH");
    setenv("TG_FAKE_ENC_SPS2", "1", 1);
    const run_t r = run(1, "U", 0, 0);
    CHECK(r.status == CONVERT_DONE && exists("TAKE-0001.MP4"), "exit %d", r.status);
    const char *why;
    CHECK(verify_name("TAKE-0001.MP4", 90, 90 * 1001, &why) == 0, "%s", why);
    size_t n;
    char *b = slurp("TAKE-0001.MP4", &n);
    CHECK(b && memmem(b, n, "\x67\x64\x00\x1e\xab", 5) && !memmem(b, n, "\x67\x64\x00\x1e\xaa", 5), "the old SPS is left");
    free(b);
}

/* A crash before anything was published leaves a try without its end: three of them and the take is given up, and
 * reported */
static void scenario_tries(void) {
    make_take(&(take_spec){ .number = 1, .fields = 300, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_ENC_CRASH", "10", 1);
    for (int i = 0; i < 3; i++) CHECK(run(1, "U", 0, 0).signal == SIGKILL, "run %d not killed", i);
    unsetenv("TG_FAKE_ENC_CRASH");
    char *s = slurp("TAKE-0001.TG.TXT", NULL);
    CHECK(s && count_of(s, "convert_try=") == 3 && !strstr(s, "convert_failed="), "%s", s ? s : "");
    free(s);
    const run_t r = run(1, "U", 0, 0);
    CHECK(r.status == CONVERT_DONE && strstr(r.said, "g 1\n") && !strstr(r.said, "p TAKE"), "given up: %d %s", r.status, r.said);
    CHECK(!exists("TAKE-0001.MP4"), "converted anyway");
}

/* Tries cut after they published fragments (the goggles switched off during a long take) are not failures: the take
 * is converted however many sessions it needs */
static void scenario_cut(void) {
    make_take(&(take_spec){ .number = 1, .fields = 300, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_ENC_CRASH", "45", 1);
    for (int i = 0; i < 5; i++) CHECK(run(1, "U", 0, 0).signal == SIGKILL, "run %d not killed", i);
    unsetenv("TG_FAKE_ENC_CRASH");
    char *s = slurp("TAKE-0001.TG.TXT", NULL);
    CHECK(s && count_of(s, "convert_try=") == 5 && count_of(s, "convert_stopped=") == 4 && strstr(s, " cut\n"), "%s", s ? s : "");
    free(s);
    const run_t r = run(1, "U", 0, 0);
    CHECK(r.status == CONVERT_DONE && !strstr(r.said, "g 1\n") && exists("TAKE-0001.MP4"), "after five cuts: %d %s", r.status, r.said);
}

/* A stop while the part of a long take is read back: the part is kept as it is, and no try is counted */
static void scenario_readstop(void) {
    make_take(&(take_spec){ .number = 1, .fields = 90, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_ENC_CRASH", "45", 1);
    CHECK(run(1, "U", 0, 0).signal == SIGKILL, "not killed");
    unsetenv("TG_FAKE_ENC_CRASH");
    size_t before = 0, after = 0;
    free(slurp("TAKE-0001.MP4.part", &before));
    setenv("TG_FAKE_STOP_READING", "1", 1);
    const run_t r = run(1, "U", 0, 0);
    unsetenv("TG_FAKE_STOP_READING");
    free(slurp("TAKE-0001.MP4.part", &after));
    char *s = slurp("TAKE-0001.TG.TXT", NULL);
    CHECK(r.status == CONVERT_STOPPED && before && after == before, "exit %d, part %zu then %zu", r.status, before, after);
    CHECK(s && count_of(s, "convert_try=") == 1, "%s", s ? s : "");
    free(s);
    CHECK(run(1, "U", 0, 0).status == CONVERT_DONE && exists("TAKE-0001.MP4"), "not finished after the stop");
}

/* The encoder fails while a stop is on its way: a stop, not a failure */
static void scenario_failstop(void) {
    make_take(&(take_spec){ .number = 1, .fields = 300, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_ENC_FAIL_AT", "3", 1);
    const run_t r = run(1, NULL, 100, 0);
    unsetenv("TG_FAKE_ENC_FAIL_AT");
    CHECK(r.status == CONVERT_STOPPED, "exit %d: %s", r.status, r.said);
    char *s = slurp("TAKE-0001.TG.TXT", NULL);
    CHECK(s && !strstr(s, "convert_failed=") && strstr(s, "convert_stopped="), "%s", s ? s : "");
    free(s);
}

/* A stop during the read-back keeps the whole part; the next start only checks it (an encoder would be killed) */
static void scenario_checkstop(void) {
    make_take(&(take_spec){ .number = 1, .fields = 90, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_STOP_CHECKING", "1", 1);
    run_t r = run(1, "U", 0, 0);
    unsetenv("TG_FAKE_STOP_CHECKING");
    CHECK(r.status == CONVERT_STOPPED && exists("TAKE-0001.MP4.part") && !exists("TAKE-0001.MP4"), "exit %d", r.status);
    char *s = slurp("TAKE-0001.TG.TXT", NULL);
    CHECK(s && !strstr(s, "convert_failed=") && count_of(s, "convert_try=") == count_of(s, "convert_stopped="), "%s", s ? s : "");
    free(s);
    setenv("TG_FAKE_ENC_CRASH", "1", 1);
    r = run(1, "U", 0, 0);
    unsetenv("TG_FAKE_ENC_CRASH");
    CHECK(r.status == CONVERT_DONE && exists("TAKE-0001.MP4") && !exists("TAKE-0001.MP4.part"), "exit %d signal %d", r.status, r.signal);
}

/* An encoder that cannot start is a failure of the take too: after three the take is left alone */
static void scenario_noencoder(void) {
    make_take(&(take_spec){ .number = 1, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_ENC_FAIL", "1", 1);
    for (int i = 0; i < 3; i++) {
        const run_t r = run(1, "U", 0, 0);
        CHECK(r.status == CONVERT_FAILED && strstr(r.said, "e encoder\n"), "run %d: %d %s", i, r.status, r.said);
    }
    const run_t r = run(1, "U", 0, 0);
    unsetenv("TG_FAKE_ENC_FAIL");
    CHECK(r.status == CONVERT_DONE && strstr(r.said, "g 1\n"), "after three: %d %s", r.status, r.said);
}

/* A stop already waiting when the converter starts: DJI's libraries are not loaded */
static void scenario_early(void) {
    make_take(&(take_spec){ .number = 1, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    char mark[500];
    own_of(mark, sizeof mark, "libs-loaded");
    setenv("TG_FAKE_LIBS_MARK", mark, 1);
    const run_t r = run(1, "S", 0, 0);
    unsetenv("TG_FAKE_LIBS_MARK");
    CHECK(r.status == CONVERT_STOPPED && access(mark, F_OK) < 0, "exit %d, libraries %s", r.status, access(mark, F_OK) ? "not loaded" : "loaded");
}

/* After a stall the pace starts again instead of running unpaced to catch up */
static void scenario_pace(void) {
    make_take(&(take_spec){ .number = 1, .fields = 120, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_ENC_STALL_AT", "10", 1);
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    const run_t r = run(1, NULL, 0, 0);
    clock_gettime(CLOCK_MONOTONIC, &b);
    unsetenv("TG_FAKE_ENC_STALL_AT");
    const double s = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
    CHECK(r.status == CONVERT_DONE && s >= 2.4, "exit %d after %.2f s: 120 fields at 60 a second and a 0.5 s stall", r.status, s);
}

/* keep_raw off: a converted take whose fields were left (a cut before their removal) loses them once its MP4 checks */
static void scenario_reclaim(void) {
    make_take(&(take_spec){ .number = 1, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    CHECK(run(1, "U", 0, 0).status == CONVERT_DONE && exists("TAKE-0001.TG.FLD"), "kept with keep_raw on");
    CHECK(run(1, "U", 0, 0).status == CONVERT_DONE && exists("TAKE-0001.TG.FLD"), "keep_raw on: no reclaim");
    CHECK(run(0, "U", 0, 0).status == CONVERT_DONE && !exists("TAKE-0001.TG.FLD") && exists("TAKE-0001.MP4"), "keep_raw off: reclaimed");
    make_take(&(take_spec){ .number = 2, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    CHECK(run(1, "U", 0, 0).status == CONVERT_DONE, "second take");
    own_of(g_log, sizeof g_log, "TAKE-0002.MP4");
    if (truncate(g_log, 1000) < 0) CHECK(0, "truncate");
    g_log[0] = 0;
    CHECK(run(0, "U", 0, 0).status == CONVERT_DONE && exists("TAKE-0002.TG.FLD"), "fields of an MP4 that does not check out are kept");
}

/* With analog off nothing else caps service.log: the converter does, unless the service runs */
static void scenario_logcap(void) {
    make_take(&(take_spec){ .number = 1, .fields = 20, .lines = 240, .convert = 1, .end = 1 });
    own_of(g_log, sizeof g_log, "service.log");
    FILE *f = fopen(g_log, "w");
    for (long i = 0; i <= TG_LIMIT_LOG_BYTES / 64; i++) fputs("0123456789012345678901234567890123456789012345678901234567890123", f);
    fclose(f);
    char lock[500];
    own_of(lock, sizeof lock, "service.lock");
    const int held = open(lock, O_RDWR | O_CREAT, 0644);
    flock(held, LOCK_EX);
    CHECK(run(1, "U", 0, 0).status == CONVERT_DONE, "with the service");
    struct stat st;
    CHECK(stat(g_log, &st) == 0 && st.st_size > TG_LIMIT_LOG_BYTES, "cut while the service runs: %lld", (long long)st.st_size);
    close(held);
    make_take(&(take_spec){ .number = 2, .fields = 20, .lines = 240, .convert = 1, .end = 1 });
    CHECK(run(1, "U", 0, 0).status == CONVERT_DONE, "without the service");
    CHECK(stat(g_log, &st) == 0 && st.st_size < 4096, "not cut: %lld", (long long)st.st_size);
    g_log[0] = 0;
}

static void scenario_cache(void) {
    make_take(&(take_spec){ .number = 1, .fields = 90, .lines = 240, .convert = 1, .end = 1 });
    const run_t r = run(1, "U", 0, 0);
    size_t n = 0;
    free(slurp("TAKE-0001.MP4", &n));
    char p[500];
    own_of(p, sizeof p, "cache");
    CHECK(r.status == CONVERT_DONE && n > 0, "conversion");
    /* the counts come back from the child through a file */
    FILE *f = fopen(p, "r");
    long long w = 0, rd = 0;
    CHECK(f && fscanf(f, "%lld %lld", &w, &rd) == 2, "no counts");
    if (f) fclose(f);
    CHECK(w == (long long)n && rd == (long long)n, "dropped to %lld written, %lld read, of %zu", w, rd, n);
}

/* A byte from the preload still unread when the converter ends resets the socket: a reader that comes late gets the
 * reset before the converter's lines */
static void scenario_drain(void) {
    setenv("TG_TEST_SEND_EARLY", "1", 1);
    setenv("TG_TEST_NO_RESET", "1", 1);
    const run_t r = run(1, NULL, 0, 0);
    CHECK(r.status == CONVERT_DONE && strstr(r.said, "x 0\n"), "exit %d: %s", r.status, r.said);
}

static void scenario_closed(void) {
    make_take(&(take_spec){ .number = 1, .fields = 300, .lines = 240, .convert = 1, .end = 1 });
    const run_t r = run(0, NULL, 0, 1);
    CHECK(r.status == CONVERT_STOPPED && r.ms < 300, "exit %d after %.0f ms", r.status, r.ms);
}

static void scenario_full(void) {
    make_take(&(take_spec){ .number = 1, .fields = 40, .lines = 240, .convert = 1, .end = 1 });
    setenv("TG_FAKE_FULL", "1", 1);
    const run_t r = run(0, "U", 0, 0);
    CHECK(r.status == CONVERT_FAILED && strstr(r.said, "e full\n") && !strstr(r.said, "p TAKE"), "exit %d: %s", r.status, r.said);
    CHECK(!exists("TAKE-0001.MP4.part") && !exists("TAKE-0001.MP4") && exists("TAKE-0001.TG.FLD"), "files");
    char *s = slurp("TAKE-0001.TG.TXT", NULL);
    CHECK(s && !strstr(s, "convert_failed="), "a full card counted as a failure");
    free(s);
}

/* For convert.test.ts: one take of each standard with holes, kept for ffprobe */
static void scenario_timing(void) {
    make_take(&(take_spec){ .number = 1, .fields = 70, .lines = 240, .convert = 1, .end = 1, .skip = SKIP, .nskip = 5 });
    make_take(&(take_spec){ .number = 2, .fields = 70, .lines = 288, .convert = 1, .end = 1, .skip = SKIP, .nskip = 5 });
    static const int after_late[] = { 3 };
    make_take(&(take_spec){ .number = 3, .fields = 40, .lines = 288, .convert = 1, .end = 1, .skip = after_late, .nskip = 1, .late = 1 });
    const run_t r = run(1, "U", 0, 0);
    CHECK(r.status == CONVERT_DONE, "exit %d: %s", r.status, r.said);
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    snprintf(g_own, sizeof g_own, "%s", argv[2]);
    snprintf(g_lock, sizeof g_lock, "%s/convert.lock", argv[2]);
    const struct { const char *name; void (*run)(void); } scenarios[] = {
        {"queue", scenario_queue}, {"holes", scenario_holes}, {"delete", scenario_delete}, {"keep", scenario_keep},
        {"syncfail", scenario_syncfail}, {"order", scenario_order}, {"verify", scenario_verify}, {"kill", scenario_kill},
        {"stop", scenario_stop}, {"params", scenario_params}, {"tries", scenario_tries}, {"cut", scenario_cut}, {"readstop", scenario_readstop}, {"failstop", scenario_failstop},
        {"checkstop", scenario_checkstop}, {"noencoder", scenario_noencoder}, {"early", scenario_early}, {"pace", scenario_pace},
        {"reclaim", scenario_reclaim}, {"logcap", scenario_logcap}, {"cache", scenario_cache}, {"drain", scenario_drain}, {"closed", scenario_closed}, {"full", scenario_full}, {"timing", scenario_timing},
    };
    unsigned i = 0;
    while (i < sizeof scenarios / sizeof *scenarios && strcmp(argv[1], scenarios[i].name)) i++;
    if (i == sizeof scenarios / sizeof *scenarios) return 2;
    scenarios[i].run();
    fflush(stdout);
    if (g_failures) { printf("%d check(s) failed\n", g_failures); return 1; }
    return 0;
}
