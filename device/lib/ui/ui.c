/*
 * tg_ui platform part: the screen (NV12 frames on the video plane through
 * DJI's display HAL, the same path the PC Display bridge uses for decoded
 * video), the GUI-hide lease, the buttons, and screenshots. In popup mode the
 * frames go to core.display instead (a shared file the UI itself shows). Host builds
 * (-DTG_HOST) write frames to files and read keys from $TG_UI_KEYS.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#ifndef TG_HOST
#include <linux/input.h>
#endif

#include "tgc.h"
#include "ui_internal.h"

static volatile sig_atomic_t g_stop;
static void on_stop(int sig) { (void)sig; g_stop = 1; }

void ui_log(tg_ui *ui, char level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    tgc_vlog(level, ui ? ui->app : "ui", fmt, ap);
    va_end(ap);
}

uint32_t *tg_ui_pixels(tg_ui *ui) { return ui->px; }

/* ---- NV12 (BT.709, limited range), 2048-byte stride ---------------------- */

#define STRIDE 2048                     /* the video plane wants 256-aligned NV12 strides */
#define LUMA (STRIDE * TG_UI_H)
#define FRAME_BYTES (LUMA + LUMA / 2)

/* Reference conversion of the whole canvas; the present path uses conv_rect, which must match it byte for byte. */
__attribute__((unused)) static void to_nv12(const uint32_t *px, uint8_t *out) {
    uint8_t *uv = out + LUMA;
    for (int y = 0; y < TG_UI_H; y += 2) {
        const uint32_t *r0 = px + (size_t)y * TG_UI_W, *r1 = r0 + TG_UI_W;
        uint8_t *y0 = out + (size_t)y * STRIDE, *y1 = y0 + STRIDE, *c = uv + (size_t)(y / 2) * STRIDE;
        for (int x = 0; x < TG_UI_W; x += 2) {
            int rs = 0, gs = 0, bs = 0;
            const uint32_t q[4] = { r0[x], r0[x + 1], r1[x], r1[x + 1] };
            uint8_t *dst[4] = { &y0[x], &y0[x + 1], &y1[x], &y1[x + 1] };
            for (int k = 0; k < 4; k++) {
                int r = (q[k] >> 16) & 255, g = (q[k] >> 8) & 255, b = q[k] & 255;
                *dst[k] = (uint8_t)(16 + ((47 * r + 157 * g + 16 * b + 128) >> 8));
                rs += r; gs += g; bs += b;
            }
            rs >>= 2; gs >>= 2; bs >>= 2;
            c[x] = (uint8_t)(128 + ((-26 * rs - 87 * gs + 112 * bs + 128) >> 8));
            c[x + 1] = (uint8_t)(128 + ((112 * rs - 102 * gs - 10 * bs + 128) >> 8));
        }
    }
}

/* The same arithmetic over a rectangle, with the luma rows split from the chroma so the compiler vectorises them
 * (14 ns/px scalar, measured). */
static void conv_rect(const uint32_t *px, uint8_t *out, ui_rect r) {
    uint8_t *uv = out + LUMA;
    for (int y = r.y0; y < r.y1; y += 2) {
        const uint32_t *r0 = px + (size_t)y * TG_UI_W, *r1 = r0 + TG_UI_W;
        uint8_t *y0 = out + (size_t)y * STRIDE, *y1 = y0 + STRIDE, *c = uv + (size_t)(y / 2) * STRIDE;
        for (int x = r.x0; x < r.x1; x++) {
            const uint32_t a = r0[x], b = r1[x];
            y0[x] = (uint8_t)(16 + ((47 * ((a >> 16) & 255) + 157 * ((a >> 8) & 255) + 16 * (a & 255) + 128) >> 8));
            y1[x] = (uint8_t)(16 + ((47 * ((b >> 16) & 255) + 157 * ((b >> 8) & 255) + 16 * (b & 255) + 128) >> 8));
        }
        for (int x = r.x0; x < r.x1; x += 2) {
            const uint32_t q0 = r0[x], q1 = r0[x + 1], q2 = r1[x], q3 = r1[x + 1];
            const int rs = (((q0 >> 16) & 255) + ((q1 >> 16) & 255) + ((q2 >> 16) & 255) + ((q3 >> 16) & 255)) >> 2;
            const int gs = (((q0 >> 8) & 255) + ((q1 >> 8) & 255) + ((q2 >> 8) & 255) + ((q3 >> 8) & 255)) >> 2;
            const int bs = ((q0 & 255) + (q1 & 255) + (q2 & 255) + (q3 & 255)) >> 2;
            c[x] = (uint8_t)(128 + ((-26 * rs - 87 * gs + 112 * bs + 128) >> 8));
            c[x + 1] = (uint8_t)(128 + ((112 * rs - 102 * gs - 10 * bs + 128) >> 8));
        }
    }
}

