// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include "fieldrec.h"
#include "omx.h"
#include "tg_contract.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum { IN_BUFS = 8, OUT_BUFS = 6, PENDING = 64, FRAGMENT = 60, JOBS = 16 };

typedef struct { uint64_t at; uint32_t size; uint8_t key; } sample_t;
typedef struct { uint8_t *b; size_t n, cap; } buf_t;

static struct {
    int sock, out, wake[2];
    uint8_t *ring;
    unsigned slots;
    pthread_mutex_t mu;
    omx_buffer_t *free_in[IN_BUFS], *done_out[OUT_BUFS * 4];
    int n_free_in, n_done_out, state, error;
    uint64_t pending[PENDING], first;
    unsigned head, tail;
    int width, height, pal, woven;
    uint8_t sps[128], pps[64];
    size_t sps_n, pps_n;
    uint64_t at;
    sample_t samples[FRAGMENT];
    buf_t media;
    unsigned n, fragments, pictures;
    uint64_t last_field, last_us;
} E = { .mu = PTHREAD_MUTEX_INITIALIZER, .state = -1 };

static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

#ifndef FIELD_REC_TEST
static void wake(void) { char c = 0; if (write(E.wake[1], &c, 1) < 0) {} }
#endif

static int put(const void *data, size_t n) {
    const uint8_t *p = data;
    while (n) {
        ssize_t k = write(E.out, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        p += k;
        n -= (size_t)k;
        E.at += (uint64_t)k;
    }
    return 0;
}

static void grow(buf_t *b, size_t n) {
    if (b->n + n <= b->cap) return;
    b->cap = (b->n + n) * 2;
    b->b = realloc(b->b, b->cap);
    if (!b->b) _exit(4);
}
static void bytes(buf_t *b, const void *p, size_t n) { grow(b, n); memcpy(b->b + b->n, p, n); b->n += n; }
static void u8(buf_t *b, unsigned v) { uint8_t x = (uint8_t)v; bytes(b, &x, 1); }
static void u16(buf_t *b, unsigned v) { u8(b, v >> 8); u8(b, v); }
static void u32(buf_t *b, uint32_t v) { u16(b, v >> 16); u16(b, v & 0xffff); }
static void u64(buf_t *b, uint64_t v) { u32(b, (uint32_t)(v >> 32)); u32(b, (uint32_t)v); }
static void zeros(buf_t *b, size_t n) { grow(b, n); memset(b->b + b->n, 0, n); b->n += n; }
static size_t open_box(buf_t *b, const char *type) { const size_t at = b->n; u32(b, 0); bytes(b, type, 4); return at; }
static void close_box(buf_t *b, size_t at) {
    const uint32_t n = (uint32_t)(b->n - at);
    b->b[at] = (uint8_t)(n >> 24); b->b[at + 1] = (uint8_t)(n >> 16); b->b[at + 2] = (uint8_t)(n >> 8); b->b[at + 3] = (uint8_t)n;
}
static void full(buf_t *b, unsigned version, unsigned flags) { u8(b, version); u8(b, flags >> 16); u16(b, flags & 0xffff); }
static void matrix(buf_t *b) { u32(b, 0x10000); u32(b, 0); u32(b, 0); u32(b, 0); u32(b, 0x10000); u32(b, 0); u32(b, 0); u32(b, 0); u32(b, 0x40000000); }

/* One picture per field (59.94 or 50 a second), or per woven pair of fields (29.97 or 25) */
static uint32_t timescale(void) { return (E.pal ? 50 : 60000) >> E.woven; }
static uint32_t field_units(void) { return E.pal ? 1 : 1001; }

static int mp4_init(void) {
    buf_t b = { 0 };
    const size_t ftyp = open_box(&b, "ftyp");
    bytes(&b, "iso6", 4); u32(&b, 0x200); bytes(&b, "iso6isomavc1mp41", 16);
    close_box(&b, ftyp);
    const size_t moov = open_box(&b, "moov");
    size_t x = open_box(&b, "mvhd");
    full(&b, 0, 0); u32(&b, 0); u32(&b, 0); u32(&b, 1000); u32(&b, 0); u32(&b, 0x10000); u16(&b, 0x100); zeros(&b, 10);
    matrix(&b); zeros(&b, 24); u32(&b, 2);
    close_box(&b, x);
    const size_t trak = open_box(&b, "trak");
    x = open_box(&b, "tkhd");
    full(&b, 0, 3); u32(&b, 0); u32(&b, 0); u32(&b, 1); u32(&b, 0); u32(&b, 0); zeros(&b, 8); u16(&b, 0); u16(&b, 0);
    u16(&b, 0); u16(&b, 0); matrix(&b); u32(&b, (uint32_t)E.height * 4 / 3 << 16); u32(&b, (uint32_t)E.height << 16);
    close_box(&b, x);
    const size_t mdia = open_box(&b, "mdia");
    x = open_box(&b, "mdhd");
    full(&b, 0, 0); u32(&b, 0); u32(&b, 0); u32(&b, timescale()); u32(&b, 0); u16(&b, 0x55c4); u16(&b, 0);
    close_box(&b, x);
    x = open_box(&b, "hdlr");
    full(&b, 0, 0); u32(&b, 0); bytes(&b, "vide", 4); zeros(&b, 12); bytes(&b, "Analog\0", 7);
    close_box(&b, x);
    const size_t minf = open_box(&b, "minf");
    x = open_box(&b, "vmhd"); full(&b, 0, 1); zeros(&b, 8); close_box(&b, x);
    const size_t dinf = open_box(&b, "dinf"), dref = open_box(&b, "dref");
    full(&b, 0, 0); u32(&b, 1);
    x = open_box(&b, "url "); full(&b, 0, 1); close_box(&b, x);
    close_box(&b, dref); close_box(&b, dinf);
    const size_t stbl = open_box(&b, "stbl"), stsd = open_box(&b, "stsd");
    full(&b, 0, 0); u32(&b, 1);
    const size_t avc1 = open_box(&b, "avc1");
    zeros(&b, 6); u16(&b, 1); zeros(&b, 16); u16(&b, (unsigned)E.width); u16(&b, (unsigned)E.height);
    u32(&b, 0x480000); u32(&b, 0x480000); u32(&b, 0); u16(&b, 1); zeros(&b, 32); u16(&b, 0x18); u16(&b, 0xffff);
    x = open_box(&b, "avcC");
    u8(&b, 1); u8(&b, E.sps_n > 3 ? E.sps[1] : 100); u8(&b, E.sps_n > 3 ? E.sps[2] : 0); u8(&b, E.sps_n > 3 ? E.sps[3] : 40);
    u8(&b, 0xff); u8(&b, 0xe1); u16(&b, (unsigned)E.sps_n); bytes(&b, E.sps, E.sps_n); u8(&b, 1); u16(&b, (unsigned)E.pps_n); bytes(&b, E.pps, E.pps_n);
    close_box(&b, x);
    x = open_box(&b, "pasp"); u32(&b, (uint32_t)E.height * 4); u32(&b, (uint32_t)E.width * 3); close_box(&b, x);
    close_box(&b, avc1);
    close_box(&b, stsd);
    const char *const tables[] = { "stts", "stsc", "stsz", "stco" };
    for (unsigned i = 0; i < 4; i++) {
        x = open_box(&b, tables[i]); full(&b, 0, 0); u32(&b, 0); if (i == 2) u32(&b, 0); close_box(&b, x);
    }
    close_box(&b, stbl); close_box(&b, minf); close_box(&b, mdia); close_box(&b, trak);
    const size_t mvex = open_box(&b, "mvex");
    x = open_box(&b, "trex"); full(&b, 0, 0); u32(&b, 1); u32(&b, 1); zeros(&b, 12); close_box(&b, x);
    close_box(&b, mvex); close_box(&b, moov);
    const int r = put(b.b, b.n);
    free(b.b);
    return r;
}

/* The card is written by a thread of its own: a sync of the card held the encoder's loop for tens of ms at a time,
 * the writer's ring filled meanwhile and fields were lost */
typedef struct { buf_t head, media; int init; } job_t;
static struct {
    pthread_mutex_t mu;
    pthread_cond_t more, room;
    job_t q[JOBS];
    unsigned in, out;
    int started, done, error;
    pthread_t thread;
} W = { .mu = PTHREAD_MUTEX_INITIALIZER, .more = PTHREAD_COND_INITIALIZER, .room = PTHREAD_COND_INITIALIZER };

static void *card(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&W.mu);
        while (W.in == W.out && !W.done) pthread_cond_wait(&W.more, &W.mu);
        if (W.in == W.out) { pthread_mutex_unlock(&W.mu); return NULL; }
        job_t j = W.q[W.out % JOBS];
        const int failed = W.error;
        pthread_mutex_unlock(&W.mu);
        int ok = !failed && (!j.init || mp4_init() == 0);
        const off_t type = (off_t)E.at + 4;
        ok = ok && put(j.head.b, j.head.n) == 0 && put(j.media.b, j.media.n) == 0 && fdatasync(E.out) == 0 &&
             pwrite(E.out, "moof", 4, type) == 4;
        free(j.head.b);
        free(j.media.b);
        pthread_mutex_lock(&W.mu);
        W.out++;
        if (!ok) W.error = 1;
        pthread_cond_signal(&W.room);
        pthread_mutex_unlock(&W.mu);
    }
}

