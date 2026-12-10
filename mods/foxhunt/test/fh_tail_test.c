// SPDX-License-Identifier: AGPL-3.0-or-later
/* fh_tail on temporary trees (about 12 s: the rescan runs at most once a second).
 * cc -O2 -Wall -Wextra -Werror -std=gnu11 -I mods/foxhunt/radio -I mods/foxhunt/test -o /tmp/fh_tail_test \
 *    mods/foxhunt/test/fh_tail_test.c mods/foxhunt/radio/fh_tail.c mods/foxhunt/radio/fh_s2w.c && /tmp/fh_tail_test */
#define _XOPEN_SOURCE 700
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "fh_s2w.h"
#include "fh_tail.h"
#include "s2w_synth.h"

static int fails, test_fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d: %s (errno %d)\n", __FILE__, __LINE__, #c, errno); fails++; test_fails++; } } while (0)

static const char *cur_test;
static void begin(const char *name) { cur_test = name; test_fails = 0; }
static void finish(void) { printf("%s %s\n", test_fails ? "FAIL" : "PASS", cur_test); }

static char base[256];
static int serial;

static void wait_rescan(void) {
    struct timespec ts = { 1, 100000000 };
    nanosleep(&ts, NULL);
}

static void wait_ms(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void mkp(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    mkdir(tmp, 0755);
}

static void put(const char *path, const void *d, size_t n, int append) {
    FILE *f = fopen(path, append ? "ab" : "wb");
    if (!f) { printf("FAIL cannot write %s\n", path); fails++; return; }
    if (n) fwrite(d, 1, n, f);
    fclose(f);
}

static void fill(const char *path, size_t n, char c, int append) {
    char *d = malloc(n ? n : 1);
    memset(d, c, n);
    put(path, d, n, append);
    free(d);
}

static void root_new(char *root, size_t max) {
    snprintf(root, max, "%s/t%d", base, ++serial);
    mkp(root);
}

static void sdrs(char *out, size_t max, const char *root, const char *flight) {
    snprintf(out, max, "%s/%s/sdrs", root, flight);
    mkp(out);
}

static void path(char *out, size_t max, const char *dir, const char *name) { snprintf(out, max, "%s/%s", dir, name); }

static int rm_cb(const char *p, const struct stat *st, int flag, struct FTW *w) {
    (void)st; (void)flag; (void)w;
    chmod(p, 0755);
    remove(p);
    return 0;
}

static int poll_n(fh_tail *t, uint8_t *out, int max, int *sw) { return fh_tail_poll(t, out, max, sw); }

static void test_missing(void) {
    char root[512], d[600], f[700];
    uint8_t buf[256];
    int sw = 9;
    fh_tail *t;
    begin("missing: no root, no tree, no file, then the file appears");
    EXPECT(fh_tail_open(NULL) == NULL);
    snprintf(root, sizeof root, "%s/nothing-here", base);
    t = fh_tail_open(root);
    EXPECT(t != NULL);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_NOFILE && errno == ENOENT && sw == 0);
    EXPECT(fh_tail_name(t) == NULL && fh_tail_offset(t) == 0 && fh_tail_file_id(t) == 0);
    fh_tail_close(t);
    root_new(root, sizeof root);
    t = fh_tail_open(root);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_NOFILE);
    sdrs(d, sizeof d, root, "flight0001");
    path(f, sizeof f, d, "S2Whole-0001-00.log.bak");
    fill(f, 10, 'x', 0);
    path(f, sizeof f, d, "dsp-0001-00.log");
    fill(f, 10, 'x', 0);
    path(f, sizeof f, d, "S2Whole-0001-00.log");
    fill(f, 40, 'a', 0);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_NOFILE);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 40 && sw == 0 && buf[0] == 'a' && buf[39] == 'a');
    EXPECT(strcmp(fh_tail_name(t), "S2Whole-0001-00.log") == 0 && fh_tail_offset(t) == 40);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0);
    fh_tail_close(t);
    finish();
}