/* A declared box clipped to the canvas, then grown to even coordinates (a chroma sample covers 2x2 pixels). */
static int rect_norm(tg_ui_box b, ui_rect *r) {
    int x0 = b.x, y0 = b.y, x1 = (int)b.x + b.w, y1 = (int)b.y + b.h;
    if (b.w <= 0 || b.h <= 0) return 0;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > TG_UI_W) x1 = TG_UI_W;
    if (y1 > TG_UI_H) y1 = TG_UI_H;
    if (x1 <= x0 || y1 <= y0) return 0;
    *r = (ui_rect){ x0 & ~1, y0 & ~1, (x1 + 1) & ~1, (y1 + 1) & ~1 };
    return 1;
}

static int rect_in(ui_rect a, ui_rect b) { return a.x0 >= b.x0 && a.y0 >= b.y0 && a.x1 <= b.x1 && a.y1 <= b.y1; }

static void dirty_add(ui_dirty *d, ui_rect r) {
    if (d->n < 0) return;
    for (int i = 0; i < d->n;) {
        if (rect_in(r, d->r[i])) return;
        if (rect_in(d->r[i], r)) d->r[i] = d->r[--d->n];
        else i++;
    }
    if (d->n == UI_DIRTY_MAX) { d->n = -1; return; }
    d->r[d->n++] = r;
}

/* Convert what changed into the staging frame (the whole canvas for boxes == NULL, and until the staging frame
 * has been whole once) and record it for every frame slot. Returns 0 when there is nothing to show. */
static int stage_boxes(tg_ui *ui, const tg_ui_box *boxes, int n) {
    if (!boxes || !ui->staged) {
        conv_rect(ui->px, ui->nv12, (ui_rect){ 0, 0, TG_UI_W, TG_UI_H });
        for (int s = 0; s < UI_FRAMES; s++) ui->dirty[s].n = -1;
        ui->staged = 1;
        return 1;
    }
    int k = 0;
    for (int i = 0; i < n; i++) {
        ui_rect r;
        if (!rect_norm(boxes[i], &r)) continue;
        conv_rect(ui->px, ui->nv12, r);
        for (int s = 0; s < UI_FRAMES; s++) dirty_add(&ui->dirty[s], r);
        k++;
    }
    return k;
}

/* Bring one frame slot up to the staging frame: its rows of each box it lacks, or all of it. */
static void slot_fill(tg_ui *ui, int slot) {
    ui_dirty *d = &ui->dirty[slot];
    uint8_t *dst = ui->va[slot];
    if (d->n < 0) {
        memcpy(dst, ui->nv12, FRAME_BYTES);
    } else {
        for (int i = 0; i < d->n; i++) {
            const ui_rect r = d->r[i];
            const size_t len = (size_t)(r.x1 - r.x0);
            for (int y = r.y0; y < r.y1; y++) {
                const size_t o = (size_t)y * STRIDE + r.x0;
                memcpy(dst + o, ui->nv12 + o, len);
            }
            for (int y = r.y0 / 2; y < r.y1 / 2; y++) {
                const size_t o = LUMA + (size_t)y * STRIDE + r.x0;
                memcpy(dst + o, ui->nv12 + o, len);
            }
        }
    }
    d->n = 0;
}

/* ---- screenshots (tg dev snap) while the app is in front --------------------- */

static void answer_screencap(tg_ui *ui) {
    if (ui->popup) return;        /* the UI is in front and core.display answers */
    char req[TGC_PATH_MAX], out[TGC_PATH_MAX], buf[16] = "";
    tgc_join(req, sizeof req, TG_PATH_RUN, TG_FILE_SCREENCAP_REQ);
    if (access(req, F_OK) != 0) return;
    long n = tgc_read(req, buf, sizeof buf);
    unlink(req);
    int s = n > 0 ? atoi(buf) : 1;
    if (s != 2 && s != 4) s = 1;
    int w = TG_UI_W / s, h = TG_UI_H / s;
    uint32_t *o = malloc((size_t)w * h * 4);
    if (!o) return;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned sum[4] = { 0, 0, 0, 0 };
            for (int dy = 0; dy < s; dy++)
                for (int dx = 0; dx < s; dx++) {
                    uint32_t p = ui->px[(size_t)(y * s + dy) * TG_UI_W + x * s + dx];
                    for (int c = 0; c < 4; c++) sum[c] += (p >> (8 * c)) & 255;
                }
            uint32_t v = 0;
            for (int c = 0; c < 4; c++) v |= (sum[c] / (unsigned)(s * s)) << (8 * c);
            o[(size_t)y * w + x] = v;
        }
    tgc_join(out, sizeof out, TG_PATH_RUN, TG_FILE_SCREENCAP);
    tgc_write_atomic(out, o, (size_t)w * h * 4, 0644);
    free(o);
}