static int card_start(void) {
    W.started = pthread_create(&W.thread, NULL, card, NULL) == 0;
    return W.started ? 0 : -1;
}

static int card_end(void) {
    if (!W.started) return 0;
    pthread_mutex_lock(&W.mu);
    W.done = 1;
    pthread_cond_signal(&W.more);
    pthread_mutex_unlock(&W.mu);
    pthread_join(W.thread, NULL);
    W.started = 0;
    return W.error ? -1 : 0;
}

static int fragment(uint64_t next) {
    if (!E.n) return 0;
    const int init = !E.fragments;
    if (init && (E.sps_n < 4 || !E.pps_n || !E.samples[0].key)) return -1;
    buf_t b = { 0 };
    size_t moof = open_box(&b, "free"), x = open_box(&b, "mfhd");
    full(&b, 0, 0); u32(&b, ++E.fragments); close_box(&b, x);
    size_t traf = open_box(&b, "traf");
    x = open_box(&b, "tfhd"); full(&b, 0, 0x020000); u32(&b, 1); close_box(&b, x);
    x = open_box(&b, "tfdt"); full(&b, 1, 0); u64(&b, E.samples[0].at * field_units()); close_box(&b, x);
    x = open_box(&b, "trun"); full(&b, 0, 0x701); u32(&b, E.n); u32(&b, (uint32_t)(b.n + 4 + 12 * E.n + 8));
    for (unsigned i = 0; i < E.n; i++) {
        sample_t s = E.samples[i];
        u32(&b, (uint32_t)((i + 1 == E.n ? next : E.samples[i + 1].at) - s.at) * field_units());
        u32(&b, s.size); u32(&b, s.key ? 0x02000000 : 0x01010000);
    }
    close_box(&b, x); close_box(&b, traf); close_box(&b, moof);
    u32(&b, (uint32_t)E.media.n + 8); bytes(&b, "mdat", 4);
    E.n = 0;
    pthread_mutex_lock(&W.mu);
    while (W.in - W.out == JOBS && !W.error) pthread_cond_wait(&W.room, &W.mu);
    const int failed = W.error;
    if (!failed) {
        W.q[W.in++ % JOBS] = (job_t){ b, E.media, init };
        pthread_cond_signal(&W.more);
    }
    pthread_mutex_unlock(&W.mu);
    if (failed) { free(b.b); free(E.media.b); }
    E.media = (buf_t){ 0 };
    return failed || !W.started ? -1 : 0;
}