static void test_end_start(void) {
    char root[512], d[600], f[700];
    uint8_t buf[512];
    int sw = 9;
    fh_tail *t;
    begin("starts at the end and returns only what is appended");
    root_new(root, sizeof root);
    sdrs(d, sizeof d, root, "flight0001");
    path(f, sizeof f, d, "S2Whole-0001-00.log");
    fill(f, 100, 'o', 0);
    t = fh_tail_open(root);
    EXPECT(t && strcmp(fh_tail_name(t), "S2Whole-0001-00.log") == 0);
    EXPECT(fh_tail_offset(t) == 100 && fh_tail_file_id(t) == (1u << 16));
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && sw == 0);
    fill(f, 10, 'n', 1);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 10 && buf[0] == 'n' && buf[9] == 'n' && sw == 0);
    EXPECT(fh_tail_offset(t) == 110);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0);
    fill(f, 300, 'm', 1);
    EXPECT(poll_n(t, buf, 100, &sw) == 100);
    EXPECT(poll_n(t, buf, 100, &sw) == 100);
    EXPECT(poll_n(t, buf, 150, &sw) == 100);
    EXPECT(poll_n(t, buf, 100, &sw) == 0);
    EXPECT(fh_tail_offset(t) == 410);
    EXPECT(poll_n(t, buf, 0, &sw) == 0);
    fh_tail_close(t);
    finish();
}

static const char *newest(const char *root, uint32_t *id) {
    static char name[128];
    fh_tail *t = fh_tail_open(root);
    name[0] = 0;
    if (t && fh_tail_name(t)) { snprintf(name, sizeof name, "%s", fh_tail_name(t)); if (id) *id = fh_tail_file_id(t); }
    fh_tail_close(t);
    return name;
}

static void touch_in(const char *root, const char *flight, const char *name) {
    char d[600], f[700];
    sdrs(d, sizeof d, root, flight);
    path(f, sizeof f, d, name);
    fill(f, 3, 'z', 0);
}

static void test_newest(void) {
    char root[512];
    uint32_t id = 0;
    begin("newest file by name: greatest flight directory, then greatest number");
    root_new(root, sizeof root);
    touch_in(root, "flight0001", "S2Whole-0001-00.log");
    touch_in(root, "flight0001", "S2Whole-0001-01.log");
    touch_in(root, "flight0001", "S2Whole-0001-10.log");
    touch_in(root, "flight0001", "S2Whole-0001-09.log");
    EXPECT(strcmp(newest(root, &id), "S2Whole-0001-10.log") == 0 && id == (1u << 16 | 10));
    touch_in(root, "flight0001", "S2Whole-0001-11.log.bak");
    touch_in(root, "flight0001", "S2Whole-0001-12.txt");
    touch_in(root, "flight0001", "dsp-0001-12.log");
    touch_in(root, "flight0001", "S2Whole-0001.log");
    touch_in(root, "flight0001", "S2Whole--01.log");
    touch_in(root, "flight0001", "S2Whole-0001-.log");
    touch_in(root, "flight0001", "S2Whole-x-01.log");
    EXPECT(strcmp(newest(root, NULL), "S2Whole-0001-10.log") == 0);
    touch_in(root, "flight0002", "S2Whole-0002-00.log");
    EXPECT(strcmp(newest(root, &id), "S2Whole-0002-00.log") == 0 && id == (2u << 16));
    {
        char d[600];
        snprintf(d, sizeof d, "%s/flight0003", root);
        mkp(d);
        EXPECT(strcmp(newest(root, NULL), "S2Whole-0002-00.log") == 0);
        sdrs(d, sizeof d, root, "flight0004");
        EXPECT(strcmp(newest(root, NULL), "S2Whole-0002-00.log") == 0);
    }
    touch_in(root, "other", "S2Whole-0009-00.log");
    EXPECT(strcmp(newest(root, NULL), "S2Whole-0002-00.log") == 0);
    root_new(root, sizeof root);
    touch_in(root, "flight9", "S2Whole-0009-03.log");
    touch_in(root, "flight10", "S2Whole-0010-01.log");
    touch_in(root, "flight10", "S2Whole-0010-2.log");
    EXPECT(strcmp(newest(root, &id), "S2Whole-0010-2.log") == 0 && id == (10u << 16 | 2));
    finish();
}

