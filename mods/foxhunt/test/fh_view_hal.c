#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int owner;
static int (*recycle)(void *, int8_t, void *, void *);
static void *memory[3];
static int allocated;
static unsigned hal_w = 1920, hal_h = 1080;

static void size(void) {
    const char *w = getenv("FH_HAL_W"), *h = getenv("FH_HAL_H");
    if (w && h) { hal_w = (unsigned)atoi(w); hal_h = (unsigned)atoi(h); }
    assert(hal_w > 0 && hal_h > 0);
}
int duss_hal_initialize(void *d) { size(); (void)d; return 0; }
void duss_hal_attach_ion_mem(void) {}
void duss_hal_detach_ion_mem(void) {}
void duss_hal_attach_disp(void) {}
void duss_hal_detach_disp(void) {}
int duss_hal_device_open(const char *path, void *cfg, void **out) {
    assert(path && cfg);
    *out = &owner;
    return 0;
}
int duss_hal_device_start(void *d, void *cfg) { assert(d && cfg); return 0; }
int duss_hal_display_open(void *d, void **out, uint8_t id) { assert(d && !id); *out = d; return 0; }
int duss_hal_mem_alloc(void *d, void **m, uint32_t size_bytes, uint32_t align, uint32_t a, uint32_t b) {
    size();
    assert(d && size_bytes == hal_w * hal_h * 4 && align == 128 && !a && !b && allocated < 3);
    *m = memory[allocated++] = malloc(size_bytes);
    return *m ? 0 : -1;
}
int duss_hal_mem_map(void *m, void **p) { *p = m; return 0; }
int duss_hal_mem_sync(void *m, uint32_t dir) {
    size();
    uint32_t *px = m;
    assert(dir == 1 && !px[0]);
    int ink = 0;
    for (unsigned i = 0; i < hal_w * hal_h; i += 16) ink += !!px[i];
    assert(ink > 0 && ink < (int)(hal_w * hal_h / 32));
    return 0;
}
int duss_hal_display_aquire_plane(void *d, uint8_t mode, int8_t *plane) {
    assert(d && mode == 6 && *plane == 6 && !owner);
    owner = 1;
    return 0;
}
int duss_hal_display_plane_blending_set(void *d, int8_t plane, void *b) { assert(d && owner && plane == 6 && b); return 0; }
int duss_hal_display_register_frame_cycle_callback(void *d, int8_t plane, int (*cb)(void *, int8_t, void *, void *), void *arg) {
    assert(d && plane == 6 && owner && !arg);
    recycle = cb;
    return 0;
}
int duss_hal_display_push_frame(void *d, int8_t plane, void *fb) {
    size();
    const uint32_t *f = fb;
    assert(owner && plane == 6 && recycle);
    assert(f[14] == hal_w && f[15] == hal_h && f[16] == hal_w * 4);
    fprintf(stderr, "GFX push %ux%u\n", hal_w, hal_h);
    return recycle(d, plane, fb, NULL);
}
int duss_hal_display_release_plane(void *d, int8_t plane) {
    assert(d && owner && plane == 6);
    owner = 0;
    fprintf(stderr, "GFX release\n");
    return 0;
}