static size_t start_code(const uint8_t *d, size_t i, size_t n) {
    if (i + 3 > n) return 0;
    if (d[i] || d[i + 1]) return 0;
    if (d[i + 2] == 1) return 3;
    return i + 4 <= n && d[i + 2] == 0 && d[i + 3] == 1 ? 4 : 0;
}

static size_t next_nal(const uint8_t *d, size_t n, size_t *cursor, const uint8_t **nal) {
    size_t i = *cursor, sc = 0;
    while (i < n && !(sc = start_code(d, i, n))) i++;
    if (!sc) return 0;
    i += sc;
    size_t j = i;
    while (j < n && !start_code(d, j, n)) j++;
    *cursor = j; *nal = d + i;
    return j - i;
}

static void parameters(const uint8_t *config, size_t n) {
    const uint8_t *nal;
    size_t pos = 0, len;
    while ((len = next_nal(config, n, &pos, &nal))) {
        int type = nal[0] & 31;
        if (type == 7 && len <= sizeof E.sps && !E.sps_n) { memcpy(E.sps, nal, len); E.sps_n = len; }
        if (type == 8 && len <= sizeof E.pps && !E.pps_n) { memcpy(E.pps, nal, len); E.pps_n = len; }
    }
}

static int picture_out(int sync, const uint8_t *data, size_t n) {
    if (E.head == E.tail) return -1;
    const uint64_t t_us = E.pending[E.tail++ % PENDING];
    if (E.pictures && (t_us < E.last_us || t_us - E.last_us > 60000000)) return -1;
    E.last_us = t_us;
    uint64_t at = ((t_us - E.first) * timescale() + 500000ull * field_units()) / (1000000ull * field_units());
    if (E.pictures && at <= E.last_field) at = E.last_field + 1;
    if ((E.n == FRAGMENT || (E.n && (!E.fragments || sync))) && fragment(at) < 0) return -1;
    sample_t *s = &E.samples[E.n];
    *s = (sample_t){ .at = at };
    const uint8_t *nal;
    size_t pos = 0, len;
    while ((len = next_nal(data, n, &pos, &nal))) {
        const int type = nal[0] & 31;
        if (type != 7 && type != 8) {
            u32(&E.media, (uint32_t)len); bytes(&E.media, nal, len);
            s->size += 4 + len;
            s->key |= type == 5;
        }
    }
    if (!s->size) return -1;
    E.n++; E.pictures++; E.last_field = at;
    return 0;
}

