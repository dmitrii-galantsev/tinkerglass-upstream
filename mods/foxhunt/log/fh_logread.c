// SPDX-License-Identifier: AGPL-3.0-or-later
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "fh_logread.h"

struct fh_logread {
    char dir[PATH_MAX];
    int *chunks, nchunks, next;
    uint8_t *buf;
    size_t len, pos;
    uint64_t skipped;
};

static int cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

fh_logread *fh_logread_open(const char *session_dir) {
    if (!session_dir || strlen(session_dir) >= PATH_MAX) return NULL;
    DIR *d = opendir(session_dir);
    if (!d) return NULL;
    fh_logread *r = calloc(1, sizeof *r);
    if (!r) {
        closedir(d);
        return NULL;
    }
    strcpy(r->dir, session_dir);
    int cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        int k;
        char tail;
        if (sscanf(e->d_name, "fh-%d.fh%c", &k, &tail) != 2 || tail != 'l' || k < 0) continue;
        char want[40];
        snprintf(want, sizeof want, "fh-%03d.fhl", k);
        if (strcmp(want, e->d_name)) continue;
        if (r->nchunks == cap) {
            cap = cap ? cap * 2 : 8;
            int *n = realloc(r->chunks, (size_t)cap * sizeof *n);
            if (!n) break;
            r->chunks = n;
        }
        r->chunks[r->nchunks++] = k;
    }
    closedir(d);
    if (r->nchunks) qsort(r->chunks, (size_t)r->nchunks, sizeof *r->chunks, cmp_int);
    return r;
}

static int load_next(fh_logread *r) {
    free(r->buf);
    r->buf = NULL;
    r->len = r->pos = 0;
    while (r->next < r->nchunks) {
        char p[PATH_MAX + 40];
        snprintf(p, sizeof p, "%s/fh-%03d.fhl", r->dir, r->chunks[r->next++]);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        off_t size = lseek(fd, 0, SEEK_END);
        if (size <= 0 || lseek(fd, 0, SEEK_SET) < 0) {
            close(fd);
            continue;
        }
        uint8_t *b = malloc((size_t)size);
        size_t got = 0;
        while (b && got < (size_t)size) {
            ssize_t n = read(fd, b + got, (size_t)size - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        close(fd);
        if (!b || !got) {
            free(b);
            continue;
        }
        r->buf = b;
        r->len = got;
        return 1;
    }
    return 0;
}

int fh_logread_next(fh_logread *r, fh_rec *out) {
    if (!r) return 0;
    for (;;) {
        if (!r->buf && !load_next(r)) return 0;
        while (r->pos < r->len) {
            const uint8_t *p = r->buf + r->pos;
            size_t left = r->len - r->pos;
            if (p[0] != FH_REC_MAGIC0 || (left > 1 && p[1] != FH_REC_MAGIC1)) {
                const uint8_t *f = memchr(p + 1, FH_REC_MAGIC0, left - 1);
                size_t skip = f ? (size_t)(f - p) : left;
                r->skipped += skip;
                r->pos += skip;
                continue;
            }
            if (left < FH_REC_HEAD + FH_REC_TAIL) {
                r->skipped += left;
                r->pos = r->len;
                break;
            }
            int len = p[4] | p[5] << 8;
            size_t total = (size_t)FH_REC_HEAD + (size_t)len + FH_REC_TAIL;
            if (len > FH_REC_PAYLOAD_MAX || total > left ||
                fh_crc16(p, total - FH_REC_TAIL, 0xffff) != (uint16_t)(p[total - 2] | p[total - 1] << 8)) {
                r->skipped++;
                r->pos++;
                continue;
            }
            out->type = p[2];
            out->flags = p[3];
            out->len = len;
            uint64_t t = 0;
            for (int i = 0; i < 8; i++) t |= (uint64_t)p[6 + i] << (8 * i);
            out->t_us = t;
            out->payload = p + FH_REC_HEAD;
            r->pos += total;
            return 1;
        }
        free(r->buf);
        r->buf = NULL;
    }
}

uint64_t fh_logread_skipped(const fh_logread *r) { return r ? r->skipped : 0; }

void fh_logread_close(fh_logread *r) {
    if (!r) return;
    free(r->buf);
    free(r->chunks);
    free(r);
}
