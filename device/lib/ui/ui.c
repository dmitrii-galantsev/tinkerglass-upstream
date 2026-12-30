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
#ifndef TG_HOST
#include <sys/inotify.h>
#endif
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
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

uint32_t *tg_ui_pixels(tg_ui *ui) { ui->direct = 1; return ui->px; }

/* The layout and control looks file, if it is a valid one (zeros otherwise), and its stamp. Only meaningful
 * beside a palette file. */
static uint64_t read_style_ext(tg_style_ext *out, int *valid) {
    char p[TGC_PATH_MAX];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_UI_STYLE_EXT);
    *out = (tg_style_ext){ 0 };
    *valid = 0;
    struct stat st;
    if (stat(p, &st) < 0 || !S_ISREG(st.st_mode)) return 0;
    uint64_t stamp = (uint64_t)st.st_ino * UINT64_C(1000003) + (uint64_t)st.st_size * UINT64_C(7919) +
                     (uint64_t)st.st_mtim.tv_sec * UINT64_C(1000000000) + (uint64_t)st.st_mtim.tv_nsec;
    if (!stamp) stamp = 1;
    int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return stamp;
    tg_style_ext_file f = { 0 };
    size_t got = 0;
    while (got < sizeof f) {
        ssize_t n = read(fd, (uint8_t *)&f + got, sizeof f - got);
        if (n > 0) { got += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    char extra;
    ssize_t more = 0;
    if (got == sizeof f) do { more = read(fd, &extra, 1); } while (more < 0 && errno == EINTR);
    close(fd);
    if (got != sizeof f || more != 0 || f.magic != TG_STYLE_EXT_MAGIC || f.version != TG_STYLE_EXT_VERSION) return stamp;
    *out = f.ext;
    *valid = 1;
    return stamp;
}

static uint32_t ui_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u);
}

void tg_ui_present_stats(const tg_ui *ui, tg_ui_present_stat *out) { *out = ui->stat; }

uint32_t tg_ui_frames_shown(tg_ui *ui, uint64_t *last_us) {
    pthread_mutex_lock(&ui->mu);
    const uint32_t n = ui->shown;
    if (last_us) *last_us = ui->shown_us;
    pthread_mutex_unlock(&ui->mu);
    return n;
}

int tg_ui_key_repeat(const tg_ui *ui) { return ui->repeat; }

int tg_ui_load_palette(tg_ui *ui) {
    char p[TGC_PATH_MAX];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_UI_PALETTE);
    struct stat st;
    if (stat(p, &st) < 0) {
        ui->pal_warned = 0;
        if (!ui->pal_loaded && !ui->style_loaded && !ui->ext_loaded) return 0;
        if (ui->pal_loaded) ui->palette = NULL;
        if (ui->style_loaded) ui->style = NULL;
        if (ui->ext_loaded) { ui->ext = NULL; ui_font_set(ui, 0); }
        ui->pal_loaded = ui->style_loaded = ui->ext_loaded = 0;
        ui->pal_stamp = 0;
        return 1;
    }
    if (!S_ISREG(st.st_mode)) {
        if (!ui->pal_warned) {
            ui_log(ui, 'E', "palette path %s is not a regular file", p);
            ui->pal_warned = 1;
        }
        return 0;
    }
    /* The two files are installed one after the other (the style file first): a style file read beside a palette file
     * it does not name is a pair caught between the two renames, so read again; 2 ms are far more than the writer's
     * gap, and a pair is whole at the second read unless the writer publishes again within those 2 ms. */
    tg_style_ext ext;
    int ext_valid, ext_ok;
    uint64_t stamp;
    tg_style_file f;
    ssize_t n;
    char extra;
    ssize_t more_r;
    for (int attempt = 0;; attempt++) {
        if (attempt && stat(p, &st) < 0) return 0;
        uint64_t ext_stamp = read_style_ext(&ext, &ext_valid);
        stamp = (uint64_t)st.st_ino * UINT64_C(1000003) + (uint64_t)st.st_size * UINT64_C(7919) +
                (uint64_t)st.st_mtim.tv_sec * UINT64_C(1000000000) + (uint64_t)st.st_mtim.tv_nsec;
        if (!stamp) stamp = 1;
        if (ext_stamp) stamp = stamp * 31 + ext_stamp;
        if (!attempt && stamp == ui->pal_stamp) return 0;
        f = (tg_style_file){ .style = { 0 } };
        int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) return 0;
        struct stat fst;
        if (fstat(fd, &fst) < 0 || !S_ISREG(fst.st_mode)) {
            close(fd);
            if (!ui->pal_warned) {
                ui_log(ui, 'E', "palette path %s is not a regular file", p);
                ui->pal_warned = 1;
            }
            return 0;
        }
        n = read(fd, &f, sizeof f);
        more_r = n == (ssize_t)sizeof f ? read(fd, &extra, 1) : 0;
        close(fd);
        if (n < 0 || more_r < 0) return 0;
        ui->pal_stamp = stamp;
        int plain = n == (ssize_t)sizeof f.head && f.head.version == TG_PALETTE_VERSION;
        int styled = n == (ssize_t)sizeof f && f.head.version == TG_PALETTE_VERSION_STYLED;
        if (!(plain || styled) || more_r > 0 || f.head.magic != TG_PALETTE_MAGIC) {
            if (!ui->pal_warned) {
                ui_log(ui, 'E', "invalid palette file %s", p);
                ui->pal_warned = 1;
            }
            return 0;
        }
        uint64_t named = (uint64_t)ext.palette_hash_hi << 32 | ext.palette_hash_lo;
        ext_ok = ext_valid && named == tg_style_pair_hash(&f, (size_t)n);
        if (!ext_valid || ext_ok || attempt >= 4) break;
        usleep(2000);
    }
    int plain = n == (ssize_t)sizeof f.head && f.head.version == TG_PALETTE_VERSION;
    int styled = !plain;
    ui->pal_warned = 0;
    /* A file without a style takes back only a style that came from a file: one that the
     * program set stays. */
    int same_style = styled ? ui->style_loaded && memcmp(&ui->style_buf, &f.style, sizeof f.style) == 0
                            : !ui->style_loaded;
    int same_ext = ext_ok ? ui->ext_loaded && memcmp(&ui->ext_buf, &ext, sizeof ext) == 0 : !ui->ext_loaded;
    int same_palette = ui->pal_loaded && memcmp(&ui->pal_buf, &f.head.palette, sizeof f.head.palette) == 0 && same_style;
    /* A mismatched extension can arrive before its palette. Removal, in contrast, finishes a plain theme. */
    if (same_palette && (same_ext || (ext_valid && !ext_ok))) return 0;
    ui->pal_buf = f.head.palette;
    ui->pal_loaded = 1;
    ui->palette = &ui->pal_buf;
    if (styled) {
        ui->style_buf = f.style;
        ui->style = &ui->style_buf;
    } else if (ui->style_loaded) ui->style = NULL;
    ui->style_loaded = styled;
    if (ext_ok) {
        ui->ext_buf = ext;
        ui->ext = &ui->ext_buf;
        ui_font_set(ui, ext.font);
    } else if (ui->ext_loaded) {
        ui->ext = NULL;
        ui_font_set(ui, 0);
    }
    ui->ext_loaded = ext_ok;
    return 1;
}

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

#ifdef __aarch64__
#include <arm_neon.h>

static inline uint8x8_t luma8(uint8x8_t r, uint8x8_t g, uint8x8_t b) {
    uint16x8_t v = vmlal_u8(vmlal_u8(vmull_u8(r, vdup_n_u8(47)), g, vdup_n_u8(157)), b, vdup_n_u8(16));
    return vadd_u8(vshrn_n_u16(vaddq_u16(v, vdupq_n_u16(128)), 8), vdup_n_u8(16));
}