/* A field into an NV12 picture of twice its lines, each between the field's two nearest lines: tg analog-export
 * scales both fields alike too */
static void to_nv12(const uint8_t *slot, uint8_t *dst, int stride, int slice) {
    const fld_field_t *f = (const fld_field_t *)slot;
    const int lines = (int)f->lines;
    const uint8_t *y = slot + sizeof *f, *cb = y + FLD_W * lines, *cr = cb + FLD_CHROMA_W * lines / 2;
    for (int l = 0; l < 2 * lines; l++) {
        const int pos = 2 * l - 1, a = pos < 0 ? 0 : pos / 4, b = a + 1 < lines ? a + 1 : lines - 1;
        const int w = pos < 0 ? 0 : pos % 4;
        const uint8_t *p = y + a * FLD_W, *q = y + b * FLD_W;
        uint8_t *d = dst + l * stride;
        for (int x = 0; x < FLD_W; x++) d[x] = (uint8_t)((p[x] * (4 - w) + q[x] * w + 2) >> 2);
    }
    uint8_t *uv = dst + stride * slice;
    for (int r = 0; r < lines; r++) {
        const uint8_t *b = cb + (r / 2) * FLD_CHROMA_W, *c = cr + (r / 2) * FLD_CHROMA_W;
        uint8_t *d = uv + r * stride;
        for (int x = 0; x < FLD_CHROMA_W; x++) { d[2 * x] = b[x]; d[2 * x + 1] = c[x]; }
    }
}

/* Two fields, the upper one's lines first, into one NV12 frame; 4:2:0 chroma rows alternate between the fields too */
static void weave_nv12(const uint8_t *upper, const uint8_t *lower, uint8_t *dst, int stride, int slice) {
    const int lines = (int)((const fld_field_t *)upper)->lines;
    const uint8_t *field[2] = { upper + sizeof(fld_field_t), lower + sizeof(fld_field_t) };
    for (int l = 0; l < 2 * lines; l++) memcpy(dst + l * stride, field[l & 1] + (l >> 1) * FLD_W, FLD_W);
    uint8_t *uv = dst + stride * slice;
    for (int r = 0; r < lines; r++) {
        const uint8_t *cb = field[r & 1] + FLD_W * lines + (r >> 1) * FLD_CHROMA_W, *cr = cb + FLD_CHROMA_W * lines / 2;
        uint8_t *d = uv + r * stride;
        for (int x = 0; x < FLD_CHROMA_W; x++) { d[2 * x] = cb[x]; d[2 * x + 1] = cr[x]; }
    }
}

static void fill(uint8_t *dst, const uint8_t *a, const uint8_t *b, int stride, int slice) {
    if (b) weave_nv12(a, b, dst, stride, slice);
    else to_nv12(a, dst, stride, slice);
}