static void test_rotate(const char *flight_a, const char *name_a, const char *flight_b, const char *name_b, uint32_t id_b, const char *title) {
    char root[512], da[600], db[600], fa[700], fb[700];
    uint8_t buf[64];
    int sw = 9;
    fh_tail *t;
    begin(title);
    root_new(root, sizeof root);
    sdrs(da, sizeof da, root, flight_a);
    path(fa, sizeof fa, da, name_a);
    fill(fa, 20, 'o', 0);
    t = fh_tail_open(root);
    fill(fa, 4, 'A', 1);
    sdrs(db, sizeof db, root, flight_b);
    path(fb, sizeof fb, db, name_b);
    fill(fb, 4, 'B', 0);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 4 && buf[0] == 'A' && sw == 0);
    EXPECT(strcmp(fh_tail_name(t), name_a) == 0);
    for (int i = 0; i < 5; i++) {
        struct timespec ts = { 0, 20000000 };
        nanosleep(&ts, NULL);
        EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && sw == 0);
        EXPECT(strcmp(fh_tail_name(t), name_a) == 0);
    }
    wait_rescan();
    fill(fa, 2, 'C', 1);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 2 && buf[0] == 'C' && buf[1] == 'C' && sw == 0);
    EXPECT(strcmp(fh_tail_name(t), name_a) == 0);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 4 && sw == 1 && memcmp(buf, "BBBB", 4) == 0);
    EXPECT(strcmp(fh_tail_name(t), name_b) == 0 && fh_tail_offset(t) == 4 && fh_tail_file_id(t) == id_b);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && sw == 0);
    fill(fb, 1, 'D', 1);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 1 && buf[0] == 'D' && sw == 0);
    fill(fa, 1, 'E', 1);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && sw == 0 && strcmp(fh_tail_name(t), name_b) == 0);
    fh_tail_close(t);
    finish();
}

static void test_truncate(void) {
    char root[512], d[600], f[700];
    uint8_t buf[64];
    int sw = 9;
    fh_tail *t;
    begin("truncation restarts at offset 0");
    root_new(root, sizeof root);
    sdrs(d, sizeof d, root, "flight0001");
    path(f, sizeof f, d, "S2Whole-0001-00.log");
    fill(f, 50, 'o', 0);
    t = fh_tail_open(root);
    fill(f, 10, 'a', 1);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 10 && fh_tail_offset(t) == 60);
    EXPECT(truncate(f, 0) == 0);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && fh_tail_offset(t) == 0);
    fill(f, 7, 'b', 1);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 7 && buf[0] == 'b' && fh_tail_offset(t) == 7 && sw == 0);
    EXPECT(truncate(f, 3) == 0);
    fill(f, 2, 'c', 1);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 5 && buf[2] == 'b' && buf[3] == 'c');
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && sw == 0);
    fh_tail_close(t);
    finish();
}

static int can_deny(const char *file) {
    int fd;
    chmod(file, 0);
    fd = open(file, O_RDONLY);
    if (fd >= 0) { close(fd); chmod(file, 0644); return 0; }
    return 1;
}