/* ---- popup mode: frames for core.display ---------------------------------- */

static int popup_open(tg_ui *ui) {
    char p[TGC_PATH_MAX], l[TGC_PATH_MAX];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_POPUP);
    tgc_join(l, sizeof l, TG_PATH_RUN, TG_FILE_POPUP_LOCK);
    ui->popup_lock = open(l, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (ui->popup_lock < 0 || flock(ui->popup_lock, LOCK_EX | LOCK_NB) < 0) {
        ui_log(ui, 'W', "popup: another app has one open");
        if (ui->popup_lock >= 0) close(ui->popup_lock);
        ui->popup_lock = -1;
        return -2;
    }
    ui->popup_len = sizeof(tg_popup_hdr) + (size_t)POP_W * POP_H * 4;
    /* A crashed holder can leave both its mapping and its acknowledgement behind. */
    char ack[TGC_PATH_MAX];
    tgc_join(ack, sizeof ack, TG_PATH_RUN, TG_FILE_POPUP ".shown");
    unlink(ack);
    unlink(p);
    ui->popup_fd = open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (ui->popup_fd < 0 || ftruncate(ui->popup_fd, (off_t)ui->popup_len) < 0) return -1;
    void *m = mmap(NULL, ui->popup_len, PROT_READ | PROT_WRITE, MAP_SHARED, ui->popup_fd, 0);
    if (m == MAP_FAILED) return -1;
    ui->popup_map = m;
    *ui->popup_map = (tg_popup_hdr){ .magic = TG_POPUP_MAGIC, .x = POP_X, .y = POP_Y, .w = POP_W, .h = POP_H };
    ui->popup = 1;
    return 0;
}

static void popup_close(tg_ui *ui) {
    if (ui->popup_map) munmap(ui->popup_map, ui->popup_len);
    ui->popup_map = NULL;
    if (ui->popup_fd >= 0) {
        char p[TGC_PATH_MAX];
        tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_POPUP);
        unlink(p);
        close(ui->popup_fd);
    }
    if (ui->popup_lock >= 0) close(ui->popup_lock);
    ui->popup_fd = ui->popup_lock = -1;
    ui->popup = 0;
}

/* the card's changed pixels, premultiplied (the UI's bitmaps are), published with the changed
 * area so core.display copies and redraws only that (tg_popup.h) */
static int popup_present(tg_ui *ui) {
    if (tg_popup_write(ui->popup_map, ui->px, TG_UI_W) && !ui->pushed++) ui_log(ui, 'I', "first popup frame");
    return 0;
}

/* core.display's answer: it showed the first frame */
__attribute__((unused)) static int popup_shown(void) {
    char p[TGC_PATH_MAX];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_POPUP ".shown");
    return access(p, F_OK) == 0;
}

#ifndef TG_HOST
/* ---- device: DJI display HAL ------------------------------------------- */

typedef struct { const char *name; void *attach, *detach, *rsv; } hal_dev_t;
typedef int (*pop_cb_t)(void *inst, int8_t plane, void *fb, void *user);

static struct {
    int (*initialize)(hal_dev_t *tbl);
    int (*device_open)(const char *name, void *cfg, void **h);
    int (*device_start)(void *h, void *cfg);
    int (*mem_alloc)(void *ion, void **mem, uint32_t size, uint32_t align, uint32_t a5, uint32_t a6);
    int (*mem_map)(void *mem, void **va);
    int (*display_open)(void *dev, void **disp, uint8_t vop);
    int (*aquire_plane)(void *disp, uint8_t mode, int8_t *plane);
    int (*release_plane)(void *disp, int8_t plane);
    int (*register_frame_cycle_callback)(void *disp, int8_t plane, pop_cb_t cb, void *user);
    int (*push_frame)(void *disp, int8_t plane, void *fb);
    int (*blending_set)(void *disp, int8_t plane, void *cfg);
} H;
static hal_dev_t g_devs[3];

/* frame descriptor (duss_frame_buffer) fields, as the decoder fills them */
#define FRM_DESC_SZ 0x330
#define FRM_MEM 0x20
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(void **)((uint8_t *)(p) + (o)))

typedef struct __attribute__((packed)) {
    uint8_t enable, glb_alpha_en, pre_blend, _pad0;
    uint32_t glb_alpha_val;
    uint8_t alg, order, _pad1[2];
    uint32_t pos;
    int32_t hoffset, voffset;
} disp_blend_t;

static int hal_load(void) {
    static int done;
    if (done) return done > 0 ? 0 : -1;
    done = -1;
    void *h = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) return -1;
