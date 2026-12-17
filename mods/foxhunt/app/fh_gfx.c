#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "fh_gfx.h"
#include "tgc.h"
#include "../hud/fh_dirty.h"
#include "tg_foxhunt_contract.h"

typedef struct { const char *path; void *attach, *detach, *reserved; } device;
typedef struct {
    uint8_t enabled, global, pre, pad;
    uint32_t alpha;
    uint8_t alg, order, padding[2];
    uint32_t pos, x, y;
} blend;
typedef struct {
    uint8_t head[32];
    void *memory;
    uint32_t format, reserved;
    uint64_t pts;
    uint32_t w, h, stride, pad[2], rows, size;
    uint8_t gap[92];
    uint32_t planes;
    uint8_t tail[636];
} frame;
_Static_assert(sizeof(frame) == 0x330, "HAL frame size");

typedef struct { int flags, w, h; } plane_state;

typedef int (*cycle)(void *, int8_t, void *, void *);
static struct {
    int (*acquire)(void *, uint8_t, int8_t *);
    int (*release)(void *, int8_t);
    int (*blending)(void *, int8_t, blend *);
    int (*push)(void *, int8_t, frame *);
    int (*watch)(void *, int8_t, cycle, void *);
    int (*sync_mem)(void *, uint32_t);
    int (*mem_alloc)(void *, void **, uint32_t, uint32_t, uint32_t, uint32_t);
    int (*mem_map)(void *, void **);
    void *ion;
    void *display;
    int acquired, failed, w, h;
    uint64_t stalled;
} gfx = { .w = TG_UI_W, .h = TG_UI_H };

typedef struct { frame fb; uint32_t *pixels; atomic_int busy; fh_dirty dirty; } slot;
static slot pool[TG_VIEW_BUFFERS];

static int popped(void *d, int8_t plane, void *fb, void *ctx) {
    (void)d; (void)ctx;
    if (plane == TG_VIEW_GFX1) for (int i = 0; i < TG_VIEW_BUFFERS; i++)
        if (fb == &pool[i].fb) atomic_store(&pool[i].busy, 0);
    return 0;
}

static void planes_parse(FILE *f, plane_state *ps) {
    char line[256];
    int plane = -1, disabled = 0, argb = 0, flags = 0;
    int gfx_w = 0, gfx_h = 0, vid_w = 0, vid_h = 0;
    int w = 0, h = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "VOP 1", 5)) break;
        if (strstr(line, "plane ")) {
            plane = strstr(line, "plane 6 - gfx1:") ? 6 : strstr(line, "plane 5 - gfx0:") ? 5 :
                    strstr(line, "plane 4 - video:") ? 4 : -1;
            disabled = argb = 0;
        }
        const char *res = strstr(line, "res:");
        const int has_res = res && sscanf(res, "res: %dx%d", &w, &h) == 2;
        if (plane == 6) {
            if (strstr(line, "user disabled, actually disabled")) disabled = 1;
            if (disabled && strstr(line, "no input frame")) flags |= FH_GFX_FREE;
        } else if (plane == 5) {
            if (strstr(line, "fmt: argb8888")) argb = 1;
            if (argb && strstr(line, "order: 1, alpha: pixel")) flags |= FH_PROJECTED;
            if (!gfx_w && has_res) { gfx_w = w; gfx_h = h; }
        } else if (plane == 4) {
            if (!vid_w && has_res) { vid_w = w; vid_h = h; }
        }
    }
    ps->flags = flags;
    ps->w = gfx_w ? gfx_w : vid_w ? vid_w : TG_UI_W;
    ps->h = gfx_w ? gfx_h : vid_w ? vid_h : TG_UI_H;
    if (ps->w <= 0 || ps->h <= 0) { ps->w = TG_UI_W; ps->h = TG_UI_H; }
}

__attribute__((unused)) static int planes(FILE *f) {
    plane_state ps = {0};
    planes_parse(f, &ps);
    return ps.flags;
}