/* 16 pixels of two rows: their luma, and the 8 chroma pairs of their 2x2 blocks; conv_rect's arithmetic exactly */
static inline void conv16(const uint32_t *r0, const uint32_t *r1, uint8_t *y0, uint8_t *y1, uint8_t *c) {
    const uint8x16x4_t a = vld4q_u8((const uint8_t *)r0), b = vld4q_u8((const uint8_t *)r1);   /* b, g, r, a */
    vst1q_u8(y0, vcombine_u8(luma8(vget_low_u8(a.val[2]), vget_low_u8(a.val[1]), vget_low_u8(a.val[0])),
                             luma8(vget_high_u8(a.val[2]), vget_high_u8(a.val[1]), vget_high_u8(a.val[0]))));
    vst1q_u8(y1, vcombine_u8(luma8(vget_low_u8(b.val[2]), vget_low_u8(b.val[1]), vget_low_u8(b.val[0])),
                             luma8(vget_high_u8(b.val[2]), vget_high_u8(b.val[1]), vget_high_u8(b.val[0]))));
    const int16x8_t rs = vreinterpretq_s16_u16(vshrq_n_u16(vaddq_u16(vpaddlq_u8(a.val[2]), vpaddlq_u8(b.val[2])), 2));
    const int16x8_t gs = vreinterpretq_s16_u16(vshrq_n_u16(vaddq_u16(vpaddlq_u8(a.val[1]), vpaddlq_u8(b.val[1])), 2));
    const int16x8_t bs = vreinterpretq_s16_u16(vshrq_n_u16(vaddq_u16(vpaddlq_u8(a.val[0]), vpaddlq_u8(b.val[0])), 2));
    /* both sums stay within +-28943, so 16 bits hold them; >> is arithmetic as in the scalar code */
    int16x8_t u = vmlaq_n_s16(vmlaq_n_s16(vmulq_n_s16(rs, -26), gs, -87), bs, 112);
    int16x8_t v = vmlaq_n_s16(vmlaq_n_s16(vmulq_n_s16(rs, 112), gs, -102), bs, -10);
    u = vaddq_s16(vshrq_n_s16(vaddq_s16(u, vdupq_n_s16(128)), 8), vdupq_n_s16(128));
    v = vaddq_s16(vshrq_n_s16(vaddq_s16(v, vdupq_n_s16(128)), 8), vdupq_n_s16(128));
    const uint8x8x2_t uv = { { vmovn_u16(vreinterpretq_u16_s16(u)), vmovn_u16(vreinterpretq_u16_s16(v)) } };
    vst2_u8(c, uv);
}
#endif

/* The same arithmetic over a rectangle, with the luma rows split from the chroma so the compiler vectorises them
 * (14 ns/px scalar, measured); on the goggles NEON does 16 pixels at a time. */