static int port_picture(omx_buffer_t *b) {
    size_t end = (size_t)b->nOffset + b->nFilledLen;
    if (end > b->nAllocLen) return -1;
    if (b->nFlags & OMX_FLAG_EXTRADATA) {
        size_t at = (end + 3) & ~(size_t)3;
        while (at + 20 <= b->nAllocLen) {
            uint32_t x[5];
            memcpy(x, b->pBuffer + at, sizeof x);
            if (x[3] != OMX_EXTRA_CODEC_CONFIG) break;
            if (x[0] < 20 || x[0] > b->nAllocLen - at || x[4] > x[0] - 20) return -1;
            parameters(b->pBuffer + at + 20, x[4]);
            at += x[0];
        }
    }
    return picture_out(b->nFlags & OMX_FLAG_SYNC, b->pBuffer + b->nOffset, b->nFilledLen);
}

#ifndef FIELD_REC_TEST
static omx_component_t *C;
static int (*release_handle)(void *);
static omx_buffer_t *in_bufs[IN_BUFS], *out_bufs[OUT_BUFS];
static int stride, slice;

static int on_event(void *h, void *app, int event, uint32_t d1, uint32_t d2, void *data) {
    (void)h; (void)app; (void)data;
    pthread_mutex_lock(&E.mu);
    if (event == OMX_EVENT_COMMAND_DONE && d1 == OMX_COMMAND_STATE_SET) E.state = (int)d2;
    if (event == OMX_EVENT_ERROR) E.error = (int)d1;
    pthread_mutex_unlock(&E.mu);
    wake();
    return 0;
}

static int on_empty(void *h, void *app, omx_buffer_t *b) {
    (void)h; (void)app;
    pthread_mutex_lock(&E.mu);
    E.free_in[E.n_free_in++] = b;
    pthread_mutex_unlock(&E.mu);
    wake();
    return 0;
}

static int on_fill(void *h, void *app, omx_buffer_t *b) {
    (void)h; (void)app;
    pthread_mutex_lock(&E.mu);
    E.done_out[E.n_done_out++] = b;
    pthread_mutex_unlock(&E.mu);
    wake();
    return 0;
}

static omx_callbacks_t callbacks = { on_event, on_empty, on_fill };

static int wait_state(int state) {
    const uint64_t until = now_ms() + TG_LIMIT_ANALOG_REC_AVC_STOP_MS;
    for (;;) {
        pthread_mutex_lock(&E.mu);
        const int s = E.state, err = E.error;
        pthread_mutex_unlock(&E.mu);
        if (s == state) return 0;
        if (err || now_ms() > until) return -1;
        struct pollfd p = { E.wake[0], POLLIN, 0 };
        if (poll(&p, 1, 50) > 0) { char b[64]; if (read(E.wake[0], b, sizeof b) < 0) {} }
    }
}