#define L(f, n) do { *(void **)&H.f = dlsym(h, n); if (!H.f) return -1; } while (0)
    L(initialize, "duss_hal_initialize");
    L(device_open, "duss_hal_device_open");
    L(device_start, "duss_hal_device_start");
    L(mem_alloc, "duss_hal_mem_alloc");
    L(mem_map, "duss_hal_mem_map");
    L(display_open, "duss_hal_display_open");
    L(aquire_plane, "duss_hal_display_aquire_plane");
    L(release_plane, "duss_hal_display_release_plane");
    L(register_frame_cycle_callback, "duss_hal_display_register_frame_cycle_callback");
    L(push_frame, "duss_hal_display_push_frame");
    L(blending_set, "duss_hal_display_plane_blending_set");
#undef L
    void *ai = dlsym(h, "duss_hal_attach_ion_mem"), *di = dlsym(h, "duss_hal_detach_ion_mem");
    void *ad = dlsym(h, "duss_hal_attach_disp"), *dd = dlsym(h, "duss_hal_detach_disp");
    if (!ai || !di || !ad || !dd) return -1;
    g_devs[0] = (hal_dev_t){ "/dev/ion0", ai, di, NULL };
    g_devs[1] = (hal_dev_t){ "/dev/dji_display", ad, dd, NULL };
    g_devs[2] = (hal_dev_t){ NULL, NULL, NULL, NULL };
    if (H.initialize(g_devs) != 0) return -1;
    done = 1;
    return 0;
}

static int on_pop(void *inst, int8_t plane, void *fb, void *user) {
    (void)inst; (void)plane;
    tg_ui *ui = user;
    pthread_mutex_lock(&ui->mu);
    for (int i = 0; i < UI_FRAMES; i++) if (ui->desc[i] == fb) ui->busy[i] = 0;
    pthread_mutex_unlock(&ui->mu);
    return 0;
}

static int screen_open(tg_ui *ui) {
    if (hal_load() < 0) { ui_log(ui, 'E', "display HAL not available"); return -1; }
    uint32_t zero = 0;
    if (H.device_open("/dev/ion0", &zero, &ui->ion) != 0 || H.device_start(ui->ion, &zero) != 0) {
        ui_log(ui, 'E', "ion0 unavailable");
        return -1;
    }
    for (int i = 0; i < UI_FRAMES; i++) {
        void *d = calloc(1, FRM_DESC_SZ);
        if (!d || H.mem_alloc(ui->ion, (void **)((uint8_t *)d + FRM_MEM), FRAME_BYTES, 0x80, 0, 0) != 0) {
            ui_log(ui, 'E', "frame %d: no memory", i);
            return -1;
        }
        void *va = NULL;
        H.mem_map(PTR(d, FRM_MEM), &va);
        if (!va) { ui_log(ui, 'E', "frame %d: map failed", i); return -1; }
        U32(d, 0x28) = 2;                       /* NV12 */
        U32(d, 0x38) = TG_UI_W;
        U32(d, 0x3c) = TG_UI_H;
        U32(d, 0x40) = STRIDE;
        U32(d, 0x4c) = TG_UI_H;                 /* luma height */
        U32(d, 0x50) = LUMA;                    /* luma bytes */
        U32(d, 0x5c) = STRIDE;                  /* chroma stride */
        U32(d, 0x60) = LUMA;                    /* chroma offset */
        U32(d, 0x68) = TG_UI_H / 2;             /* chroma height */
        U32(d, 0x6c) = LUMA / 2;                /* chroma bytes */
        U32(d, 0xb0) = 2;                       /* planes */
        ui->desc[i] = d;
        ui->va[i] = va;
    }
    if (H.device_open("/dev/dji_display", &zero, &ui->dev) != 0 || H.display_open(ui->dev, &ui->disp, 0) != 0) {
        ui_log(ui, 'E', "display unavailable");
        return -1;
    }
    ui->plane = 4;                               /* VIDEO0 */
    if (H.aquire_plane(ui->disp, 6, &ui->plane) != 0) {
        ui_log(ui, 'E', "video plane busy (another app or live view?)");
        ui->disp = NULL;   /* no display_close: see screen_close */
        return -1;
    }
    /* without blending the plane stays "enabled, no input frame" and drops every frame */
    disp_blend_t b = { .enable = 1, .glb_alpha_en = 1, .glb_alpha_val = 255 };
    if (H.blending_set(ui->disp, ui->plane, &b) != 0) ui_log(ui, 'W', "blending_set failed");
    if (H.register_frame_cycle_callback(ui->disp, ui->plane, on_pop, ui) != 0) ui_log(ui, 'W', "no frame-cycle callback");
    return 0;
}