static int plane_state_read(plane_state *ps) {
    char path[TGC_PATH_MAX];
    FILE *f = fopen(tgc_path(path, sizeof path, TG_VIEW_PLANES), "re");
    memset(ps, 0, sizeof *ps);
    if (!f) { ps->w = TG_UI_W; ps->h = TG_UI_H; return -1; }
    planes_parse(f, ps);
    fclose(f);
    return 0;
}

int fh_planes(void) {
    plane_state ps;
    if (plane_state_read(&ps)) return 0;
    return ps.flags;
}

static int fail(const char *what, int v) {
    tgc_log('W', "foxhunt", "Real View: GFX1 %s failed (%d)", what, v);
    return -1;
}

static int alloc_buffers(int w, int h) {
    if (!gfx.ion || !gfx.mem_alloc || !gfx.mem_map) return fail("ion handle", -1);
    for (int i = 0; i < TG_VIEW_BUFFERS; i++) {
        slot *s = &pool[i];
        s->fb = (frame){ .format = 20015, .w = (uint32_t)w, .h = (uint32_t)h, .stride = (uint32_t)w * 4,
                        .rows = (uint32_t)h, .size = (uint32_t)((size_t)w * h * 4), .planes = 1 };
        void *pixels = NULL;
        int r = gfx.mem_alloc(gfx.ion, &s->fb.memory, s->fb.size, 128, 0, 0);
        if (r || !s->fb.memory) return fail("buffer allocation", r);
        r = gfx.mem_map(s->fb.memory, &pixels);
        if (r || !pixels) return fail("buffer map", r);
        s->pixels = pixels;
        atomic_store(&s->busy, 0);
        fh_dirty_all(&s->dirty);
    }
    gfx.w = w;
    gfx.h = h;
    return 0;
}

static int init(int hal_loaded, int w, int h) {
    void *lib = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    if (!lib) return fail("libduml_hal", -1);
    int (*initialize)(device *), (*open_dev)(const char *, void *, void **), (*start)(void *, void *);
    int (*open_display)(void *, void **, uint8_t);
    static device devices[] = {{.path = TG_VIEW_ION}, {.path = TG_VIEW_DISPLAY}, {0}};
#define LOAD(fn, name) do { fn = dlsym(lib, "duss_hal_" #name); if (!fn) return fail("symbol " #name, -1); } while (0)
    LOAD(initialize, initialize);
    LOAD(devices[0].attach, attach_ion_mem);
    LOAD(devices[0].detach, detach_ion_mem);
    LOAD(devices[1].attach, attach_disp);
    LOAD(devices[1].detach, detach_disp);
    LOAD(open_dev, device_open);
    LOAD(start, device_start);
    LOAD(gfx.mem_alloc, mem_alloc);
    LOAD(gfx.mem_map, mem_map);
    LOAD(gfx.sync_mem, mem_sync);
    LOAD(gfx.watch, display_register_frame_cycle_callback);
    LOAD(open_display, display_open);
    LOAD(gfx.acquire, display_aquire_plane);
    LOAD(gfx.release, display_release_plane);
    LOAD(gfx.blending, display_plane_blending_set);
    LOAD(gfx.push, display_push_frame);
#undef LOAD
    uint32_t zero = 0;
    /* The display HAL cannot open /dev/ion0 twice in one process: reuse the screen UI's handles. */
    const tg_ui_hal *uh = tg_ui_hal_handles();
    if (uh && uh->ion && uh->disp) {
        gfx.ion = uh->ion;
        gfx.display = uh->disp;
    } else {
        void *ion = NULL, *dev = NULL;
        if (!hal_loaded) {
            int r = initialize(devices);
            if (r) return fail("HAL initialize", r);
        }
        int r = open_dev(TG_VIEW_ION, &zero, &ion);
        if (r || !ion) return fail("ion open", r);
        r = start(ion, &zero);
        if (r) return fail("ion start", r);
        gfx.ion = ion;
        r = open_dev(TG_VIEW_DISPLAY, &zero, &dev);
        if (r || !dev) return fail("display open", r);
        r = open_display(dev, &gfx.display, 0);
        if (r || !gfx.display) return fail("display handle", r);
    }
    return alloc_buffers(w, h);
}

