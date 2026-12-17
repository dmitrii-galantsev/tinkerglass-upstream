#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/vfs.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "tg_popup.h"
#include "tg_contract.h"
#include "tg_realview_contract.h"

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

typedef int (*cycle)(void *, int8_t, void *, void *);
typedef struct {
    int (*acquire)(void *, uint8_t, int8_t *);
    int (*release)(void *, int8_t);
    int (*blending)(void *, int8_t, blend *);
    int (*push)(void *, int8_t, frame *);
    int (*watch)(void *, int8_t, cycle, void *);
    int (*sync_mem)(void *, uint32_t);
} output;

typedef struct { frame fb; void *pixels; int busy; } slot;
static slot pool[TG_RV_MIRROR_BUFFERS];

static int popped(void *d, int8_t plane, void *fb, void *ctx) {
    (void)d; (void)ctx;
    if (plane == TG_RV_GFX1) for (int i = 0; i < TG_RV_MIRROR_BUFFERS; i++)
        if (fb == &pool[i].fb) __atomic_store_n(&pool[i].busy, 0, __ATOMIC_RELEASE);
    return 0;
}

static int copy_hud(const tg_popup_hdr *h, uint32_t *dst, uint32_t *last) {
    if (h->magic != TG_POPUP_MAGIC || h->x || h->y || h->w != TG_SCREEN_W || h->h != TG_SCREEN_H) return -1;
    uint32_t seq = tg_popup_begin(h);
    if (!seq || seq == *last) return 0;
    const uint32_t *src = (const uint32_t *)(h + 1);
    int clear = 0;
    for (int i = 0; i < TG_SCREEN_W * TG_SCREEN_H; i++) {
        uint32_t p = src[i];
        dst[i] = p == 0xff03060bu ? 0 : p;
        clear += !dst[i];
    }
    if (!tg_popup_end(h, seq)) return 0;
    if (clear < TG_SCREEN_W * TG_SCREEN_H / 2) return -1;
    *last = seq;
    return 1;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static int mirror_hud(const output *o, void *display, int (*allowed)(void), const tg_popup_hdr *popup) {
    if (o->watch(display, TG_RV_GFX1, popped, NULL)) return -1;
    int64_t start = now_ms(), last_push = start;
    uint32_t last = 0;
    while (allowed() && now_ms() - start < TG_RV_PATTERN_MS) {
        if (now_ms() - last_push >= TG_RV_STALL_MS) return -1;
        for (int i = 0; i < TG_RV_MIRROR_BUFFERS; i++) {
            slot *s = &pool[i];
            if (__atomic_load_n(&s->busy, __ATOMIC_ACQUIRE)) continue;
            int ready = copy_hud(popup, s->pixels, &last);
            if (ready < 0) return -1;
            if (!ready) break;
            if (o->sync_mem(s->fb.memory, 1) || !allowed()) return -1;
            __atomic_store_n(&s->busy, 1, __ATOMIC_RELEASE);
            if (o->push(display, TG_RV_GFX1, &s->fb)) return -1;
            last_push = now_ms();
            break;
        }
        usleep(TG_RV_MIRROR_MS * 1000);
    }
    return last ? 0 : -1;
}

static int idle(FILE *f) {
    char line[256];
    int gfx = 0, disabled = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "VOP 1", 5)) break;
        if (strstr(line, "plane ")) gfx = strstr(line, "plane 6 - gfx1:") != NULL;
        if (gfx && strstr(line, "user disabled, actually disabled")) disabled = 1;
        if (gfx && disabled && strstr(line, "no input frame")) return 1;
    }
    return 0;
}

static int show(const output *o, void *display, frame *fb, int (*allowed)(void), const tg_popup_hdr *popup) {
    int8_t plane = TG_RV_GFX1;
    if (!allowed() || o->acquire(display, 6, &plane)) return -1;
    blend b = { .enabled = 1, .alpha = 255, .order = TG_RV_ORDER };
    int rc = -1;
    if (plane == TG_RV_GFX1 && allowed() && !o->blending(display, plane, &b)) {
        if (popup) rc = mirror_hud(o, display, allowed, popup);
        else if (!o->push(display, plane, fb)) {
            rc = 0;
            for (int ms = 0; ms < TG_RV_PATTERN_MS && allowed(); ms += TG_RV_POLL_MS)
                usleep(TG_RV_POLL_MS * 1000);
        }
    }
    if (o->release(display, plane)) return -2;
    return rc;
}

static void draw(uint32_t *pixels) {
    for (int y = 0; y < TG_SCREEN_H; y++) {
        for (int x = 0; x < TG_SCREEN_W; x++) {
            int dx = x < TG_SCREEN_W / 2 ? x : TG_SCREEN_W - 1 - x;
            int dy = y < TG_SCREEN_H / 2 ? y : TG_SCREEN_H - 1 - y;
            int corner = dx < 160 && dy < 160 && ((dx >= 64 && dx < 74 && dy >= 64) ||
                                                  (dy >= 64 && dy < 74 && dx >= 64));
            pixels[y * TG_SCREEN_W + x] = corner ? (y < TG_SCREEN_H / 2 ? 0xff00ffff : 0x80ffff00) : 0;
        }
    }
}