static void conv_rect(const uint32_t *px, uint8_t *out, ui_box r) {
    uint8_t *uv = out + LUMA;
    for (int y = r.y0; y < r.y1; y += 2) {
        const uint32_t *r0 = px + (size_t)y * TG_UI_W, *r1 = r0 + TG_UI_W;
        uint8_t *y0 = out + (size_t)y * STRIDE, *y1 = y0 + STRIDE, *c = uv + (size_t)(y / 2) * STRIDE;
        int x0 = r.x0;
#ifdef __aarch64__
        for (; x0 + 16 <= r.x1; x0 += 16) conv16(r0 + x0, r1 + x0, y0 + x0, y1 + x0, c + x0);
#endif
        for (int x = x0; x < r.x1; x++) {
            const uint32_t a = r0[x], b = r1[x];
            y0[x] = (uint8_t)(16 + ((47 * ((a >> 16) & 255) + 157 * ((a >> 8) & 255) + 16 * (a & 255) + 128) >> 8));
            y1[x] = (uint8_t)(16 + ((47 * ((b >> 16) & 255) + 157 * ((b >> 8) & 255) + 16 * (b & 255) + 128) >> 8));
        }
        for (int x = x0; x < r.x1; x += 2) {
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
static int rect_norm(tg_ui_box b, ui_box *r) {
    int x0 = b.x, y0 = b.y, x1 = (int)b.x + b.w, y1 = (int)b.y + b.h;
    if (b.w <= 0 || b.h <= 0) return 0;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > TG_UI_W) x1 = TG_UI_W;
    if (y1 > TG_UI_H) y1 = TG_UI_H;
    if (x1 <= x0 || y1 <= y0) return 0;
    *r = (ui_box){ x0 & ~1, y0 & ~1, (x1 + 1) & ~1, (y1 + 1) & ~1 };
    return 1;
}

static int rect_in(ui_box a, ui_box b) { return a.x0 >= b.x0 && a.y0 >= b.y0 && a.x1 <= b.x1 && a.y1 <= b.y1; }

static void dirty_add(ui_dirty *d, ui_box r) {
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
        conv_rect(ui->px, ui->nv12, (ui_box){ 0, 0, TG_UI_W, TG_UI_H });
        ui->stat.px = TG_UI_W * TG_UI_H;
        for (int s = 0; s < UI_FRAMES; s++) ui->dirty[s].n = -1;
        ui->staged = 1;
        return 1;
    }
    int k = 0;
    for (int i = 0; i < n; i++) {
        ui_box r;
        if (!rect_norm(boxes[i], &r)) continue;
        conv_rect(ui->px, ui->nv12, r);
        ui->stat.px += (uint32_t)((r.x1 - r.x0) * (r.y1 - r.y0));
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
            const ui_box r = d->r[i];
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

/* ---- UI state for host tools (tg ui): line-based, rewritten only when it changes ---- */

#define ST_CAP 65536
#define ST_OUT_CAP (2 * ST_CAP + 512)     /* header (token, app, numbers) + view + modal */
#define ST_FIELD 240
#define ST_FIELD_MS 250                 /* live fields: at most four writes a second */
/* without a request, how often its file is looked at: just under the key wait's 100 ms poll, so every
 * wake looks; at 250 ms a host's first read waited ~175 ms on average for its answer */
#define ST_REQ_MS 90

/* whole records only: one that does not fit is dropped, never cut (the host parses lines) */
static void st_add(char *buf, size_t *n, size_t cap, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void st_add(char *buf, size_t *n, size_t cap, const char *fmt, ...) {
    if (!buf || *n >= cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(buf + *n, cap - *n, fmt, ap);
    va_end(ap);
    if (k < 0 || *n + (size_t)k >= cap) buf[*n] = 0;
    else *n += (size_t)k;
}

/* one field: tabs and line breaks become spaces, cut on a character boundary */
static const char *st_field(char out[ST_FIELD + 1], const char *s) {
    size_t i = 0;
    for (; s && s[i] && i < ST_FIELD; i++) out[i] = s[i] == '\t' || s[i] == '\n' || s[i] == '\r' ? ' ' : s[i];
    if (s && s[i]) while (i && ((unsigned char)s[i] & 0xc0) == 0x80) i--;
    out[i] = 0;
    return out;
}

static const char *st_request(tg_ui *ui);

static int st_ready(tg_ui *ui) {
    if (ui->st_out) return 1;
    ui->st_view = malloc(ST_CAP);
    ui->st_modal = malloc(ST_CAP);
    ui->st_last = malloc(ST_OUT_CAP);
    ui->st_out = malloc(ST_OUT_CAP);
    ui->st_app = malloc(ST_CAP);
    ui->st_fields = malloc(ST_CAP);
    ui->st_struct = malloc(ST_CAP);
    ui->st_last_struct = malloc(ST_CAP);
    if (!ui->st_view || !ui->st_modal || !ui->st_last || !ui->st_out || !ui->st_app || !ui->st_fields ||
        !ui->st_struct || !ui->st_last_struct) {
        free(ui->st_view); free(ui->st_modal); free(ui->st_last); free(ui->st_out);
        free(ui->st_app); free(ui->st_fields); free(ui->st_struct); free(ui->st_last_struct);
        ui->st_view = ui->st_modal = ui->st_last = ui->st_out = NULL;
        ui->st_app = ui->st_fields = ui->st_struct = ui->st_last_struct = NULL;
        return 0;
    }
    ui->st_view_n = ui->st_modal_n = ui->st_last_n = ui->st_app_n = ui->st_fields_n = 0;
    ui->st_struct_n = ui->st_last_struct_n = 0;
    ui->st_app_on = 0;
    return 1;
}

static const char *const ITEM_KIND[] = { "submenu", "toggle", "choice", "slider", "action", "header", "picker",
                                         "hero", "live", "row", "alert", "note", "filter", "bar", "log", "meter", "tile" };

void ui_state_pane(tg_ui *ui, const tg_ui_screen *s) {
    if (!st_ready(ui)) return;
    char a[ST_FIELD + 1], b[ST_FIELD + 1], c[ST_FIELD + 1], d[ST_FIELD + 1];
    char *o = ui->st_view;
    size_t *n = &ui->st_view_n;
    ui->st_app_on = 0;
    *n = 0;
    ui->st_modal_n = 0;
    st_add(o, n, ST_CAP, "view\tpane\nfocus\t%s\npage\t%d\ntab\t%d\n", s->focus ? "content" : "rail", s->dim_rail ? 1 : 0, s->tab);
    for (int i = 0; i < s->ntabs; i++)
        st_add(o, n, ST_CAP, "rail\t%d\t%s\t%s\n", i, st_field(a, s->tabs[i].label), st_field(b, s->tabs[i].value));
    st_add(o, n, ST_CAP, "title\t%s\nnote\t%s\t%d\nstatus\t%s\nhint\t%s\nsel\t%d\n", st_field(a, s->head.title),
           st_field(b, s->head.note), s->head.note_failed, st_field(c, s->head.status), st_field(d, s->hint),
           s->scroll ? -1 : s->sel);   /* a scrolling pane's sel counts the rows above, no selection */
    for (int i = 0; i < s->n; i++) {
        const tg_ui_item *it = &s->items[i];
        int k = it->kind >= 0 && it->kind < (int)(sizeof ITEM_KIND / sizeof ITEM_KIND[0]) ? it->kind : 0;
        char flags[4] = "", *f = flags;
        if (tg_ui_move(it, 1, 0, 0) == 0) *f++ = 's';
        if (it->danger) *f++ = 'd';
        *f = 0;
        st_add(o, n, ST_CAP, "item\t%d\t%s\t%s\t%s\t%s\t%s\t%s\n", i, ITEM_KIND[k], flags, st_field(a, it->label),
               st_field(b, it->value), st_field(c, it->detail), st_field(d, it->tag));
    }
}

void ui_state_message(tg_ui *ui, const char *title, const char *text) {
    if (!st_ready(ui)) return;
    char a[ST_FIELD + 1], b[ST_FIELD + 1];
    ui->st_app_on = 0;
    ui->st_view_n = ui->st_modal_n = 0;
    st_add(ui->st_view, &ui->st_view_n, ST_CAP, "view\tmessage\ntitle\t%s\ntext\t%s\n", st_field(a, title), st_field(b, text));
}

void ui_state_dropdown(tg_ui *ui, const char *title, const char *const *options, int n, int current, int sel) {
    if (!st_ready(ui)) return;
    char a[ST_FIELD + 1];
    ui->st_modal_n = 0;
    st_add(ui->st_modal, &ui->st_modal_n, ST_CAP, "modal\tdropdown\nmtitle\t%s\nmsel\t%d\nmcurrent\t%d\n", st_field(a, title), sel, current);
    for (int i = 0; i < n; i++) st_add(ui->st_modal, &ui->st_modal_n, ST_CAP, "option\t%d\t%s\n", i, st_field(a, options[i]));
}

void ui_state_dialog(tg_ui *ui, const char *title, const char *text, const char *ok, const char *alt, int danger, int focus) {
    if (!st_ready(ui)) return;
    char a[ST_FIELD + 1], b[ST_FIELD + 1];
    ui->st_modal_n = 0;
    st_add(ui->st_modal, &ui->st_modal_n, ST_CAP, "modal\tdialog\nmtitle\t%s\nmtext\t%s\nmsel\t%d\nmdanger\t%d\n",
           st_field(a, title), st_field(b, text), focus, danger);
    st_add(ui->st_modal, &ui->st_modal_n, ST_CAP, "option\t0\t%s\noption\t1\t%s\n", st_field(a, ok), st_field(b, alt ? alt : "Cancel"));
}

void ui_state_detail(tg_ui *ui, const char *title, const char *text, int first, int lines) {
    if (!st_ready(ui)) return;
    char a[ST_FIELD + 1], b[ST_FIELD + 1];
    ui->st_modal_n = 0;
    st_add(ui->st_modal, &ui->st_modal_n, ST_CAP, "modal\tdetail\nmtitle\t%s\nmtext\t%s\nmsel\t%d\nmlines\t%d\n",
           st_field(a, title), st_field(b, text), first, lines);
}

void ui_state_modal_end(tg_ui *ui) { ui->st_modal_n = 0; }

/* ---- an app's own screens (tg_ui_report_*, docs/mods.md "Driving the UI") ---- */

/* Kinds that are readings or headings: nothing to select, as on a tg_ui_pane's own items */
static int st_selectable(int kind) {
    return kind != TG_ITEM_HEADER && kind != TG_ITEM_ROW && kind != TG_ITEM_LIVE && kind != TG_ITEM_NOTE &&
           kind != TG_ITEM_HERO && kind != TG_ITEM_BAR && kind != TG_ITEM_LOG;
}

void tg_ui_report_screen(tg_ui *ui, const tg_ui_report *r) {
    if (!tg_ui_report_wanted(ui) || !st_ready(ui)) return;
    char a[ST_FIELD + 1], b[ST_FIELD + 1], c[ST_FIELD + 1];
    const char *name = r->screen ? r->screen : "";
    if (!ui->st_app_on || strncmp(name, ui->st_screen, sizeof ui->st_screen - 1)) ui->st_fields_n = 0;
    snprintf(ui->st_screen, sizeof ui->st_screen, "%s", name);
    ui->st_app_on = 1;
    ui->st_modal_n = 0;
    ui->st_app_n = 0;
    st_add(ui->st_app, &ui->st_app_n, ST_CAP, "view\tapp\nscreen\t%s\ntitle\t%s\nnote\t%s\t%d\nsel\t%d\n",
           st_field(a, r->screen), st_field(b, r->title), st_field(c, r->note), r->note_failed, r->sel);
    for (int i = 0; i < r->nrows; i++) {
        const tg_ui_report_row *row = &r->rows[i];
        const int k = row->kind >= 0 && row->kind < (int)(sizeof ITEM_KIND / sizeof ITEM_KIND[0]) ? row->kind : TG_ITEM_ROW;
        char flags[4] = "", *f = flags;
        if (st_selectable(k)) *f++ = 's';
        if (row->danger) *f++ = 'd';
        *f = 0;
        const char *fl = st_field(a, row->label), *fv = st_field(b, row->value);
        st_add(ui->st_app, &ui->st_app_n, ST_CAP, "item\t%d\t%s\t%s\t%s\t%s\t\t\n", i, ITEM_KIND[k], flags, fl, fv);
        for (int j = 0; j < row->noptions; j++)
            st_add(ui->st_app, &ui->st_app_n, ST_CAP, "opt\t%d\t%d\t%s\n", i, j, st_field(a, row->options[j]));
        if (k == TG_ITEM_SLIDER && row->min <= row->max)
            st_add(ui->st_app, &ui->st_app_n, ST_CAP, "range\t%d\t%d\t%d\n", i, row->min, row->max);
    }
}

void tg_ui_report_fields(tg_ui *ui, const tg_ui_report_field *f, int n) {
    if (!ui->st_app_on || !ui->st_app || !tg_ui_report_wanted(ui)) return;
    char a[ST_FIELD + 1], b[ST_FIELD + 1];
    ui->st_fields_n = 0;
    for (int i = 0; i < n; i++)
        st_add(ui->st_fields, &ui->st_fields_n, ST_CAP, "field\t%s\t%s\n", st_field(a, f[i].key), st_field(b, f[i].value));
}

int tg_ui_report_wanted(tg_ui *ui) {
    if (!ui->st_live) return 0;
    return *st_request(ui) != 0;
}

/* The host's token while its request is fresh, else "": without a host nothing is written. */
static const char *st_request(tg_ui *ui) {
    const int64_t now = tgc_mono_ms();
    /* no request known: the file is looked at about 10 times a second, so a frame costs nothing then */
    if (!ui->st_token[0] && ui->st_req_ms && now - ui->st_req_ms < ST_REQ_MS) return ui->st_token;
    ui->st_req_ms = now;
    char p[TGC_PATH_MAX];
    struct stat st;
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_UI_STATE_REQ);
    if (stat(p, &st) != 0 || labs((long)(time(NULL) - st.st_mtime)) > TG_LIMIT_UI_STATE_REQ_S) {
        ui->st_token[0] = ui->st_written[0] = 0;
        ui->st_last_n = ui->st_last_struct_n = 0;   /* the next request gets the state even if nothing changed */
        ui->st_app_n = ui->st_fields_n = 0;         /* an app's report is stale by then: it reports again first */
        ui->st_screen[0] = 0;
        memset(&ui->st_req, 0, sizeof ui->st_req);
        return ui->st_token;
    }
    if (st.st_ino != ui->st_req.st_ino || st.st_size != ui->st_req.st_size ||
        st.st_mtim.tv_sec != ui->st_req.st_mtim.tv_sec || st.st_mtim.tv_nsec != ui->st_req.st_mtim.tv_nsec) {
        char b[sizeof ui->st_token];
        if (tgc_read(p, b, sizeof b) < 0) b[0] = 0;
        size_t k = strcspn(b, "\t\r\n");
        b[k] = 0;
        memcpy(ui->st_token, b, k + 1);
        ui->st_req = st;
    }
    return ui->st_token;
}

/* The header and the screen (or message, modal) without the seq line and the live fields: what a key
 * count or a screen change rewrites at once. Fields alone wait for ST_FIELD_MS. */
static void st_build(tg_ui *ui, int shown) {
    ui->st_struct_n = 0;
    st_add(ui->st_struct, &ui->st_struct_n, ST_CAP, "req\t%s\npid\t%d\napp\t%s\nopen\t%d\nkeys\t%u\ndropped\t%u\n", ui->st_token,
           (int)getpid(), ui->app, shown, ui->st_keys, ui->st_dropped);
    if (!shown) return;
    const size_t bn = ui->st_app_on ? ui->st_app_n : ui->st_view_n;
    const size_t mn = ui->st_modal_n;
    if (ui->st_struct_n + bn + mn >= ST_CAP) return;
    memcpy(ui->st_struct + ui->st_struct_n, ui->st_app_on ? ui->st_app : ui->st_view, bn);
    ui->st_struct_n += bn;
    if (mn) {
        memcpy(ui->st_struct + ui->st_struct_n, ui->st_modal, mn);
        ui->st_struct_n += mn;
    }
}

static void st_write(tg_ui *ui, int shown) {
    if (!ui->st_live) return;
    const char *token = st_request(ui);
    if (!*token || !st_ready(ui)) return;
    if (shown && ui->st_app_on && !ui->st_app_n) return;   /* not reported since the request came: nothing true to say */
    st_build(ui, shown);
    const size_t fn = shown && ui->st_app_on ? ui->st_fields_n : 0;
    if (ui->st_struct_n + fn >= ST_CAP) return;
    size_t n = ui->st_struct_n;
    memcpy(ui->st_out, ui->st_struct, n);
    memcpy(ui->st_out + n, ui->st_fields, fn);
    n += fn;
    if (n == ui->st_last_n && !memcmp(ui->st_out, ui->st_last, n)) return;
    const int64_t now = tgc_mono_ms();
    if (ui->st_struct_n == ui->st_last_struct_n && !memcmp(ui->st_struct, ui->st_last_struct, ui->st_struct_n) &&
        now - ui->st_field_ms < ST_FIELD_MS)
        return;
    char head[64];
    const int hn = snprintf(head, sizeof head, "tgui\t1\nseq\t%u\n", ++ui->st_seq);
    memcpy(ui->st_last, ui->st_out, n);
    ui->st_last_n = n;
    memcpy(ui->st_last_struct, ui->st_struct, ui->st_struct_n);
    ui->st_last_struct_n = ui->st_struct_n;
    ui->st_field_ms = now;
    char p[TGC_PATH_MAX], tmp[TGC_PATH_MAX + 16];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_UI_STATE);
    snprintf(tmp, sizeof tmp, "%s.%d", p, (int)getpid());
    /* no fsync: what is on screen now, worthless after a power cut */
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    int ok = hn > 0 && write(fd, head, (size_t)hn) == hn && write(fd, ui->st_out, n) == (ssize_t)n;
    fchmod(fd, 0644);
    close(fd);
    if (!ok || rename(tmp, p) < 0) {             /* retried at the next call, the key wait's polls included */
        unlink(tmp);
        ui->st_written[0] = 0;
        return;
    }
    memcpy(ui->st_last, ui->st_out, n);
    ui->st_last_n = n;
    snprintf(ui->st_written, sizeof ui->st_written, "%s", token);
}

void ui_state_flush(tg_ui *ui) { st_write(ui, 1); }

/* while waiting for a key: a new request gets the state at once, not at the next key */
void ui_state_poll(tg_ui *ui) {
    if (!ui->st_live) return;
    const char *token = st_request(ui);
    if (*token && strcmp(token, ui->st_written)) st_write(ui, 1);
}

/* An app's lock file, which core.display checks every round and removes when nobody holds it. That
 * can fall between our open and our lock: the lock counts only while the path still names the locked
 * file. Its check also takes the lock for a moment, so one refusal does not mean another app. */
static int lock_file(const char *path) {
    for (int tries = 0; tries < 20; tries++) {
        if (tries) usleep(2000);
        int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) return -1;
        struct stat locked, named;
        if (flock(fd, LOCK_EX | LOCK_NB) == 0 && fstat(fd, &locked) == 0 && stat(path, &named) == 0 &&
            locked.st_dev == named.st_dev && locked.st_ino == named.st_ino) return fd;
        close(fd);
    }
    return -1;
}

/* ---- core.display's socket ------------------------------------------------ */

/* One datagram to core.display's worker: a button sound, or 'f' (popup frame). 1 sent, else 0 with errno. */
static int display_send(tg_ui *ui, unsigned char what) {
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    char path[TGC_PATH_MAX];
    tgc_join(path, sizeof path, TG_PATH_RUN, TG_FILE_UI_SOUND_SOCKET);
    if (strlen(path) >= sizeof a.sun_path) { errno = ENAMETOOLONG; return 0; }
    strcpy(a.sun_path, path);
    if (ui->sound_fd < 0) {
        ui->sound_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        if (ui->sound_fd >= 0 &&
            (fcntl(ui->sound_fd, F_SETFD, FD_CLOEXEC) < 0 ||
#ifdef TG_HOST   /* scripted keys come faster than the reader empties the queue (10 on Linux) */
             setsockopt(ui->sound_fd, SOL_SOCKET, SO_SNDTIMEO, &(struct timeval){ .tv_sec = 1 }, sizeof(struct timeval)) < 0)) {
#else
             fcntl(ui->sound_fd, F_SETFL, O_NONBLOCK) < 0)) {
#endif
            int e = errno;
            close(ui->sound_fd);
            ui->sound_fd = -1;
            errno = e;
        }
    }
    return ui->sound_fd >= 0 && sendto(ui->sound_fd, &what, 1, 0, (struct sockaddr *)&a, sizeof a) == 1;
}

/* ---- popup mode: frames for core.display ---------------------------------- */

#ifndef __linux__   /* the mods' host tests on macOS */
#define fallocate(fd, mode, off, len) ftruncate(fd, (off) + (len))
#endif

/* The frame file: in RAM behind a link at the path core.display reads, since on /data a write can
 * wait for the flash (330 ms seen). Room is reserved, as a full tmpfs is a SIGBUS at the first write
 * otherwise; without room it is on /data. The lock tells core.display that the file is in use: it
 * empties the one a crashed app left. -1: neither. */
static int popup_file(const char *p, off_t len) {
    char ram[TGC_PATH_MAX];
    tgc_join(ram, sizeof ram, TG_PATH_RAM_TMP, TG_FILE_POPUP_FRAME);
    unlink(p);
    unlink(ram);
    int fd = open(ram, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd >= 0) {
        if (flock(fd, LOCK_SH) == 0 && fallocate(fd, 0, 0, len) == 0 && symlink(ram, p) == 0) return fd;
        close(fd);
        unlink(ram);
    }
    fd = open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd >= 0 && ftruncate(fd, len) < 0) { close(fd); fd = -1; }
    return fd;
}

