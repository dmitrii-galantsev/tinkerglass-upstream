// SPDX-License-Identifier: AGPL-3.0-or-later
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "fh_tail.h"
#include "tg_foxhunt_contract.h"

#define RESCAN_MS 1000
#define DIR_PREFIX "flight"
#define FILE_PREFIX TG_FILE_FOXHUNT_SDR_PREFIX
#define FILE_SUFFIX ".log"

typedef struct { char path[1024]; char dir[128]; char name[128]; unsigned long flight, nn; } cand;

struct fh_tail {
    char root[512];
    int fd;
    cand cur, next, floor;
    int have_cur, have_next, have_floor, gone;
    uint64_t off, scan_ms, grew_ms;
    int last, last_errno;
};

static int fail(int r, int e) { errno = e; return r; }

static int map_errno(int e) {
    if (e == ENOENT || e == ENOTDIR) return FH_TAIL_NOFILE;
    if (e == EACCES || e == EPERM) return FH_TAIL_DENIED;
    return FH_TAIL_IO;
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Digit runs compare by value, so flight9 sorts before flight10. */
static int natcmp(const char *a, const char *b) {
    const char *x = a, *y = b;
    while (*x && *y) {
        if (*x >= '0' && *x <= '9' && *y >= '0' && *y <= '9') {
            const char *xe, *ye;
            while (*x == '0') x++;
            while (*y == '0') y++;
            for (xe = x; *xe >= '0' && *xe <= '9'; xe++) {}
            for (ye = y; *ye >= '0' && *ye <= '9'; ye++) {}
            if (xe - x != ye - y) return (xe - x) < (ye - y) ? -1 : 1;
            for (; x < xe; x++, y++) if (*x != *y) return *x < *y ? -1 : 1;
        } else {
            if (*x != *y) return (unsigned char)*x < (unsigned char)*y ? -1 : 1;
            x++; y++;
        }
    }
    if (*x || *y) return *x ? 1 : -1;
    return strcmp(a, b);
}

static int parse_name(const char *s, unsigned long *flight, unsigned long *nn) {
    unsigned long v[2];
    size_t pl = strlen(FILE_PREFIX);
    if (strncmp(s, FILE_PREFIX, pl)) return 0;
    s += pl;
    for (int k = 0; k < 2; k++) {
        int digits = 0;
        v[k] = 0;
        for (; *s >= '0' && *s <= '9'; s++, digits++) if (v[k] < 100000000ul) v[k] = v[k] * 10 + (unsigned long)(*s - '0');
        if (!digits) return 0;
        if (k == 0) { if (*s != '-') return 0; s++; }
    }
    if (strcmp(s, FILE_SUFFIX)) return 0;
    *flight = v[0]; *nn = v[1];
    return 1;
}

static int cand_cmp(const cand *a, const cand *b) {
    int c = natcmp(a->dir, b->dir);
    if (c) return c;
    if (a->flight != b->flight) return a->flight < b->flight ? -1 : 1;
    if (a->nn != b->nn) return a->nn < b->nn ? -1 : 1;
    return strcmp(a->name, b->name);
}

static int newest_in(const char *root, const char *dir, cand *out) {
    char path[1024];
    DIR *d;
    struct dirent *e;
    int have = 0;
    if (snprintf(path, sizeof path, "%s/%s/" TG_FILE_FOXHUNT_SDR_DIR, root, dir) >= (int)sizeof path) return fail(FH_TAIL_IO, ENAMETOOLONG);
    d = opendir(path);
    if (!d) return fail(map_errno(errno), errno);
    while ((e = readdir(d))) {
        cand c;
        if (!parse_name(e->d_name, &c.flight, &c.nn)) continue;
        if (strlen(e->d_name) >= sizeof c.name || strlen(dir) >= sizeof c.dir) continue;
        strcpy(c.name, e->d_name);
        strcpy(c.dir, dir);
        if (!have || cand_cmp(&c, out) > 0) { *out = c; have = 1; }
    }
    closedir(d);
    if (!have) return fail(FH_TAIL_NOFILE, ENOENT);
    if (snprintf(out->path, sizeof out->path, "%s/%s", path, out->name) >= (int)sizeof out->path) return fail(FH_TAIL_IO, ENAMETOOLONG);
    return 0;
}

/* The greatest flight directory that holds a matching file; an empty newer one does not hide the older log. */
static int find_newest(const char *root, cand *out) {
    char bound[128] = "";
    int have_bound = 0;
    for (int iter = 0; iter < 16; iter++) {
        char best[128];
        int have_best = 0, r;
        struct dirent *e;
        DIR *d = opendir(root);
        if (!d) return fail(map_errno(errno), errno);
        while ((e = readdir(d))) {
            if (strncmp(e->d_name, DIR_PREFIX, strlen(DIR_PREFIX)) || strlen(e->d_name) >= sizeof best) continue;
            if (have_bound && natcmp(e->d_name, bound) >= 0) continue;
            if (!have_best || natcmp(e->d_name, best) > 0) { strcpy(best, e->d_name); have_best = 1; }
        }
        closedir(d);
        if (!have_best) return fail(FH_TAIL_NOFILE, ENOENT);
        r = newest_in(root, best, out);
        if (r != FH_TAIL_NOFILE) return r;
        strcpy(bound, best);
        have_bound = 1;
    }
    return fail(FH_TAIL_NOFILE, ENOENT);
}

static void select_cand(fh_tail *t, const cand *c) {
    t->cur = *c; t->floor = *c;
    t->have_cur = t->have_floor = 1;
    t->have_next = 0; t->gone = 0;
    t->off = 0;
    t->grew_ms = mono_ms();
}

static int path_missing(const char *path) {
    struct stat st;
    return stat(path, &st) < 0 && errno == ENOENT;
}

static void rescan(fh_tail *t, uint64_t now) {
    cand c;
    int r = find_newest(t->root, &c);
    int e = errno;
    t->scan_ms = now;
    if (!t->have_cur) {
        if (r == 0 && (!t->have_floor || cand_cmp(&c, &t->floor) >= 0)) {
            select_cand(t, &c);
            t->last = 0;
        } else {
            t->last = r ? r : FH_TAIL_NOFILE;
            t->last_errno = r ? e : ENOENT;
        }
        return;
    }
    if (r == 0) {
        int cmp = cand_cmp(&c, &t->cur);
        if (cmp > 0) {
            t->next = c; t->have_next = 1;
        } else if (cmp == 0 && t->fd >= 0) {
            struct stat a, b;
            if (fstat(t->fd, &a) == 0 && stat(c.path, &b) == 0 && (a.st_ino != b.st_ino || a.st_dev != b.st_dev)) {
                t->next = c; t->have_next = 1;
            }
        } else if (cmp < 0 && !t->have_next) {
            t->gone = path_missing(t->cur.path);
        }
    } else if (r == FH_TAIL_NOFILE && !t->have_next) {
        t->gone = path_missing(t->cur.path);
    }
}

static int open_cur(fh_tail *t) {
    struct stat st;
    int fd = open(t->cur.path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail(map_errno(errno), errno);
    if (fstat(fd, &st) == 0 && (uint64_t)st.st_size < t->off) t->off = 0;
    if (t->off && lseek(fd, (off_t)t->off, SEEK_SET) < 0) {
        int e = errno;
        close(fd);
        return fail(FH_TAIL_IO, e);
    }
    t->fd = fd;
    return 0;
}

fh_tail *fh_tail_open(const char *blackbox_root) {
    fh_tail *t;
    if (!blackbox_root || strlen(blackbox_root) >= sizeof t->root) return NULL;
    t = calloc(1, sizeof *t);
    if (!t) return NULL;
    strcpy(t->root, blackbox_root);
    t->fd = -1;
    t->last = FH_TAIL_NOFILE; t->last_errno = ENOENT;
    rescan(t, mono_ms());
    if (t->have_cur) {
        struct stat st;
        if (stat(t->cur.path, &st) == 0) t->off = (uint64_t)st.st_size;
        open_cur(t);
    }
    return t;
}

int fh_tail_poll(fh_tail *t, uint8_t *out, int max, int *switched) {
    uint64_t now = mono_ms();
    if (switched) *switched = 0;
    if (!t || !out || max < 0) return fail(FH_TAIL_IO, EINVAL);
    if (now - t->scan_ms >= RESCAN_MS) rescan(t, now);
    for (;;) {
        struct stat st;
        ssize_t n;
        if (!t->have_cur) return fail(t->last, t->last_errno);
        if (t->fd < 0 && t->have_next) {
            t->cur = t->next; t->floor = t->next;
            t->have_next = 0; t->gone = 0; t->off = 0;
            t->grew_ms = now;
            if (switched) *switched = 1;
        }
        if (t->fd < 0) {
            int r = open_cur(t);
            if (r < 0) {
                int e = errno;
                if (r == FH_TAIL_NOFILE) { t->have_cur = 0; t->last = r; t->last_errno = e; }
                return fail(r, e);
            }
        }
        if (fstat(t->fd, &st) == 0 && (uint64_t)st.st_size < t->off) {
            if (lseek(t->fd, 0, SEEK_SET) < 0) return fail(FH_TAIL_IO, errno);
            t->off = 0;
        }
        if (max == 0) return 0;
        do n = read(t->fd, out, (size_t)max); while (n < 0 && errno == EINTR);
        if (n < 0) return fail(FH_TAIL_IO, errno);
        if (n > 0) { t->off += (uint64_t)n; t->grew_ms = now; return (int)n; }
        if (t->have_next) {
            close(t->fd);
            t->fd = -1;
            continue;
        }
        if (t->gone) {
            close(t->fd);
            t->fd = -1;
            t->have_cur = 0; t->gone = 0;
            t->last = FH_TAIL_NOFILE; t->last_errno = ENOENT;
            return fail(FH_TAIL_NOFILE, ENOENT);
        }
        return 0;
    }
}

uint64_t fh_tail_idle_ms(const fh_tail *t) { return t && t->have_cur ? mono_ms() - t->grew_ms : 0; }

int fh_tail_full(const fh_tail *t) {
    return t && t->have_cur && !t->have_next && t->cur.nn >= FH_TAIL_LAST_NN && t->off >= FH_TAIL_FILE_CAP &&
           fh_tail_idle_ms(t) >= FH_TAIL_FULL_IDLE_MS;
}

const char *fh_tail_name(const fh_tail *t) { return t && t->have_cur ? t->cur.name : NULL; }
uint64_t fh_tail_offset(const fh_tail *t) { return t && t->have_cur ? t->off : 0; }
uint32_t fh_tail_file_id(const fh_tail *t) {
    if (!t || !t->have_cur) return 0;
    return (uint32_t)((t->cur.flight & 0xffff) << 16 | (t->cur.nn > 0xffff ? 0xffff : t->cur.nn));
}

void fh_tail_close(fh_tail *t) {
    if (!t) return;
    if (t->fd >= 0) close(t->fd);
    free(t);
}