int fh_gfx_close(void) {
    if (!gfx.acquired) return 0;
    gfx.acquired = 0;
    if (gfx.release(gfx.display, TG_VIEW_GFX1)) { gfx.failed = 1; return -1; }
    return 0;
}

static int claim(int flags) {
    int8_t plane = TG_VIEW_GFX1;
    if (flags != (FH_GFX_FREE | FH_PROJECTED) || gfx.failed || gfx.acquired ||
        gfx.acquire(gfx.display, TG_VIEW_GFX1, &plane)) return -1;
    if (plane != TG_VIEW_GFX1) {
        gfx.release(gfx.display, plane);
        return -1;
    }
    gfx.acquired = 1;
    blend b = { .enabled = 1, .alpha = 255, .order = TG_VIEW_ORDER };
    if (gfx.blending(gfx.display, plane, &b) || gfx.watch(gfx.display, plane, popped, NULL)) {
        fh_gfx_close();
        return -1;
    }
    gfx.stalled = 0;
    for (int i = 0; i < TG_VIEW_BUFFERS; i++) fh_dirty_all(&pool[i].dirty);
    return 0;
}

int fh_gfx_open(int hal_loaded) {
    if (gfx.failed) return -1;
    plane_state ps;
    plane_state_read(&ps);
    if (!gfx.display && init(hal_loaded, ps.w, ps.h)) { gfx.failed = 1; return -1; }
    if (ps.w != gfx.w || ps.h != gfx.h) {
        if (alloc_buffers(ps.w, ps.h)) { gfx.failed = 1; return -1; }
    }
    if (claim(ps.flags)) return fail("plane claim", ps.flags);
    return 0;
}

/* bilinear on premultiplied ARGB: the HUD's transparent background stays transparent at 1280x720 */
static inline uint32_t sample4(uint32_t p00, uint32_t p10, uint32_t p01, uint32_t p11,
                               unsigned w00, unsigned w10, unsigned w01, unsigned w11) {
    static uint32_t inv[256];
    if (!inv[1]) for (unsigned i = 1; i < 256; i++) inv[i] = (uint32_t)(((1ULL << 32) + i - 1) / i);
    const unsigned a00 = p00 >> 24, a10 = p10 >> 24, a01 = p01 >> 24, a11 = p11 >> 24;
    const uint64_t a = (uint64_t)a00 * w00 + (uint64_t)a10 * w10 + (uint64_t)a01 * w01 + (uint64_t)a11 * w11;
    const uint64_t ra = (uint64_t)((p00 >> 16) & 255) * a00 * w00 + (uint64_t)((p10 >> 16) & 255) * a10 * w10 +
                        (uint64_t)((p01 >> 16) & 255) * a01 * w01 + (uint64_t)((p11 >> 16) & 255) * a11 * w11;
    const uint64_t ga = (uint64_t)((p00 >> 8) & 255) * a00 * w00 + (uint64_t)((p10 >> 8) & 255) * a10 * w10 +
                        (uint64_t)((p01 >> 8) & 255) * a01 * w01 + (uint64_t)((p11 >> 8) & 255) * a11 * w11;
    const uint64_t ba = (uint64_t)(p00 & 255) * a00 * w00 + (uint64_t)(p10 & 255) * a10 * w10 +
                        (uint64_t)(p01 & 255) * a01 * w01 + (uint64_t)(p11 & 255) * a11 * w11;
    const unsigned out_a = (unsigned)(a >> 16);
    if (!out_a) return 0;
    const uint64_t k = inv[out_a];
    const unsigned r = (unsigned)((((ra >> 16) & 0xffffffffULL) * k) >> 32);
    const unsigned g = (unsigned)((((ga >> 16) & 0xffffffffULL) * k) >> 32);
    const unsigned b = (unsigned)((((ba >> 16) & 0xffffffffULL) * k) >> 32);
    return out_a << 24 | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
}