static void screen_close(tg_ui *ui) {
    if (ui->disp) {
        H.release_plane(ui->disp, ui->plane);
        /* no duss_hal_display_close: it dereferences NULL inside the HAL when the
         * HAL was initialised by this process (fw 01.00.1600); the process ends
         * right after and the kernel closes the display with its descriptors. */
        ui->disp = NULL;
        /* Frame memory and descriptors are not freed: duss_hal_mem_free after the
         * display was closed crashes inside the HAL (seen on fw 01.00.1600), and the
         * driver may still reference them. The process exits right after; the
         * kernel releases the buffers with its file descriptors. */
    }
}

int tg_ui_present_rects(tg_ui *ui, const tg_ui_box *boxes, int n) {
    if (boxes && n <= 0) return 0;
    if (ui->popup) return popup_present(ui);
    if (!ui->disp) return -1;
    if (!stage_boxes(ui, boxes, n)) return 0;
    int slot = -1;
    for (int t = 0; t < 50 && slot < 0; t++) {   /* the display returns a frame once the next one shows */
        pthread_mutex_lock(&ui->mu);
        for (int i = 0; i < UI_FRAMES; i++) if (!ui->busy[i]) { slot = i; break; }
        if (slot >= 0) ui->busy[slot] = 1;
        pthread_mutex_unlock(&ui->mu);
        if (slot < 0) usleep(10000);
    }
    if (slot < 0) { ui_log(ui, 'W', "no free frame"); return -1; }
    slot_fill(ui, slot);
    if (H.push_frame(ui->disp, ui->plane, ui->desc[slot]) != 0) {
        pthread_mutex_lock(&ui->mu);
        ui->busy[slot] = 0;
        pthread_mutex_unlock(&ui->mu);
        ui_log(ui, 'W', "push_frame failed");
        return -1;
    }
    if (!ui->pushed++) ui_log(ui, 'I', "first frame on the video plane");
    return 0;
}

/* ---- device: GUI-hide lease (core.display) ----------------------------- */

static int lease_take(tg_ui *ui) {
    char p[TGC_PATH_MAX], ack[TGC_PATH_MAX];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_GUI_HIDE);
    tgc_join(ack, sizeof ack, TG_PATH_RUN, TG_FILE_GUI_HIDDEN);
    /* core.display removes a lease file nobody holds, possibly between our open and our lock
     * (right after the previous holder let go): the lock counts only while the path still names
     * the locked file */
    int fd = -1;
    for (int tries = 0; tries < 10 && fd < 0; tries++) {
        fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) < 0) {
            ui_log(ui, 'E', "GUI-hide lease unavailable (another app in front?)");
            if (fd >= 0) close(fd);
            return -1;
        }
        struct stat locked, named;
        if (fstat(fd, &locked) != 0 || stat(p, &named) != 0 ||
            locked.st_dev != named.st_dev || locked.st_ino != named.st_ino) {
            close(fd);
            fd = -1;
        }
    }
    if (fd < 0) {
        ui_log(ui, 'E', "GUI-hide lease file keeps disappearing");
        return -1;
    }
    char b[16];
    int n = snprintf(b, sizeof b, "%d\n", (int)getpid());
    if (ftruncate(fd, 0) == 0) (void)!pwrite(fd, b, (size_t)n, 0);
    for (int i = 0; i < 100; i++) {              /* core.display checks every 20 ms */
        if (access(ack, F_OK) == 0) { ui->lease_fd = fd; return 0; }
        usleep(20000);
    }
    ui_log(ui, 'E', "the GUI did not hide (is a session with core.display running?)");
    unlink(p);
    close(fd);
    return -1;
}

static void lease_give(tg_ui *ui) {
    if (ui->lease_fd < 0) return;
    char p[TGC_PATH_MAX], ack[TGC_PATH_MAX];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_GUI_HIDE);
    tgc_join(ack, sizeof ack, TG_PATH_RUN, TG_FILE_GUI_HIDDEN);
    unlink(p);
    close(ui->lease_fd);
    ui->lease_fd = -1;
    for (int i = 0; i < 25 && access(ack, F_OK) == 0; i++) usleep(20000);
}

/* ---- device: buttons ----------------------------------------------------- */

static const struct { const char *dev; int code; int key; } KEYMAP[] = {
    { TG_KEY_UP_DEV, TG_KEY_UP_CODE, TG_UI_UP },       { TG_KEY_DOWN_DEV, TG_KEY_DOWN_CODE, TG_UI_DOWN },
    { TG_KEY_LEFT_DEV, TG_KEY_LEFT_CODE, TG_UI_LEFT }, { TG_KEY_RIGHT_DEV, TG_KEY_RIGHT_CODE, TG_UI_RIGHT },
    { TG_KEY_OK_DEV, TG_KEY_OK_CODE, TG_UI_OK },       { TG_KEY_BACK_DEV, TG_KEY_BACK_CODE, TG_UI_BACK },
};