static int popup_open(tg_ui *ui) {
    char p[TGC_PATH_MAX], l[TGC_PATH_MAX];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_POPUP);
    tgc_join(l, sizeof l, TG_PATH_RUN, TG_FILE_POPUP_LOCK);
    ui->popup_lock = lock_file(l);
    if (ui->popup_lock < 0) {
        ui_log(ui, 'W', "popup: another app has one open");
        return -2;
    }
    const int px = ui->overlay ? 0 : ui->pop_x, py = ui->overlay ? 0 : ui->pop_y, pw = ui->overlay ? TG_UI_W : ui->pop_w, ph = ui->overlay ? TG_UI_H : ui->pop_h;
    ui->popup_len = sizeof(tg_popup_hdr) + (size_t)pw * ph * 4;
    /* A crashed holder can leave both its mapping and its acknowledgement behind. */
    char ack[TGC_PATH_MAX];
    tgc_join(ack, sizeof ack, TG_PATH_RUN, TG_FILE_POPUP ".shown");
    unlink(ack);
    ui->popup_fd = popup_file(p, (off_t)ui->popup_len);
    if (ui->popup_fd < 0) return -1;
    void *m = mmap(NULL, ui->popup_len, PROT_READ | PROT_WRITE, MAP_SHARED, ui->popup_fd, 0);
    if (m == MAP_FAILED) return -1;
    ui->popup_map = m;
    *ui->popup_map = (tg_popup_hdr){ .magic = TG_POPUP_MAGIC, .x = px, .y = py, .w = pw, .h = ph };
    ui->popup = 1;
    (void)display_send(ui, 'f');   /* core.display prepares the slide while the app draws */
    return 0;
}