#ifndef TG_HOST
static volatile sig_atomic_t stop;
static int fd;
static void finish(int sig) { (void)sig; stop = 1; }
static int allowed(void) {
    struct flock l = { .l_type = F_RDLCK, .l_whence = SEEK_SET };
    return !stop && !fcntl(fd, F_GETLK, &l) && l.l_type == F_WRLCK;
}

int main(int argc, char **argv) {
    int mirror = argc == 2 && !strcmp(argv[1], "--mirror");
    if (argc != 1 && !mirror) return 1;
    struct statfs fs;
    fd = open(mirror ? TG_PATH_RUN "/" TG_RV_MIRROR : TG_PATH_RUN "/" TG_RV_PERMIT, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (statfs(TG_PATH_VENDOR_ROOT, &fs) || fs.f_type != 0x01021994 || !allowed()) {
        fprintf(stderr, "No RAM Real View pattern permit\n");
        return 1;
    }
    FILE *f = fopen(TG_RV_PLANES, "re");
    if (!f || !idle(f)) { fprintf(stderr, "GFX1 unavailable\n"); return 1; }
    fclose(f);
    const tg_popup_hdr *popup = NULL;
    if (mirror) {
        int p = open(TG_PATH_RUN "/" TG_FILE_POPUP, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        struct stat st;
        if (p < 0 || fstat(p, &st) || !S_ISREG(st.st_mode) ||
            st.st_size != sizeof *popup + TG_SCREEN_W * TG_SCREEN_H * 4) return 1;
        popup = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, p, 0);
        if (popup == MAP_FAILED) return 1;
    }
    signal(SIGINT, finish);
    signal(SIGTERM, finish);
    signal(SIGHUP, finish);
    void *lib = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    if (!lib) return 2;
    int (*initialize)(device *), (*open_dev)(const char *, void *, void **), (*start)(void *, void *);
    int (*alloc)(void *, void **, uint32_t, uint32_t, uint32_t, uint32_t);
    int (*map)(void *, void **), (*open_display)(void *, void **, uint8_t);
    static device devices[] = {{.path = TG_RV_ION}, {.path = TG_RV_DISPLAY}, {0}};
    output o;
#define LOAD(fn, name) do { fn = dlsym(lib, "duss_hal_" #name); if (!fn) return 2; } while (0)
    LOAD(initialize, initialize);
    LOAD(devices[0].attach, attach_ion_mem);
    LOAD(devices[0].detach, detach_ion_mem);
    LOAD(devices[1].attach, attach_disp);
    LOAD(devices[1].detach, detach_disp);
    LOAD(open_dev, device_open);
    LOAD(start, device_start);
    LOAD(alloc, mem_alloc);
    LOAD(map, mem_map);
    LOAD(o.sync_mem, mem_sync);
    LOAD(o.watch, display_register_frame_cycle_callback);
    LOAD(open_display, display_open);
    LOAD(o.acquire, display_aquire_plane);
    LOAD(o.release, display_release_plane);
    LOAD(o.blending, display_plane_blending_set);
    LOAD(o.push, display_push_frame);
#undef LOAD
    static frame fb = { .format = 20015, .w = TG_SCREEN_W, .h = TG_SCREEN_H, .stride = TG_SCREEN_W * 4,
                        .rows = TG_SCREEN_H, .size = TG_SCREEN_W * TG_SCREEN_H * 4, .planes = 1 };
    void *ion = NULL, *dev = NULL, *display = NULL;
    uint32_t zero = 0;
    if (initialize(devices) || open_dev(TG_RV_ION, &zero, &ion) || start(ion, &zero)) return 3;
    for (int i = 0; i < (mirror ? TG_RV_MIRROR_BUFFERS : 1); i++) {
        slot *s = &pool[i];
        s->fb = fb;
        if (alloc(ion, &s->fb.memory, fb.size, 128, 0, 0) || map(s->fb.memory, &s->pixels) || !s->pixels) return 3;
    }
    if (!mirror) {
        draw(pool[0].pixels);
        if (o.sync_mem(pool[0].fb.memory, 1)) return 4;
    }
    if (open_dev(TG_RV_DISPLAY, &zero, &dev) || open_display(dev, &display, 0)) return 4;
    int rc = show(&o, display, &pool[0].fb, allowed, popup);
    fprintf(stderr, "GFX1 pattern: %s\n", rc == -2 ? "release failed" : rc ? "refused" : "released");
    return rc ? 5 : 0;
}
#endif