static int keys_open(tg_ui *ui) {
    const char *devs[2] = { TG_KEY_BACK_DEV, TG_KEY_UP_DEV };
    for (int i = 0; i < 2; i++) {
        char p[64];
        snprintf(p, sizeof p, "%s/%s", TG_PATH_INPUT_DIR, devs[i]);
        ui->key_fd[i] = open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (ui->key_fd[i] < 0) { ui_log(ui, 'E', "cannot open %s: %s", p, strerror(errno)); return -1; }
        /* exclusive where the policy allows it (permissive, as sessions are); under
         * enforcing the grab is refused and core.display keeps the keys from the hidden UI */
        if (ioctl(ui->key_fd[i], EVIOCGRAB, 1) < 0) ui_log(ui, 'I', "no grab on %s (%s): core.display filters the UI's keys", p, strerror(errno));
    }
    return 0;
}

static void keys_close(tg_ui *ui) {
    for (int i = 0; i < 2; i++) if (ui->key_fd[i] >= 0) { close(ui->key_fd[i]); ui->key_fd[i] = -1; }
}

/* The joystick's driver has no auto-repeat, so a held UP or DOWN is repeated here, faster after a
 * while. Asks the driver whether it is still held: a lost release must not scroll on. */
#define REPEAT_AFTER 400
static int held_key(tg_ui *ui, int64_t now) {
    if (!ui->held || now < ui->held_next_ms) return TG_UI_NONE;
    unsigned char down[KEY_MAX / 8 + 1] = { 0 };
    if (ioctl(ui->key_fd[ui->held_dev], EVIOCGKEY(sizeof down), down) < 0 || !(down[ui->held_code / 8] >> ui->held_code % 8 & 1)) {
        ui->held = 0;
        return TG_UI_NONE;
    }
    ui->held_next_ms = now + (now - ui->held_ms > 1500 ? 35 : 90);
    return ui->held;
}

int tg_ui_key(tg_ui *ui, int timeout_ms) {
    int64_t end = timeout_ms < 0 ? -1 : tgc_mono_ms() + timeout_ms;
    const char *devs[2] = { TG_KEY_BACK_DEV, TG_KEY_UP_DEV };
    while (!g_stop) {
        answer_screencap(ui);
        int64_t now = tgc_mono_ms();
        if (ui->back_down_ms && now - ui->back_down_ms >= 1500) { ui->back_down_ms = 0; return TG_UI_EXIT; }
        if (end >= 0 && now >= end) return TG_UI_NONE;
        int wait = ui->held && ui->held_next_ms - now < 100 ? (int)(ui->held_next_ms > now ? ui->held_next_ms - now : 0) : 100;
        if (end >= 0 && end - now < wait) wait = (int)(end - now);
        struct pollfd pf[2] = { { ui->key_fd[0], POLLIN, 0 }, { ui->key_fd[1], POLLIN, 0 } };
        int r = poll(pf, 2, wait);
        if (r < 0 && errno != EINTR) return TG_UI_EXIT;
        if (r == 0) {
            int k = held_key(ui, tgc_mono_ms());
            if (k) return k;
        }
        if (r <= 0) continue;
        for (int i = 0; i < 2; i++) {
            if (pf[i].revents & (POLLERR | POLLHUP | POLLNVAL)) return TG_UI_EXIT;
            if (!(pf[i].revents & POLLIN)) continue;
            struct input_event ev;
            while (read(ui->key_fd[i], &ev, sizeof ev) == (ssize_t)sizeof ev) {
                if (ev.type != EV_KEY) continue;
                if (tgc_mono_ms() - ui->opened_ms < 400) continue;   /* the press that opened us */
                for (size_t k = 0; k < sizeof KEYMAP / sizeof KEYMAP[0]; k++) {
                    if (strcmp(KEYMAP[k].dev, devs[i]) || KEYMAP[k].code != ev.code) continue;
                    if (KEYMAP[k].key == TG_UI_BACK) {
                        if (ev.value == 1) ui->back_down_ms = tgc_mono_ms();
                        else if (ev.value == 0 && ui->back_down_ms) { ui->back_down_ms = 0; return TG_UI_BACK; }
                    } else if (ev.value == 1) {
                        int key = KEYMAP[k].key;
                        ui->held = key == TG_UI_UP || key == TG_UI_DOWN ? key : 0;
                        ui->held_dev = i;
                        ui->held_code = ev.code;
                        ui->held_ms = tgc_mono_ms();
                        ui->held_next_ms = ui->held_ms + REPEAT_AFTER;
                        return key;
                    } else if (ev.value == 0 && ev.code == ui->held_code) {
                        ui->held = 0;
                    }
                }
            }
        }
    }
    return TG_UI_EXIT;
}