static void popup_close(tg_ui *ui) {
    if (ui->popup_map) munmap(ui->popup_map, ui->popup_len);
    ui->popup_map = NULL;
    if (ui->popup_fd >= 0) {
        char p[TGC_PATH_MAX];
        tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_POPUP);
        unlink(p);
        tgc_join(p, sizeof p, TG_PATH_RAM_TMP, TG_FILE_POPUP_FRAME);
        unlink(p);
        close(ui->popup_fd);
    }
    if (ui->popup_lock >= 0) {
        close(ui->popup_lock);
        (void)display_send(ui, 'f');   /* the card goes now */
    }
    ui->popup_fd = ui->popup_lock = -1;
    ui->popup = 0;
}

/* the card's changed pixels, premultiplied (the UI's bitmaps are), published with the changed
 * area so core.display copies and redraws only that (tg_popup.h). `boxes`: what the app says it
 * changed; NULL: what was drawn on, or the whole card once the app has the canvas pointer. */
static int popup_present(tg_ui *ui, const tg_ui_box *boxes, int n) {
    tg_popup_hdr *h = ui->popup_map;
    tg_popup_rect a[UI_DIRTY_MAX] = { { 0, 0, h->w, h->h } };
    int na = 1;
    if (h->seq && boxes && n <= UI_DIRTY_MAX) {
        na = 0;
        for (int i = 0; i < n; i++) {
            ui_box r;
            if (rect_norm(boxes[i], &r)) a[na++] = (tg_popup_rect){ r.x0 - h->x, r.y0 - h->y, r.x1 - h->x, r.y1 - h->y };
        }
    } else if (h->seq && !boxes && !ui->direct) {
        for (na = 0; na < ui->ndamage; na++)
            a[na] = (tg_popup_rect){ ui->damage[na].x0 - h->x, ui->damage[na].y0 - h->y, ui->damage[na].x1 - h->x, ui->damage[na].y1 - h->y };
    }
    ui->ndamage = 0;
    for (int i = 0; i < na; i++) ui->stat.px += (uint32_t)((a[i].x1 - a[i].x0) * (a[i].y1 - a[i].y0));
    const uint32_t t0 = ui_us();
    const int published = tg_popup_write_areas(h, ui->px + (size_t)h->y * TG_UI_W + h->x, TG_UI_W, 0, a, na);
    ui->stat.conv_us = ui_us() - t0;
    if (!published) return 0;
    (void)display_send(ui, 'f');   /* not taken: core.display looks every 20 ms anyway */
    if (!ui->pushed++) ui_log(ui, 'I', "first popup frame");
    return 0;
}

/* core.display's answer: it showed the first frame */
__attribute__((unused)) static int popup_shown(void) {
    char p[TGC_PATH_MAX];
    tgc_join(p, sizeof p, TG_PATH_RUN, TG_FILE_POPUP ".shown");
    return access(p, F_OK) == 0;
}

enum { UI_KEY_BACK_HELD = TG_UI_CLICK + 1 };

/* ---- the pointer ---------------------------------------------------------- */

/* the screen's targets changed under the pointer: resting, it chooses nothing, and whatever it
 * reaches next counts as new */
void ui_pointer_anchor(tg_ui *ui) {
    ui->anchored = 1;
    ui->anchor_x = ui->ptr_x;
    ui->anchor_y = ui->ptr_y;
    ui->hover = (tg_ui_target){ 0 };
}

/* x, y: where the pointer is, or for a click where the trigger was pressed */
static int pointer_event(tg_ui *ui, int x, int y, int click) {
    ui->ptr_x = x;
    ui->ptr_y = y;
    if (!ui->pointer) return click ? TG_UI_OK : TG_UI_NONE;
    /* aimed off the screen: not a click on what is behind the card */
    if (click && (x < 0 || y < 0 || x >= TG_UI_W || y >= TG_UI_H)) return TG_UI_NONE;
    if (!click && ui->anchored &&
        llabs((long long)x - ui->anchor_x) < UI_HOVER_SLACK && llabs((long long)y - ui->anchor_y) < UI_HOVER_SLACK)
        return TG_UI_NONE;
    ui->anchored = 0;
    tg_ui_target t = ui_hit_at(ui, x, y);
    int same = t.zone == ui->hover.zone && t.index == ui->hover.index;
    int left_tab = ui->hover.zone == TG_UI_TAB;      /* its highlight goes */
    /* a click may open another screen: its target at the same zone and index is a new one */
    ui->hover = click ? (tg_ui_target){ 0 } : t;
    int target = t.zone == TG_UI_TAB || t.zone == TG_UI_ITEM || t.zone == TG_UI_CUSTOM;
    if (!click && (same || (!target && !left_tab))) return TG_UI_NONE;
    ui->hit = t;
    ui->pointing = 1;
    /* a list the click opens goes under the clicked row, which may not be the drawn selection */
    if (click && t.zone == TG_UI_ITEM) ui_row_box(ui, t.index);
    return click ? TG_UI_CLICK : TG_UI_POINT;
}

/* a button moved the selection: the resting hand must not take it back */
static void pointer_rest(tg_ui *ui) {
    ui->pointing = 0;
    ui_pointer_anchor(ui);
    ui_touch_cancel(ui);
}

