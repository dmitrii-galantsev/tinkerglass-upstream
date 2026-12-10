// SPDX-License-Identifier: AGPL-3.0-or-later
#include "iqrec.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t th;
    uint8_t *ring;
    size_t size;
    uint64_t head, tail;
    int fd, quit, started;
    iqrec_stats_t st;
} W = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .fd = -1 };

#ifdef IQREC_TEST
static pthread_mutex_t stall = PTHREAD_MUTEX_INITIALIZER;
void iqrec_test_stall(int on) { if (on) pthread_mutex_lock(&stall); else pthread_mutex_unlock(&stall); }
#endif

static int put_all(int fd, const uint8_t *p, size_t n) {
    while (n) {
        const ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static void *writer(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&W.mu);
        while (W.head == W.tail && !W.quit) pthread_cond_wait(&W.cv, &W.mu);
        const uint64_t head = W.head, tail = W.tail;
        const int quit = W.quit, failed = W.st.failed;
        pthread_mutex_unlock(&W.mu);
        if (head == tail && quit) return NULL;
#ifdef IQREC_TEST
        pthread_mutex_lock(&stall); pthread_mutex_unlock(&stall);
#endif
        const size_t at = (size_t)(tail % W.size), n = (size_t)(head - tail), first = n < W.size - at ? n : W.size - at;
        const int bad = failed || put_all(W.fd, W.ring + at, first) < 0 || (n > first && put_all(W.fd, W.ring, n - first) < 0);
        pthread_mutex_lock(&W.mu);
        W.tail = head;
        W.st.failed |= bad;
        pthread_cond_broadcast(&W.cv);
        pthread_mutex_unlock(&W.mu);
    }
}

int iqrec_open(const char *path, size_t ring) {
    W.fd = strcmp(path, "-") ? open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : dup(STDOUT_FILENO);
    if (W.fd < 0) return -1;
    if (!strcmp(path, "-")) dup2(STDERR_FILENO, STDOUT_FILENO);     /* the picture's own printing stays out of the stream */
    if (!(W.ring = malloc(ring))) return -1;
    W.size = ring;
    W.head = W.tail = 0;
    W.quit = 0;
    memset(&W.st, 0, sizeof W.st);
    W.started = pthread_create(&W.th, NULL, writer, NULL) == 0;
    return W.started ? 0 : -1;
}

void iqrec_put(const struct iqp_frame_hdr *h) {
    if (!W.started) return;
    const size_t n = sizeof *h + h->n, at = (size_t)(W.head % W.size), first = n < W.size - at ? n : W.size - at;
    pthread_mutex_lock(&W.mu);
    if (W.size - (size_t)(W.head - W.tail) < n) {
        W.st.dropped++;
        W.st.dropped_bytes += n;
        pthread_mutex_unlock(&W.mu);
        return;
    }
    pthread_mutex_unlock(&W.mu);
    memcpy(W.ring + at, h, first);
    memcpy(W.ring, (const uint8_t *)h + first, n - first);
    pthread_mutex_lock(&W.mu);
    W.head += n;
    W.st.frames++;
    W.st.bytes += n;
    pthread_cond_signal(&W.cv);
    pthread_mutex_unlock(&W.mu);
}

void iqrec_close(iqrec_stats_t *s) {
    if (W.started) {
        pthread_mutex_lock(&W.mu);
        W.quit = 1;
        pthread_cond_broadcast(&W.cv);
        pthread_mutex_unlock(&W.mu);
        pthread_join(W.th, NULL);
        W.started = 0;
    }
    if (W.fd >= 0) close(W.fd);
    W.fd = -1;
    free(W.ring);
    W.ring = NULL;
    if (s) *s = W.st;
}

int iqrec_read(FILE *fp, void *buf, size_t cap) {
    struct iqp_frame_hdr *h = buf;
    if (fread(h, sizeof *h, 1, fp) != 1) return 0;
    if (h->magic != IQP_MAGIC || h->n + sizeof *h > cap || fread(h + 1, 1, h->n, fp) != h->n) return -1;
    return 1;
}