#else
/* ---- host builds: frames to files, keys from $TG_UI_KEYS ------------------ */

static int screen_open(tg_ui *ui) { (void)ui; return 0; }
static void screen_close(tg_ui *ui) { (void)ui; }
static int lease_take(tg_ui *ui) { ui->lease_fd = -1; return 0; }
static void lease_give(tg_ui *ui) { (void)ui; }
static int keys_open(tg_ui *ui) { (void)ui; return 0; }
static void keys_close(tg_ui *ui) { (void)ui; }

/* TG_UI_CHECK_RECTS=1: the canvas must equal what the declared boxes say it is (a shadow canvas that only
 * the boxes update), and the frame slots, filled the way the device fills them, must equal a full conversion. */
static void check_abort(const char *what, int x, int y, uint32_t got, uint32_t want) {
    fprintf(stderr, "tg_ui: undeclared change: %s differs at (%d,%d): has %08x, declared %08x\n", what, x, y, (unsigned)got, (unsigned)want);
    abort();
}

static void check_canvas(tg_ui *ui, const tg_ui_box *boxes, int n) {
    const size_t px = (size_t)TG_UI_W * TG_UI_H;
    if (!ui->shadow) {
        ui->shadow = malloc(px * 4);
        if (!ui->shadow) abort();
        memcpy(ui->shadow, ui->px, px * 4);
    } else if (!boxes) {
        memcpy(ui->shadow, ui->px, px * 4);
    } else {
        for (int i = 0; i < n; i++) {
            ui_rect r;
            tg_ui_box b = boxes[i];
            if (!rect_norm(b, &r)) continue;
            int x0 = b.x < 0 ? 0 : b.x, y0 = b.y < 0 ? 0 : b.y;
            int x1 = b.x + b.w > TG_UI_W ? TG_UI_W : b.x + b.w, y1 = b.y + b.h > TG_UI_H ? TG_UI_H : b.y + b.h;
            for (int y = y0; y < y1; y++)
                memcpy(ui->shadow + (size_t)y * TG_UI_W + x0, ui->px + (size_t)y * TG_UI_W + x0, (size_t)(x1 - x0) * 4);
        }
    }
    if (memcmp(ui->shadow, ui->px, px * 4) == 0) return;
    for (size_t i = 0; i < px; i++)
        if (ui->shadow[i] != ui->px[i]) check_abort("canvas", (int)(i % TG_UI_W), (int)(i / TG_UI_W), ui->px[i], ui->shadow[i]);
}

static void check_slot(tg_ui *ui, const tg_ui_box *boxes, int n) {
    if (!stage_boxes(ui, boxes, n)) return;
    ui->chk_rng = ui->chk_rng * 1664525u + 1013904223u;
    const int slot = (int)((ui->chk_rng >> 16) % UI_FRAMES);
    slot_fill(ui, slot);
    to_nv12(ui->px, ui->chk_ref);
    for (int y = 0; y < TG_UI_H + TG_UI_H / 2; y++)
        if (memcmp(ui->va[slot] + (size_t)y * STRIDE, ui->chk_ref + (size_t)y * STRIDE, TG_UI_W)) {
            const uint8_t *a = ui->va[slot] + (size_t)y * STRIDE, *b = ui->chk_ref + (size_t)y * STRIDE;
            int x = 0;
            while (a[x] == b[x]) x++;
            fprintf(stderr, "tg_ui: frame slot %d differs from a full conversion at %s row %d, byte %d: has %02x, want %02x\n",
                    slot, y < TG_UI_H ? "luma" : "chroma", y < TG_UI_H ? y : y - TG_UI_H, x, a[x], b[x]);
            abort();
        }
}