void tg_ui_pointer(tg_ui *ui, int on) { ui->pointer = on; }
tg_ui_target tg_ui_hit(const tg_ui *ui) { return ui->hit; }
void tg_ui_target_add(tg_ui *ui, int x, int y, int w, int h, int id) { ui_hit_add(ui, x, y, w, h, TG_UI_CUSTOM, id); }
void tg_ui_targets_clear(tg_ui *ui) { ui->nhits = 0; }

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
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    pthread_mutex_lock(&ui->mu);
    for (int i = 0; i < UI_FRAMES; i++) if (ui->desc[i] == fb) ui->busy[i] = 0;
    ui->shown++;
    ui->shown_us = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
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
    if (ui->canvas) return -1;
    ui_state_flush(ui);
    if (boxes && n <= 0) return 0;
    ui->stat = (tg_ui_present_stat){ 0 };
    if (ui->popup) return popup_present(ui, boxes, n);
    if (!ui->disp) return -1;
    uint32_t t = ui_us();
    if (!stage_boxes(ui, boxes, n)) return 0;
    uint32_t t1 = ui_us();
    ui->stat.conv_us = t1 - t;
    int slot = -1;
    for (int t = 0; t < 50 && slot < 0; t++) {   /* the display returns a frame once the next one shows */
        pthread_mutex_lock(&ui->mu);
        for (int i = 0; i < UI_FRAMES; i++) if (!ui->busy[i]) { slot = i; break; }
        if (slot >= 0) ui->busy[slot] = 1;
        pthread_mutex_unlock(&ui->mu);
        if (slot < 0) usleep(10000);
    }
    t = ui_us();
    ui->stat.wait_us = t - t1;
    if (slot < 0) { ui_log(ui, 'W', "no free frame"); return -1; }
    slot_fill(ui, slot);
    t1 = ui_us();
    ui->stat.copy_us = t1 - t;
    const int pr = H.push_frame(ui->disp, ui->plane, ui->desc[slot]);
    ui->stat.push_us = ui_us() - t1;
    if (pr != 0) {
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
    int fd = lock_file(p);
    if (fd < 0) {
        ui_log(ui, 'E', "GUI-hide lease unavailable (another app in front?)");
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

/* ---- device: RC Motion 3 ------------------------------------------------- */

/* DJI's uinput devices, found by name; dji_glasses creates them anew when it restarts. The other
 * two exist without a controller, so nothing is taken until the wheel's is there. */
static void motion_scan(tg_ui *ui) {
    static const char *const names[UI_MOTION_DEVS] = { TG_MOTION_TOUCH_DEV, TG_MOTION_BACK_DEV, TG_MOTION_WHEEL_DEV };
    int found[UI_MOTION_DEVS] = { -1, -1, -1 };
    for (int n = 0; n < 32; n++) {
        char p[64], name[80] = "";
        snprintf(p, sizeof p, "%s/event%d", TG_PATH_INPUT_DIR, n);
        int fd = open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) continue;
        int i = UI_MOTION_DEVS;
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0)
            for (i = 0; i < UI_MOTION_DEVS; i++)
                if (ui->motion_fd[i] < 0 && found[i] < 0 && !strcmp(name, names[i])) break;
        if (i == UI_MOTION_DEVS) close(fd);
        else found[i] = fd;
    }
    int present = ui->motion_fd[UI_MOTION_WHEEL] >= 0 || found[UI_MOTION_WHEEL] >= 0;
    for (int i = 0; i < UI_MOTION_DEVS; i++) {
        if (found[i] < 0) continue;
        if (!present) { close(found[i]); continue; }
        /* the hidden UI must not act on it; refused under enforcing */
        if (ioctl(found[i], EVIOCGRAB, 1) < 0 && !ui->grab_warned++) ui_log(ui, 'W', "no grab on %s: %s", names[i], strerror(errno));
        ui->motion_fd[i] = found[i];
        if (i == UI_MOTION_TOUCH) tgm_reset(&ui->touch);
    }
}

static void motion_drop(tg_ui *ui, int i) {
    if (ui->motion_fd[i] < 0) return;
    close(ui->motion_fd[i]);
    ui->motion_fd[i] = -1;
    if (i == UI_MOTION_BACK) ui->back_down_ms[1] = 0;   /* its release will not arrive */
}

static void motion_open(tg_ui *ui) {
    if (ui->motion_watch < 0) {
        ui->motion_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        /* IN_ATTRIB: a new node may only become readable after its creation */
        if (ui->motion_watch < 0 || inotify_add_watch(ui->motion_watch, TG_PATH_INPUT_DIR, IN_CREATE | IN_ATTRIB) < 0)
            ui_log(ui, 'W', "a controller connecting later is not seen: %s", strerror(errno));
    }
    motion_scan(ui);
}

static void motion_close(tg_ui *ui) {
    for (int i = 0; i < UI_MOTION_DEVS; i++) motion_drop(ui, i);
    if (ui->motion_watch >= 0) close(ui->motion_watch);
    ui->motion_watch = -1;
}

void ui_touch_cancel(tg_ui *ui) {
    struct input_event ev;
    if (ui->motion_fd[UI_MOTION_TOUCH] >= 0)
        while (read(ui->motion_fd[UI_MOTION_TOUCH], &ev, sizeof ev) == (ssize_t)sizeof ev) tgm_feed(&ui->touch, &ev);
    tgm_cancel(&ui->touch);
}

void tg_ui_motion(tg_ui *ui, int on) {
    if (ui->canvas) return;
    ui->motion = on;
    if (on) motion_open(ui);
    else motion_close(ui);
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
    if (ui->motion) motion_open(ui);
    return 0;
}

static void *key_close(void *fd) { close(*(int *)fd); return NULL; }

/* A grabbed device's keys go to everyone again as soon as its close starts, but the close takes the kernel
 * ~0.2 s: both at once, or a press just after the popup went is lost while the other one closes. */
static void keys_close(tg_ui *ui) {
    pthread_t t;
    int aside = ui->key_fd[0] >= 0 && pthread_create(&t, NULL, key_close, &ui->key_fd[0]) == 0;
    for (int i = aside; i < 2; i++) if (ui->key_fd[i] >= 0) close(ui->key_fd[i]);
    if (aside) pthread_join(t, NULL);
    ui->key_fd[0] = ui->key_fd[1] = -1;
    motion_close(ui);
}

/* src: 0 the goggles' button, 1 the controller's; each holds on its own */
static int back_key(tg_ui *ui, int src, int value) {
    if (value == 1) ui->back_down_ms[src] = tgc_mono_ms();
    else if (value == 0 && ui->back_down_ms[src]) { ui->back_down_ms[src] = 0; return TG_UI_BACK; }
    return TG_UI_NONE;
}

static int motion_key(tg_ui *ui, int dev, const struct input_event *ev) {
    if (ev->type != EV_KEY) return TG_UI_NONE;
    if (dev == UI_MOTION_BACK) return ev->code == TG_MOTION_BACK_CODE ? back_key(ui, 1, ev->value) : TG_UI_NONE;
    if (ev->value == 1) {
        if (ev->code == TG_MOTION_CLICK_CODE) return TG_UI_OK;
        if (ev->code == TG_MOTION_CW_CODE) return TG_UI_DOWN;
        if (ev->code == TG_MOTION_CCW_CODE) return TG_UI_UP;
    }
    if (ev->value == 0) return TG_UI_NONE;
    if (ev->code == TG_MOTION_UP_CODE) return TG_UI_UP;
    if (ev->code == TG_MOTION_DOWN_CODE) return TG_UI_DOWN;
    if (ev->code == TG_MOTION_LEFT_CODE) return TG_UI_LEFT;
    if (ev->code == TG_MOTION_RIGHT_CODE) return TG_UI_RIGHT;
    return TG_UI_NONE;
}

/* the press that opened us */
static int just_opened(tg_ui *ui) {
    if (tgc_mono_ms() - ui->opened_ms >= 400) return 0;
    ui->st_dropped++;
    ui_state_flush(ui);
    return 1;
}