/* Observed: the encoder needs DJI's HAL initialized in the process (an empty device table is enough) */
static int enc_open(unsigned kbps) {
    void *hal = dlopen("libduml_hal.so", RTLD_NOW), *core = dlopen("libOmxCore.so", RTLD_NOW);
    int (*hal_init)(void *) = hal ? (int (*)(void *))dlsym(hal, "duss_hal_initialize") : NULL;
    int (*init)(void) = core ? (int (*)(void))dlsym(core, "OMX_Init") : NULL;
    int (*get)(void **, const char *, void *, omx_callbacks_t *) =
        core ? (int (*)(void **, const char *, void *, omx_callbacks_t *))dlsym(core, "OMX_GetHandle") : NULL;
    release_handle = core ? (int (*)(void *))dlsym(core, "OMX_FreeHandle") : NULL;
    if (!hal_init || !init || !get || !release_handle) { fprintf(stderr, "encoder: DJI's OMX libraries are missing\n"); return -1; }
    static uint64_t no_devices[8];
    if (hal_init(no_devices) < 0 || init() != 0 || get((void **)&C, "OMX.dji.video_encoder.avc.vc8000e", NULL, &callbacks) != 0) return -1;
    omx_port_t p[2];
    for (uint32_t i = 0; i < 2; i++) {
        p[i] = (omx_port_t){ .nSize = sizeof p[i], .nVersion = OMX_VERSION_GOGGLES, .nPortIndex = i };
        if (C->GetParameter(C, OMX_INDEX_PORT_DEFINITION, &p[i]) != 0) return -1;
        p[i].nFrameWidth = (uint32_t)E.width;
        p[i].nFrameHeight = (uint32_t)E.height;
        p[i].xFramerate = E.pal ? 50u << 16 : (uint32_t)(60000.0 / 1001 * 65536);
    }
    p[0].nStride = E.width;
    p[0].nSliceHeight = (uint32_t)E.height;
    p[0].nBufferSize = (uint32_t)(E.width * E.height * 3 / 2);
    p[0].eColorFormat = OMX_COLOR_NV12;
    p[0].nBufferCountActual = IN_BUFS;
    p[1].eCompressionFormat = OMX_CODING_AVC;
    p[1].nBitrate = kbps * 1000;
    p[1].nBufferCountActual = OUT_BUFS;
    for (uint32_t i = 0; i < 2; i++)
        if (C->SetParameter(C, OMX_INDEX_PORT_DEFINITION, &p[i]) != 0 || C->GetParameter(C, OMX_INDEX_PORT_DEFINITION, &p[i]) != 0) return -1;
    stride = p[0].nStride;
    slice = (int)p[0].nSliceHeight;
    if (stride < E.width || slice < E.height || (uint64_t)stride * slice * 3 / 2 > p[0].nBufferSize ||
        p[0].nBufferCountActual != IN_BUFS || p[1].nBufferCountActual != OUT_BUFS) return -1;
    if (C->SendCommand(C, OMX_COMMAND_STATE_SET, OMX_STATE_IDLE, NULL) != 0) return -1;
    for (int i = 0; i < IN_BUFS; i++) if (C->AllocateBuffer(C, &in_bufs[i], 0, NULL, p[0].nBufferSize) != 0) return -1;
    for (int i = 0; i < OUT_BUFS; i++) if (C->AllocateBuffer(C, &out_bufs[i], 1, NULL, p[1].nBufferSize) != 0) return -1;
    if (wait_state(OMX_STATE_IDLE) < 0 || C->SendCommand(C, OMX_COMMAND_STATE_SET, OMX_STATE_EXECUTING, NULL) != 0 ||
        wait_state(OMX_STATE_EXECUTING) < 0) return -1;
    for (int i = 0; i < OUT_BUFS; i++) if (C->FillThisBuffer(C, out_bufs[i]) != 0) return -1;
    pthread_mutex_lock(&E.mu);
    for (int i = 0; i < IN_BUFS; i++) E.free_in[E.n_free_in++] = in_bufs[i];
    pthread_mutex_unlock(&E.mu);
    return 0;
}

static omx_buffer_t *enc_take_input(void) {
    pthread_mutex_lock(&E.mu);
    omx_buffer_t *b = E.n_free_in ? E.free_in[--E.n_free_in] : NULL;
    pthread_mutex_unlock(&E.mu);
    return b;
}

static int enc_submit(omx_buffer_t *b, const uint8_t *slot, const uint8_t *lower, int64_t t_us) {
    b->nOffset = 0;
    b->nFlags = slot ? 0 : OMX_FLAG_EOS;
    b->nFilledLen = slot ? (uint32_t)(stride * slice * 3 / 2) : 0;
    b->nTimeStamp = t_us;
    if (slot) fill(b->pBuffer, slot, lower, stride, slice);
    return C->EmptyThisBuffer(C, b) == 0 ? 0 : -1;
}

/* The codec config (SPS, PPS) rides as OMX extra data behind the payload of each key picture */
static int enc_drain(int *eos) {
    for (;;) {
        pthread_mutex_lock(&E.mu);
        omx_buffer_t *b = NULL;
        if (E.n_done_out) { b = E.done_out[0]; memmove(E.done_out, E.done_out + 1, (size_t)--E.n_done_out * sizeof *E.done_out); }
        const int err = E.error;
        pthread_mutex_unlock(&E.mu);
        if (err) { fprintf(stderr, "encoder: error %x\n", (unsigned)err); return -1; }
        if (!b) return 0;
        if (b->nFilledLen && port_picture(b) < 0) return -1;
        if (b->nFlags & OMX_FLAG_EOS) { *eos = 1; continue; }
        b->nFilledLen = 0;
        b->nFlags = 0;
        if (C->FillThisBuffer(C, b) != 0) return -1;
    }
}