int tg_ui_present_rects(tg_ui *ui, const tg_ui_box *boxes, int n) {
    int shown = !boxes;
    for (int i = 0; boxes && i < n && !shown; i++) shown = rect_norm(boxes[i], &(ui_rect){ 0 });
    if (ui->check_rects) {
        check_canvas(ui, boxes, n);
        if (shown) check_slot(ui, boxes, n);
    }
    if (!shown) return 0;
    if (ui->popup) popup_present(ui);
    const char *pat = getenv("TG_UI_DUMP");      /* e.g. /tmp/x/frame-%03d.ppm */
    ui->pushed++;
    if (!pat) return 0;
    char p[512];
    snprintf(p, sizeof p, pat, ui->dump_n++);
    FILE *f = fopen(p, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", TG_UI_W, TG_UI_H);
    for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++) {
        uint8_t rgb[3] = { (uint8_t)(ui->px[i] >> 16), (uint8_t)(ui->px[i] >> 8), (uint8_t)ui->px[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return 0;
}

/* TIMEOUT in $TG_UI_KEYS is a wait that ran out: TG_UI_NONE when the app waits with a timeout,
 * skipped when it waits forever (such a wait never runs out). */
int tg_ui_key(tg_ui *ui, int timeout_ms) {
    static const char *names[] = { "", "UP", "DOWN", "LEFT", "RIGHT", "OK", "BACK", "EXIT" };
    static char *keys, *pos;
    answer_screencap(ui);
    if (!keys) { const char *k = getenv("TG_UI_KEYS"); keys = strdup(k ? k : ""); pos = keys; }
    while (!g_stop && pos && *pos) {
        char *tok = pos;
        pos = strchr(pos, ',');
        if (pos) *pos++ = 0;
        if (!strcmp(tok, "TIMEOUT") && timeout_ms >= 0) return TG_UI_NONE;
        for (int i = 1; i < 8; i++) if (!strcmp(tok, names[i])) return i;
    }
    return TG_UI_EXIT;
}
#endif

int tg_ui_present(tg_ui *ui) { return tg_ui_present_rects(ui, NULL, 0); }

/* ---- open / close -------------------------------------------------------- */

static tg_ui *open_common(const char *app, int popup) {
    tg_ui *ui = calloc(1, sizeof *ui);
    if (!ui) return NULL;
    snprintf(ui->app, sizeof ui->app, "%s", app ? app : "ui");
    ui->lease_fd = ui->key_fd[0] = ui->key_fd[1] = ui->popup_fd = ui->popup_lock = -1;
    pthread_mutex_init(&ui->mu, NULL);
    ui->opened_ms = tgc_mono_ms();
    signal(SIGTERM, on_stop);
    signal(SIGINT, on_stop);
    signal(SIGHUP, SIG_IGN);

    char fonts[TGC_PATH_MAX];
    const char *fe = getenv("TG_UI_FONTS");      /* host previews: the repo's font dir */
    if (fe && *fe) snprintf(fonts, sizeof fonts, "%s", fe);
    else tgc_join(fonts, sizeof fonts, TG_PATH_CURRENT, TG_FILE_UI_FONTS);
    ui->px = calloc((size_t)TG_UI_W * TG_UI_H, 4);
#ifdef TG_HOST
    const char *chk = getenv("TG_UI_CHECK_RECTS");
    ui->check_rects = chk && !strcmp(chk, "1");
    if (ui->check_rects) {
        ui->nv12 = calloc(1, FRAME_BYTES);
        ui->chk_ref = calloc(1, FRAME_BYTES);
        for (int i = 0; i < UI_FRAMES; i++) ui->va[i] = calloc(1, FRAME_BYTES);
        if (!ui->nv12 || !ui->chk_ref || !ui->va[UI_FRAMES - 1]) goto fail;
    }
#endif
    if (!ui->px || ui_fonts_load(ui, fonts) < 0) goto fail;
    if (popup) {
        /* the UI shows the card over itself; wait for core.display to say so */
        int rc = popup_open(ui);
        if (rc == -2) goto fail;
        if (rc == 0) {
            tg_ui_message(ui, "", NULL);
            tg_ui_present(ui);
#ifdef TG_HOST
            int ok = 1;
#else
            int ok = 0;
            for (int i = 0; i < 50 && !(ok = popup_shown()); i++) usleep(20000);
#endif
            if (ok && keys_open(ui) == 0) { ui_log(ui, 'I', "popup in front"); return ui; }
            keys_close(ui);
            ui_log(ui, 'W', "core.display did not show the popup: full screen instead");
        }
        popup_close(ui);
        ui->pushed = 0;
    }
#ifndef TG_HOST
    ui->nv12 = malloc(FRAME_BYTES);
    if (!ui->nv12) goto fail;
#endif
    if (screen_open(ui) < 0) goto fail;
    /* our first frame goes under the GUI before the GUI hides: no flash of the video plane */
    tg_ui_message(ui, "", NULL);
    tg_ui_present(ui);
    if (lease_take(ui) < 0 || keys_open(ui) < 0) goto fail;
    ui_log(ui, 'I', "in front");
    return ui;
fail:
    tg_ui_close(ui);
    return NULL;
}

tg_ui *tg_ui_open(const char *app) { return open_common(app, 0); }
tg_ui *tg_ui_open_popup(const char *app) { return open_common(app, 1); }

void tg_ui_close(tg_ui *ui) {
    if (!ui) return;
    keys_close(ui);
    popup_close(ui);
    lease_give(ui);              /* the GUI comes back on top first */
    screen_close(ui);
    ui_log(ui, 'I', "closed");
    ui_fonts_free(ui);
    free(ui->px);
    free(ui->nv12);
#ifdef TG_HOST
    for (int i = 0; i < UI_FRAMES; i++) free(ui->va[i]);
    free(ui->chk_ref);
    free(ui->shadow);
#endif
    free(ui);
}