static void test_denied(void) {
    char root[512], d[600], f[700];
    uint8_t buf[64];
    int sw = 9;
    fh_tail *t;
    begin("unreadable: file and directory, errno kept, recovers");
    root_new(root, sizeof root);
    sdrs(d, sizeof d, root, "flight0001");
    path(f, sizeof f, d, "S2Whole-0001-00.log");
    fill(f, 30, 'o', 0);
    if (!can_deny(f)) {
        printf("  skipped: this user can read a mode 000 file\n");
        finish();
        return;
    }
    t = fh_tail_open(root);
    EXPECT(t != NULL);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_DENIED && errno == EACCES);
    EXPECT(strcmp(fh_tail_name(t), "S2Whole-0001-00.log") == 0);
    errno = 0;
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_DENIED && errno == EACCES);
    chmod(f, 0644);
    fill(f, 5, 'n', 1);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 5 && buf[0] == 'n' && sw == 0);
    EXPECT(fh_tail_offset(t) == 35);
    fh_tail_close(t);

    root_new(root, sizeof root);
    sdrs(d, sizeof d, root, "flight0001");
    path(f, sizeof f, d, "S2Whole-0001-00.log");
    fill(f, 12, 'o', 0);
    chmod(d, 0);
    t = fh_tail_open(root);
    EXPECT(t != NULL);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_DENIED && errno == EACCES);
    chmod(d, 0755);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 12 && sw == 0);
    fh_tail_close(t);

    root_new(root, sizeof root);
    sdrs(d, sizeof d, root, "flight0001");
    path(f, sizeof f, d, "S2Whole-0001-00.log");
    fill(f, 12, 'o', 0);
    t = fh_tail_open(root);
    {
        char d2[600], f2[700];
        sdrs(d2, sizeof d2, root, "flight0002");
        path(f2, sizeof f2, d2, "S2Whole-0002-00.log");
        fill(f2, 6, 'B', 0);
        chmod(f2, 0);
        wait_rescan();
        EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_DENIED && errno == EACCES && sw == 1);
        chmod(f2, 0644);
        EXPECT(poll_n(t, buf, sizeof buf, &sw) == 6 && sw == 0 && buf[0] == 'B');
    }
    fh_tail_close(t);
    finish();
}

static void test_gone(void) {
    char root[512], d[600], f[700], f1[700];
    uint8_t buf[64];
    int sw = 9;
    fh_tail *t;
    begin("deleted file ends in NOFILE, a later file is read from its start");
    root_new(root, sizeof root);
    sdrs(d, sizeof d, root, "flight0001");
    path(f, sizeof f, d, "S2Whole-0001-00.log");
    fill(f, 20, 'o', 0);
    t = fh_tail_open(root);
    EXPECT(unlink(f) == 0);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_NOFILE && errno == ENOENT);
    EXPECT(fh_tail_name(t) == NULL);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_NOFILE);
    path(f1, sizeof f1, d, "S2Whole-0001-01.log");
    fill(f1, 9, 'k', 0);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 9 && sw == 0 && strcmp(fh_tail_name(t), "S2Whole-0001-01.log") == 0);
    EXPECT(unlink(f1) == 0);
    fill(f1, 4, 'j', 0);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 4 && sw == 1 && buf[0] == 'j');
    EXPECT(unlink(f1) == 0);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == FH_TAIL_NOFILE);
    fill(f1, 2, 'q', 0);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 2 && buf[0] == 'q');
    fh_tail_close(t);
    finish();
}