static void fill_scaled(slot *s, const uint32_t *src, const tg_ui_box *boxes, int n) {
    const int dw = gfx.w, dh = gfx.h;
    for (int bi = 0; bi < n; bi++) {
        const tg_ui_box *q = &boxes[bi];
        int x0 = (int)((long)q->x * dw / TG_UI_W), x1 = (int)((((long)q->x + q->w) * dw + TG_UI_W - 1) / TG_UI_W);
        int y0 = (int)((long)q->y * dh / TG_UI_H), y1 = (int)((((long)q->y + q->h) * dh + TG_UI_H - 1) / TG_UI_H);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > dw) x1 = dw;
        if (y1 > dh) y1 = dh;
        for (int dy = y0; dy < y1; dy++) {
            long vf = ((((long)dy * 2 + 1) * TG_UI_H) << 8) / (2 * dh) - 128;
            if (vf < 0) vf = 0;
            if (vf > (TG_UI_H - 1) * 256L) vf = (TG_UI_H - 1) * 256L;
            const int sy0 = (int)(vf >> 8), fy = (int)(vf & 255);
            const int sy1 = sy0 + 1 < TG_UI_H ? sy0 + 1 : sy0;
            const uint32_t *r0 = src + (size_t)sy0 * TG_UI_W, *r1 = src + (size_t)sy1 * TG_UI_W;
            uint32_t *out = s->pixels + (size_t)dy * dw;
            for (int dx = x0; dx < x1; dx++) {
                long uf = ((((long)dx * 2 + 1) * TG_UI_W) << 8) / (2 * dw) - 128;
                if (uf < 0) uf = 0;
                if (uf > (TG_UI_W - 1) * 256L) uf = (TG_UI_W - 1) * 256L;
                const int sx0 = (int)(uf >> 8), fx = (int)(uf & 255);
                const int sx1 = sx0 + 1 < TG_UI_W ? sx0 + 1 : sx0;
                const unsigned wx0 = 256 - (unsigned)fx, wy0 = 256 - (unsigned)fy;
                out[dx] = sample4(r0[sx0], r0[sx1], r1[sx0], r1[sx1],
                                  wx0 * wy0, (unsigned)fx * wy0, wx0 * (unsigned)fy, (unsigned)fx * (unsigned)fy);
            }
        }
    }
}

static void fill(slot *s, const uint32_t *src) {
    tg_ui_box b[64];
    int n = fh_dirty_boxes(&s->dirty, b, sizeof b / sizeof b[0]);
    if (gfx.w == TG_UI_W && gfx.h == TG_UI_H) {
        if (n < 0) memcpy(s->pixels, src, TG_UI_W * TG_UI_H * 4);
        for (int i = 0; i < n; i++) {
            for (int y = b[i].y; y < b[i].y + b[i].h; y++) {
                int offset = y * TG_UI_W + b[i].x;
                memcpy(s->pixels + offset, src + offset, b[i].w * 4);
            }
        }
    } else if (n < 0) {
        const tg_ui_box all = { 0, 0, TG_UI_W, TG_UI_H };
        fill_scaled(s, src, &all, 1);
    } else fill_scaled(s, src, b, n);
    fh_dirty_clear(&s->dirty);
}

int fh_gfx_present(const uint32_t *pixels, const tg_ui_box *boxes, int n, uint64_t now_ms) {
    if (!gfx.acquired) return -1;
    fh_dirty changes = {0};
    if (n < 0) fh_dirty_all(&changes);
    for (int i = 0; i < n; i++) fh_dirty_add(&changes, boxes[i].x, boxes[i].y, boxes[i].w, boxes[i].h);
    for (int i = 0; i < TG_VIEW_BUFFERS; i++) fh_dirty_merge(&pool[i].dirty, &changes);
    for (int i = 0; i < TG_VIEW_BUFFERS; i++) {
        slot *s = &pool[i];
        if (atomic_load(&s->busy)) continue;
        fill(s, pixels);
        if (gfx.sync_mem(s->fb.memory, 1)) return -1;
        atomic_store(&s->busy, 1);
        if (gfx.push(gfx.display, TG_VIEW_GFX1, &s->fb)) return -1;
        gfx.stalled = 0;
        return 1;
    }
    if (!gfx.stalled) gfx.stalled = now_ms;
    return now_ms - gfx.stalled >= TG_VIEW_STALL_MS ? -1 : 0;
}