static void enc_close(void) {
    if (!C) return;
    if (C->SendCommand(C, OMX_COMMAND_STATE_SET, OMX_STATE_IDLE, NULL) != 0 || wait_state(OMX_STATE_IDLE) < 0 ||
        C->SendCommand(C, OMX_COMMAND_STATE_SET, OMX_STATE_LOADED, NULL) != 0) _exit(3);
    for (int i = 0; i < IN_BUFS; i++) C->FreeBuffer(C, 0, in_bufs[i]);
    for (int i = 0; i < OUT_BUFS; i++) C->FreeBuffer(C, 1, out_bufs[i]);
    if (wait_state(OMX_STATE_LOADED) < 0 || release_handle(C) != 0) _exit(3);
}
#else
static uint8_t fake_in[IN_BUFS][FLD_W * 2 * FIELD_H * 3 / 2];
static uint8_t fixture[65536];
static omx_buffer_t output;
static unsigned fake_n;
static int fake_eos;
static int enc_open(unsigned kbps) {
    (void)kbps;
    if (getenv("TG_FAKE_ENC_FAIL")) return -1;
    if (getenv("TG_FAKE_ENC_BUFFER")) {
        FILE *f = fopen(getenv("TG_FAKE_ENC_BUFFER"), "rb");
        if (!f || fread(&output.nFilledLen, 4, 1, f) != 1) return -1;
        output.nAllocLen = (uint32_t)fread(fixture, 1, sizeof fixture, f);
        output.pBuffer = fixture;
        fclose(f);
    }
    for (int i = 0; i < IN_BUFS; i++) E.free_in[E.n_free_in++] = (omx_buffer_t *)fake_in[i];
    return 0;
}
static omx_buffer_t *enc_take_input(void) { return E.n_free_in ? E.free_in[--E.n_free_in] : NULL; }
static int enc_submit(omx_buffer_t *b, const uint8_t *slot, const uint8_t *lower, int64_t t_us) {
    (void)t_us;
    uint8_t *pic = (uint8_t *)b;
    if (!slot) fake_eos = 1;
    if (slot) {
        fill(pic, slot, lower, FLD_W, E.height);
        const int key = fake_n % 30 == 0;
        fake_n++;
        if (getenv("TG_FAKE_ENC_CRASH") && fake_n == (unsigned)atoi(getenv("TG_FAKE_ENC_CRASH"))) raise(SIGKILL);
        uint8_t nal[96] = { 0, 0, 0, 1, key ? 0x65 : 0x41 };
        for (int i = 0; i < 16; i++) nal[5 + i] = pic[2 * FLD_W + i] | 0x80;
        const uint32_t sps[] = {32, 1, 1, OMX_EXTRA_CODEC_CONFIG, 9}, pps[] = {28, 1, 1, OMX_EXTRA_CODEC_CONFIG, 5};
        memcpy(nal + 24, sps, 20); memcpy(nal + 44, "\0\0\0\1\x67\x64\0\x1e\xaa", 9);
        memcpy(nal + 56, pps, 20); memcpy(nal + 76, "\0\0\1\x68\xee", 5);
        omx_buffer_t out = { .pBuffer = nal, .nFilledLen = 21, .nAllocLen = sizeof nal,
                             .nFlags = key ? OMX_FLAG_SYNC | OMX_FLAG_EXTRADATA : 0 };
        if (output.pBuffer) { output.nFlags = out.nFlags; out = output; }
        if (port_picture(&out) < 0) return -1;
    }
    E.free_in[E.n_free_in++] = b;
    return 0;
}
static int enc_drain(int *eos) { *eos = fake_eos; return 0; }
static void enc_close(void) {}
#endif

/* ready: the encoder is open; the writer starts its ring only then, as opening it took seconds on a busy goggles */
#define HWENC_READY 0xffffffffu

static int give_back(uint32_t slot) { return write(E.sock, &slot, sizeof slot) == sizeof slot ? 0 : -1; }

static int submit(const uint8_t *s, const uint8_t *lower) {
    omx_buffer_t *b = enc_take_input();
    if (!b) return 1;
    const fld_field_t *f = (const fld_field_t *)s;
    if (E.head - E.tail == PENDING) return -1;
    if (!E.head) E.first = f->t_us;
    E.pending[E.head++ % PENDING] = f->t_us;
    return enc_submit(b, s, lower, (int64_t)f->t_us) < 0 ? -1 : 0;
}