static int motion_read(tg_ui *ui, int dev) {
    struct input_event ev;
    int moved = 0;
    while (read(ui->motion_fd[dev], &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (dev == UI_MOTION_TOUCH) {
            int r = tgm_feed(&ui->touch, &ev);
            moved |= r & TGM_MOVE;
            if (!(r & TGM_CLICK) || just_opened(ui)) continue;
            int k = pointer_event(ui, ui->touch.press_x, ui->touch.press_y, 1);
            if (k != TG_UI_NONE) return k;
        } else {
            if (ev.type != EV_KEY || just_opened(ui)) continue;
            int k = motion_key(ui, dev, &ev);
            if (k == TG_UI_NONE) continue;
            ui->repeat = ev.value == 2 && (k == TG_UI_UP || k == TG_UI_DOWN);
            return k;
        }
    }
    /* once per batch: the pointer reports 200 times a second, a redraw takes longer */
    return moved ? pointer_event(ui, ui->touch.x, ui->touch.y, 0) : TG_UI_NONE;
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

static int key_next(tg_ui *ui, int timeout_ms) {
    int64_t end = timeout_ms < 0 ? -1 : tgc_mono_ms() + timeout_ms;
    const char *devs[2] = { TG_KEY_BACK_DEV, TG_KEY_UP_DEV };
    /* the devices are read at least once: an app whose frames run late asks with 0 and must still get keys */
    for (int first = 1; !g_stop; first = 0) {
        int64_t now = tgc_mono_ms();
        if (now - ui->served_ms >= 50) {         /* not at the pointer's rate */
            answer_screencap(ui);
            ui_state_poll(ui);
            ui->served_ms = now;
        }
        for (int i = 0; i < 2; i++)
            if (ui->back_down_ms[i] && now - ui->back_down_ms[i] >= 1500) {
                ui->back_down_ms[0] = ui->back_down_ms[1] = 0;
                return UI_KEY_BACK_HELD;
            }
        if (end >= 0 && now >= end && !first) return TG_UI_NONE;
        struct pollfd pf[3 + UI_MOTION_DEVS] = { { ui->key_fd[0], POLLIN, 0 }, { ui->key_fd[1], POLLIN, 0 },
                                                 { ui->motion_watch, POLLIN, 0 } };
        for (int i = 0; i < UI_MOTION_DEVS; i++) pf[3 + i] = (struct pollfd){ ui->motion_fd[i], POLLIN, 0 };
        int wait = 100;
        if (ui->held && ui->held_next_ms - now < wait) wait = ui->held_next_ms > now ? (int)(ui->held_next_ms - now) : 0;
        if (end >= 0 && end - now < wait) wait = end > now ? (int)(end - now) : 0;
        int r = poll(pf, 3 + UI_MOTION_DEVS, wait);
        if (r < 0 && errno != EINTR) return TG_UI_EXIT;
        /* not while its events wait: asking the driver for its state drops them (evdev) */
        if (r >= 0 && !pf[0].revents && !pf[1].revents) {
            int k = held_key(ui, tgc_mono_ms());
            if (k) { ui->repeat = 1; return k; }
        }
        if (r <= 0) continue;
        for (int i = 0; i < 2; i++) {
            if (pf[i].revents & (POLLERR | POLLHUP | POLLNVAL)) return TG_UI_EXIT;
            if (!(pf[i].revents & POLLIN)) continue;
            struct input_event ev;
            while (read(ui->key_fd[i], &ev, sizeof ev) == (ssize_t)sizeof ev) {
                if (ev.type != EV_KEY || just_opened(ui)) continue;
                for (size_t k = 0; k < sizeof KEYMAP / sizeof KEYMAP[0]; k++) {
                    if (strcmp(KEYMAP[k].dev, devs[i]) || KEYMAP[k].code != ev.code) continue;
                    if (KEYMAP[k].key == TG_UI_BACK) {
                        if (back_key(ui, 0, ev.value)) return TG_UI_BACK;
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
        int rescan = 0;
        for (int i = 0; i < UI_MOTION_DEVS; i++) {
            if (pf[3 + i].revents & (POLLERR | POLLHUP | POLLNVAL)) {   /* dji_glasses restarted */
                motion_drop(ui, i);
                if (i == UI_MOTION_WHEEL) {      /* no controller: let the others go */
                    motion_drop(ui, UI_MOTION_TOUCH);
                    motion_drop(ui, UI_MOTION_BACK);
                }
                rescan = 1;
            } else if (pf[3 + i].revents & POLLIN) {
                int k = motion_read(ui, i);
                if (k != TG_UI_NONE) return k;
            }
        }
        if (pf[2].revents & POLLIN) {
            char buf[512];
            while (read(ui->motion_watch, buf, sizeof buf) > 0) {}
            rescan = 1;
        }
        if (rescan) motion_scan(ui);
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
void tg_ui_motion(tg_ui *ui, int on) { (void)ui; (void)on; }
void ui_touch_cancel(tg_ui *ui) { (void)ui; }

/* a key's name, or the pointer: POINT@x:y and CLICK@x:y */
static int token_key(tg_ui *ui, const char *tok) {
    static const char *names[] = { "", "UP", "DOWN", "LEFT", "RIGHT", "OK", "BACK", "EXIT" };
    int x, y;
    if (sscanf(tok, "POINT@%d:%d", &x, &y) == 2) return pointer_event(ui, x, y, 0);
    if (sscanf(tok, "CLICK@%d:%d", &x, &y) == 2) return pointer_event(ui, x, y, 1);
    for (int i = 1; i < 8; i++) if (!strcmp(tok, names[i])) return i == TG_UI_EXIT ? UI_KEY_BACK_HELD : i;
    return TG_UI_NONE;
}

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
            ui_box r;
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
    if (ui->canvas) return -1;
    ui_state_flush(ui);
    int shown = !boxes;
    for (int i = 0; boxes && i < n && !shown; i++) shown = rect_norm(boxes[i], &(ui_box){ 0 });
    ui->stat = (tg_ui_present_stat){ 0 };
    if (ui->check_rects) {
        check_canvas(ui, boxes, n);
        if (shown) check_slot(ui, boxes, n);
    }
    if (!shown) return 0;
    if (ui->popup) popup_present(ui, boxes, n);
    const char *pat = getenv("TG_UI_DUMP");      /* e.g. /tmp/x/frame-%03d.ppm */
    ui->pushed++;
    if (!pat) return 0;
    char p[512];
    snprintf(p, sizeof p, pat, ui->dump_n++);
    FILE *f = fopen(p, "wb");
    if (!f) return -1;
    size_t pl = strlen(p);
    if (pl > 4 && !strcmp(p + pl - 4, ".pam")) {   /* a PAM keeps the alpha (straight), for what a popup shows over the video */
        fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", TG_UI_W, TG_UI_H);
        for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++) {
            uint8_t rgba[4] = { (uint8_t)(ui->px[i] >> 16), (uint8_t)(ui->px[i] >> 8), (uint8_t)ui->px[i], (uint8_t)(ui->px[i] >> 24) };
            fwrite(rgba, 1, 4, f);
        }
        fclose(f);
        return 0;
    }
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
static int key_next(tg_ui *ui, int timeout_ms) {
    static char *keys, *pos;
    answer_screencap(ui);
    if (!keys) { const char *k = getenv("TG_UI_KEYS"); keys = strdup(k ? k : ""); pos = keys; }
    if (!strcmp(keys, "-")) {   /* one key per line on stdin, as they come (host tests of tg ui) */
        static char line[32];
        static size_t len;
        int64_t end = timeout_ms < 0 ? -1 : tgc_mono_ms() + timeout_ms;
        while (!g_stop) {
            ui_state_poll(ui);
            int wait = end < 0 ? 100 : (int)(end - tgc_mono_ms());
            if (end >= 0 && wait <= 0) return TG_UI_NONE;
            struct pollfd pf = { 0, POLLIN, 0 };
            if (poll(&pf, 1, wait > 100 ? 100 : wait) <= 0) continue;
            char ch;
            if (read(0, &ch, 1) != 1) return TG_UI_EXIT;
            if (ch != '\n') { if (len < sizeof line - 1) line[len++] = ch; continue; }
            line[len] = 0;
            len = 0;
            int k = token_key(ui, line);
            if (k != TG_UI_NONE) return k;
        }
        return TG_UI_EXIT;
    }
    while (!g_stop && pos && *pos) {
        char *tok = pos;
        pos = strchr(pos, ',');
        if (pos) *pos++ = 0;
        if (!strcmp(tok, "TIMEOUT") && timeout_ms >= 0) return TG_UI_NONE;
        const size_t n = strlen(tok);
        ui->repeat = n > 1 && tok[n - 1] == '*';
        if (ui->repeat) tok[n - 1] = 0;
        int k = token_key(ui, tok);
        if (k != TG_UI_NONE) return k;
    }
    return TG_UI_EXIT;
}
#endif

/* keys counts the keys handed to the app; written when it next waits, it says the last one was handled */
int tg_ui_key(tg_ui *ui, int timeout_ms) {
    if (ui->canvas) return TG_UI_EXIT;           /* no buttons: waiting would block until killed */
    ui_state_flush(ui);
    ui->repeat = 0;
    int k = key_next(ui, timeout_ms);
    if (k == UI_KEY_BACK_HELD) {
        tg_ui_key_sound(ui, TG_UI_BACK);
        k = TG_UI_EXIT;
    } else tg_ui_key_sound(ui, k == TG_UI_CLICK && ui->hit.zone != TG_UI_CARD ? TG_UI_OK : k);
    if (k != TG_UI_NONE && k != TG_UI_POINT) {
        ui->st_keys++;
        if (k != TG_UI_CLICK) pointer_rest(ui);
    }
    return k;
}

int tg_ui_present(tg_ui *ui) { return tg_ui_present_rects(ui, NULL, 0); }

void tg_ui_key_sound(tg_ui *ui, int k) {
    if (ui->key_sounds && k >= TG_UI_UP && k <= TG_UI_BACK) {
        int ok = display_send(ui, 's');
        if (!ok && !ui->sound_warned) {
            const char *why = strerror(errno);
#ifdef TG_HOST
            fprintf(stderr, "%s: button sounds unavailable: %s\n", ui->app, why);
#else
            ui_log(ui, 'W', "button sounds unavailable: %s", why);
#endif
            ui->sound_warned = 1;
        } else if (ok) ui->sound_warned = 0;
    }
}

void tg_ui_key_sounds(tg_ui *ui) { ui->key_sounds = 1; }

/* ---- open / close -------------------------------------------------------- */

static void first_frame(tg_ui *ui, tg_ui_draw draw, void *ctx) {
    if (draw) { draw(ui, ctx); return; }
    tg_ui_message(ui, "", NULL);
    tg_ui_present(ui);
}

static tg_ui *open_common(const char *app, int popup, int x, int y, int w, int h, tg_ui_draw draw, void *ctx) {
    tg_ui *ui = calloc(1, sizeof *ui);
    if (!ui) return NULL;
    ui->overlay = popup == 3;
    ui->pop_x = x; ui->pop_y = y; ui->pop_w = w; ui->pop_h = h;
    snprintf(ui->app, sizeof ui->app, "%s", app ? app : "ui");
    ui->lease_fd = ui->key_fd[0] = ui->key_fd[1] = ui->popup_fd = ui->popup_lock = ui->sound_fd = -1;
#ifndef TG_HOST
    for (int i = 0; i < UI_MOTION_DEVS; i++) ui->motion_fd[i] = -1;
    ui->motion_watch = -1;
    ui->motion = 1;
    tgm_reset(&ui->touch);
#endif
    pthread_mutex_init(&ui->mu, NULL);
    ui->opened_ms = tgc_mono_ms();
    signal(SIGTERM, on_stop);
    signal(SIGINT, on_stop);
    signal(SIGHUP, SIG_IGN);

    char fonts[TGC_PATH_MAX];
    const char *fe = getenv("TG_UI_FONTS");      /* host previews: the repo's font dir */
    if (fe && *fe) snprintf(fonts, sizeof fonts, "%s", fe);
    else tgc_join(fonts, sizeof fonts, tgc_current_dir(), TG_FILE_UI_FONTS);
    ui->px = calloc((size_t)TG_UI_W * TG_UI_H, 4);
    ui->clip = (ui_box){ 0, 0, TG_UI_W, TG_UI_H };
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
    tg_ui_load_palette(ui);   /* the theme in force, for programs that never poll the file */
    if (popup) {
        /* the UI shows the card over itself; wait for core.display to say so */
        int rc = popup_open(ui);
        if (rc == -2) goto fail;
        if (rc == 0) {
            if (popup >= 2) tg_ui_present(ui);   /* a bar or an overlay: nothing yet */
            else first_frame(ui, draw, ctx);
#ifdef TG_HOST
            int ok = 1;
#else
            int ok = 0;
            /* its answer is a file, and creating one has taken over 1 s with the storage busy (after an install) */
            for (int i = 0; i < 1500 && !(ok = popup_shown()); i++) usleep(2000);
#endif
            if (ok && keys_open(ui) == 0) {
                ui_log(ui, 'I', "popup in front");
                ui->st_live = 1;
                ui_state_flush(ui);
                return ui;
            }
            keys_close(ui);
            ui_log(ui, 'W', "core.display did not show the popup%s", popup >= 2 ? "" : ": full screen instead");
        }
        popup_close(ui);
        if (popup >= 2) goto fail;
        ui->pushed = 0;
    }
#ifndef TG_HOST
    ui->nv12 = malloc(FRAME_BYTES);
    if (!ui->nv12) goto fail;
#endif
    if (screen_open(ui) < 0) goto fail;
    /* our first frame goes under the GUI before the GUI hides: no flash of the video plane */
    first_frame(ui, draw, ctx);
    /* a drawn first frame is the content: without it there is nothing to show. The empty one may fail, the app
     * draws its own next (Analog's channel list must open: it ends the search that was started for it) */
    if ((draw && !ui->pushed) || lease_take(ui) < 0 || keys_open(ui) < 0) goto fail;
    ui_log(ui, 'I', "in front");
    ui->st_live = 1;
    ui_state_flush(ui);
    return ui;
fail:
    tg_ui_close(ui);
    return NULL;
}

tg_ui *tg_ui_open_canvas(const char *app) {
    tg_ui *ui = calloc(1, sizeof *ui);
    if (!ui) return NULL;
    snprintf(ui->app, sizeof ui->app, "%s", app ? app : "ui");
    ui->canvas = 1;
    ui->lease_fd = ui->key_fd[0] = ui->key_fd[1] = ui->popup_fd = ui->popup_lock = ui->sound_fd = -1;
#ifndef TG_HOST
    for (int i = 0; i < UI_MOTION_DEVS; i++) ui->motion_fd[i] = -1;
    ui->motion_watch = -1;
#endif
    pthread_mutex_init(&ui->mu, NULL);
    ui->opened_ms = tgc_mono_ms();
    char fonts[TGC_PATH_MAX];
    const char *fe = getenv("TG_UI_FONTS");
    if (fe && *fe) snprintf(fonts, sizeof fonts, "%s", fe);
    else tgc_join(fonts, sizeof fonts, tgc_current_dir(), TG_FILE_UI_FONTS);
    ui->px = calloc((size_t)TG_UI_W * TG_UI_H, 4);
    ui->clip = (ui_box){ 0, 0, TG_UI_W, TG_UI_H };
    if (ui->px && ui_fonts_load(ui, fonts) == 0) return ui;
    tg_ui_close(ui);
    return NULL;
}

tg_ui *tg_ui_open(const char *app) { return open_common(app, 0, POP_X, POP_Y, POP_W, POP_H, NULL, NULL); }
tg_ui *tg_ui_open_popup(const char *app) { return tg_ui_open_popup_drawn(app, NULL, NULL); }
tg_ui *tg_ui_open_popup_drawn(const char *app, tg_ui_draw draw, void *ctx) {
    return open_common(app, 1, POP_X, POP_Y, POP_W, POP_H, draw, ctx);
}
tg_ui *tg_ui_open_overlay(const char *app) { return open_common(app, 3, 0, 0, TG_UI_W, TG_UI_H, NULL, NULL); }

tg_ui *tg_ui_open_popup_at(const char *app, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x > TG_UI_W - w || y > TG_UI_H - h) return NULL;
    return open_common(app, 2, x, y, w, h, NULL, NULL);
}

void tg_ui_hide(tg_ui *ui) {
    if (!ui || !ui->popup) return;
    popup_close(ui);
    /* core.display drops its answer as it removes the card; bounded, should it be gone */
    for (int i = 0; i < 250 && popup_shown(); i++) usleep(2000);
}

void tg_ui_close(tg_ui *ui) {
    if (!ui) return;
    popup_close(ui);             /* before the buttons, which take long: the card is gone meanwhile */
    st_write(ui, 0);
    keys_close(ui);
    if (ui->sound_fd >= 0) close(ui->sound_fd);
    lease_give(ui);              /* the GUI comes back on top first */
    screen_close(ui);
    ui_log(ui, 'I', "closed");
    ui_fonts_free(ui);
    free(ui->px);
    free(ui->nv12);
    free(ui->st_view); free(ui->st_modal); free(ui->st_last); free(ui->st_out);
    free(ui->st_app); free(ui->st_fields); free(ui->st_struct); free(ui->st_last_struct);
#ifdef TG_HOST
    for (int i = 0; i < UI_FRAMES; i++) free(ui->va[i]);
    free(ui->chk_ref);
    free(ui->shadow);
#endif
    free(ui);
}