static void test_chain(void) {
    char root[512], d[600], f[700];
    uint8_t buf[50];
    fh_tail *t;
    fh_s2w p;
    s2w_buf b, pre;
    fh_s2w_level all[64];
    int sw, n, cnt = 0, total = 0, ch;
    begin("tail into the parser: records cut by the poll size come out whole");
    root_new(root, sizeof root);
    sdrs(d, sizeof d, root, "flight0001");
    path(f, sizeof f, d, "S2Whole-0001-00.log");
    s2w_init(&b); s2w_init(&pre);
    s2w_filler(&pre, 1, 0x5063, 50);
    s2w_write_file(f, &pre);
    t = fh_tail_open(root);
    fh_s2w_init(&p);
    for (unsigned tick = 100; tick < 140; tick++) {
        int q[4] = { -40 - (int)(tick - 100), -50, -60, -127 };
        s2w_level_6231(&b, tick, q);
        s2w_level_6085(&b, tick, q);
        if (tick % 7 == 0) s2w_chan_6044(&b, tick, 5695);
    }
    put(f, b.d, b.n, 1);
    while ((n = poll_n(t, buf, sizeof buf, &sw)) > 0) {
        total += n;
        cnt += fh_s2w_feed(&p, buf, n, all + cnt, 64 - cnt, &ch);
    }
    EXPECT(n == 0 && total == (int)b.n);
    cnt += fh_s2w_end(&p, all + cnt, 64 - cnt);
    EXPECT(cnt == 40 && all[0].tick == 100 && all[39].tick == 139);
    EXPECT(all[39].dbm[0] == -79 && all[39].dbm[3] == -127);
    EXPECT(p.mhz == 5695 && p.skipped == 0 && p.records == 40 * 2 + 5);
    fh_tail_close(t);
    s2w_free(&b); s2w_free(&pre);
    finish();
}

/* DJI's logger ends a boot's log at file 99: at its cap and idle it is full; an earlier file at its cap, or file 99
 * still short of it, is not. */
static void test_full(void) {
    char root[512], d[600], f98[700], f99[700];
    uint8_t buf[512];
    int sw = 0;
    fh_tail *t;
    begin("the boot's last file at its cap and idle is full");
    root_new(root, sizeof root);
    sdrs(d, sizeof d, root, "flight0367");
    path(f98, sizeof f98, d, "S2Whole-0367-98.log");
    path(f99, sizeof f99, d, "S2Whole-0367-99.log");
    fill(f98, 10, 'a', 0);
    EXPECT(truncate(f98, 104862952) == 0);
    t = fh_tail_open(root);
    EXPECT(t && !strcmp(fh_tail_name(t), "S2Whole-0367-98.log") && fh_tail_offset(t) == 104862952);
    wait_ms(FH_TAIL_FULL_IDLE_MS + 200);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && !fh_tail_full(t) && fh_tail_idle_ms(t) >= FH_TAIL_FULL_IDLE_MS);
    fill(f99, 10, 'b', 0);
    EXPECT(truncate(f99, FH_TAIL_FILE_CAP - 300) == 0);
    wait_rescan();
    EXPECT(poll_n(t, buf, sizeof buf, &sw) > 0 && sw == 1 && !strcmp(fh_tail_name(t), "S2Whole-0367-99.log"));
    static uint8_t big[1 << 20];
    while (poll_n(t, big, sizeof big, &sw) > 0) {}
    wait_ms(FH_TAIL_FULL_IDLE_MS + 200);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && !fh_tail_full(t));
    fill(f99, 400, 'c', 1);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 400 && !fh_tail_full(t) && fh_tail_idle_ms(t) < 1000);
    wait_ms(FH_TAIL_FULL_IDLE_MS + 200);
    EXPECT(poll_n(t, buf, sizeof buf, &sw) == 0 && fh_tail_full(t));
    fh_tail_close(t);
    finish();
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    snprintf(base, sizeof base, "%s/fh-tail-test-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(base)) { printf("FAIL no temp directory\n"); return 1; }
    test_missing();
    test_end_start();
    test_newest();
    test_rotate("flight0001", "S2Whole-0001-00.log", "flight0001", "S2Whole-0001-01.log", (1u << 16 | 1), "rotation to the next file number");
    test_rotate("flight0001", "S2Whole-0001-07.log", "flight0002", "S2Whole-0002-00.log", (2u << 16), "a new flight directory");
    test_truncate();
    test_denied();
    test_gone();
    test_chain();
    test_full();
    nftw(base, rm_cb, 16, FTW_DEPTH | FTW_PHYS);
    printf(fails ? "FAIL fh_tail_test: %d\n" : "PASS fh_tail_test\n", fails);
    return fails != 0;
}