int hwenc_main(int argc, char **argv) {
    if (argc != 9) return 2;
    const int ring = atoi(argv[2]);
    E.sock = atoi(argv[3]);
    E.out = atoi(argv[4]);
    E.slots = (unsigned)atoi(argv[5]);
    const unsigned kbps = (unsigned)atoi(argv[6]);
    const int lines = atoi(argv[7]);
    E.woven = atoi(argv[8]) != 0;
    if ((lines != 240 && lines != 288) || pipe2(E.wake, O_NONBLOCK | O_CLOEXEC) < 0 || !E.slots) return 1;
    E.ring = mmap(NULL, (size_t)E.slots * FLD_SLOT_BYTES, PROT_READ, MAP_SHARED, ring, 0);
    if (E.ring == MAP_FAILED) return 1;
    if (setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -20) < 0) perror("encoder: priority");
    E.width = FLD_W;
    E.height = 2 * lines;
    E.pal = lines == 288;
    if (enc_open(kbps) < 0 || card_start() < 0) { fprintf(stderr, "encoder: could not start\n"); return 1; }
    const uint32_t ready = HWENC_READY;
    if (write(E.sock, &ready, sizeof ready) != sizeof ready) return 1;
    uint32_t queue[64];
    unsigned queued = 0;
    int ended = 0, eos = 0, eos_sent = 0;
    uint64_t until = 0, period = (E.pal ? 20000 : 1001000 / 60) * 3 / 2;
    while (!eos) {
        struct pollfd p[2] = { { E.wake[0], POLLIN, 0 }, { E.sock, ended || queued == 64 ? 0 : POLLIN, 0 } };
        if (poll(p, 2, ended ? 100 : 1000) < 0 && errno != EINTR) return 1;
        if (p[0].revents & POLLIN) { char b[64]; if (read(E.wake[0], b, sizeof b) < 0) {} }
        if (p[1].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(E.sock, queue + queued, (64 - queued) * sizeof *queue);
            if (n > 0) queued += (unsigned)n / sizeof *queue;
            if (n == 0) ended = 1;
        }
        /* woven: an upper field waits in its slot for the lower one after it; one without its pair is a picture alone */
        while (queued) {
            if (queue[0] >= E.slots || (queued > 1 && queue[1] >= E.slots)) return 1;
            const uint8_t *s = E.ring + (size_t)queue[0] * FLD_SLOT_BYTES;
            const fld_field_t *f = (const fld_field_t *)s;
            if ((int)f->lines * 2 != E.height) { fprintf(stderr, "encoder: the video standard changed\n"); ended = 1; queued = 0; break; }
            const int upper = !(f->flags & FLD_FLAG_LOWER);
            if (E.woven && upper && queued == 1 && !ended) break;
            const fld_field_t *g = E.woven && upper && queued > 1 ? (const fld_field_t *)(E.ring + (size_t)queue[1] * FLD_SLOT_BYTES) : NULL;
            const int pair = g && (g->flags & FLD_FLAG_LOWER) && g->lines == f->lines && g->t_us > f->t_us && g->t_us - f->t_us < period;
            const int r = submit(s, pair ? (const uint8_t *)g : NULL);
            if (r > 0) break;
            if (r < 0 || give_back(queue[0]) < 0 || (pair && give_back(queue[1]) < 0)) return 1;
            const unsigned used = pair ? 2 : 1;
            queued -= used;
            memmove(queue, queue + used, queued * sizeof *queue);
        }
        if (enc_drain(&eos) < 0) return 1;
        if (ended && !queued && !eos) {
            omx_buffer_t *b = eos_sent ? NULL : enc_take_input();
            if (b) { if (enc_submit(b, NULL, NULL, 0) < 0) return 1; eos_sent = 1; until = now_ms() + TG_LIMIT_ANALOG_REC_AVC_STOP_MS; }
            if (eos_sent && now_ms() > until) { fprintf(stderr, "encoder: no end of stream\n"); break; }
        }
    }
    if (fragment(E.last_field + 1) < 0 || card_end() < 0) { perror("encoder: finish MP4"); return 1; }
    enc_close();
    fprintf(stderr, "encoder: %u pictures\n", E.pictures);
    return !eos || E.head != E.tail || E.pictures != E.head;
}
