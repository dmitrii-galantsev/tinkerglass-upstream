/* Host driver for the overlay cards: the real display.c, its worker thread, and this process as the UI thread and
 * as the cards' writers, with the UI toolkit faked. stdin, one command per line; each answer ends with "--":
 *   lock N | unlock N     the slot's writer takes or drops its lock
 *   card N X ARGB         publish a 4 x 2 card of one colour at X,10 (the same place: only what changed)
 *   dot N X ARGB          change pixel 1,1 of the card at X
 *   busy 0|1              the UI's menu
 *   run                   the UI thread for 150 ms
 *   stack                 the root's views, bottom first: "X:colour-of-pixel-1,1"
 *   damage                what was invalidated since the last one: "X1,Y1,X2,Y2"
 *   shown                 the service's overlay_shown
 *   cards                 "held" while a core says it shows the slots, else "free"
 * SPDX-License-Identifier: AGPL-3.0-or-later */
/* display.c declares ioctl as bionic does: glibc's declaration first, then the mod's own under another name */
#define _GNU_SOURCE
#include <sys/ioctl.h>
#define ioctl display_ioctl
int display_ioctl(int fd, int request, ...);
#include "../display.c"

typedef struct view { XRect at; uint32_t *px; int w; struct view *kid[16]; int n; unsigned char res[80]; } view;
static view root;
static char damage[1024], rundir[200];
static const tg_display_api *api;

static void *create_bmp(int fmt, XPoint sz, XPoint delay, int frames) {
    (void)fmt; (void)delay; (void)frames;
    view *b = calloc(1, sizeof *b);
    b->w = sz.x;
    b->px = calloc((size_t)sz.x * sz.y, 4);
    return b;
}
static struct { unsigned char *px; int pitch_x, pitch_y; } locked;
static void *lock_bmp(void *bmp, int frame, XRect a, int rd, int wr) {
    (void)frame; (void)rd; (void)wr;
    view *b = bmp;
    locked.px = (unsigned char *)(b->px + (size_t)a.y1 * b->w + a.x1);
    locked.pitch_x = 4;
    locked.pitch_y = b->w * 4;
    return &locked;
}
static void unlock_bmp(void *lock) { (void)lock; }
static void *new_obj(void *vmt, int dummy) { (void)vmt; (void)dummy; return calloc(1, sizeof(view)); }
static void set_bounds(void *v, XRect r) { ((view *)v)->at = r; }
/* res_wrap keeps the raw bitmap at byte 40 of the resource */
static void set_bitmap(void *v, void *res) { ((view *)v)->kid[15] = *(view **)((unsigned char *)res + 40); }
static void add(void *g, void *v, int order) { view *p = g; (void)order; p->kid[p->n++] = v; }
static void take(void *g, void *v) {
    view *p = g;
    for (int i = 0; i < p->n; i++)
        if (p->kid[i] == v) { memmove(p->kid + i, p->kid + i + 1, (size_t)(p->n - i - 1) * sizeof p->kid[0]); p->n--; return; }
}
static void invalidate(void *g, XRect r) {
    (void)g;
    snprintf(damage + strlen(damage), sizeof damage - strlen(damage), "%d,%d,%d,%d ", r.x1, r.y1, r.x2, r.y2);
}
static void set_enabled(void *v, int on) { (void)v; (void)on; }
__attribute__((visibility("default"))) void CoreGroup__RestackTop(void *g, void *v) { take(g, v); add(g, v, 0); }

static void host_log(char level, const char *component, const char *fmt, ...) { (void)level; (void)component; (void)fmt; }
static int host_path(int kind, const char *mod, char *out, int n) {
    (void)mod;
    if (kind != TG_PATH_KIND_RUN) return -1;
    return snprintf(out, (size_t)n, "%s/display", rundir) < n ? 0 : -1;    /* core.display's run folder */
}
static int host_cfg(const char *mod, const char *key, char *out, int n) { (void)mod; (void)key; (void)out; (void)n; return -1; }
static int host_cfg_many(const char *mod, int count, const char *const *keys, char *const *out, int n) {
    (void)mod; (void)count; (void)keys; (void)out; (void)n;
    return -1;
}
static int host_register(const char *name, int version, const void *table) { (void)name; (void)version; api = table; return 0; }

static void ui_run(int ms) {
    for (long end = mono_ms() + ms; mono_ms() < end; usleep(2000)) EwProcessSignals();
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    snprintf(rundir, sizeof rundir, "%s", argv[1]);
    E.create_bmp = create_bmp; E.lock_bmp = lock_bmp; E.unlock_bmp = unlock_bmp; E.new_obj = new_obj;
    E.set_bounds = set_bounds; E.set_bitmap = set_bitmap; E.add = add; E.remove = take;
    E.invalidate = invalidate; E.set_enabled = set_enabled;
    g_ew_ok = 1;
    const tg_host host = { .log = host_log, .path = host_path, .cfg_get = host_cfg, .cfg_get_many = host_cfg_many,
                           .service_register = host_register };
    if (tg_mod_init(&host) != 0) return 1;
    CoreRoot__DoesNeedUpdate(&root);

    static const char *const LOCKS[] = { TG_FILE_OVERLAY_LOCK, TG_FILE_OVERLAY_1_LOCK, TG_FILE_OVERLAY_2_LOCK };
    static const char *const FRAMES[] = { TG_FILE_OVERLAY, TG_FILE_OVERLAY_1, TG_FILE_OVERLAY_2 };
    int lock[3] = { -1, -1, -1 };
    tg_popup_hdr *map[3] = { 0 };
    uint32_t card[3][8];
    char line[128], path[300];
    while (fgets(line, sizeof line, stdin)) {
        char cmd[16] = "";
        int n = 0, x = 0;
        unsigned argb = 0;
        sscanf(line, "%15s %d %d %x", cmd, &n, &x, &argb);
        if (!strcmp(cmd, "lock")) {
            snprintf(path, sizeof path, "%s/%s", rundir, LOCKS[n]);
            lock[n] = open(path, O_RDWR | O_CREAT, 0644);
            while (flock(lock[n], LOCK_EX | LOCK_NB) < 0) usleep(1000);   /* the worker's look holds it shared */
        } else if (!strcmp(cmd, "unlock")) {
            close(lock[n]);
        } else if (!strcmp(cmd, "card")) {
            for (int i = 0; i < 8; i++) card[n][i] = argb;
            if (!map[n] || map[n]->x != x) {
                const size_t len = sizeof(tg_popup_hdr) + 8 * 4;
                snprintf(path, sizeof path, "%s/%s", rundir, FRAMES[n]);
                unlink(path);
                int fd = open(path, O_RDWR | O_CREAT, 0644);
                if (ftruncate(fd, (off_t)len) < 0) return 1;
                map[n] = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                close(fd);
                *map[n] = (tg_popup_hdr){ .magic = TG_POPUP_MAGIC, .x = x, .y = 10, .w = 4, .h = 2 };
            }
            tg_popup_write_card(map[n], card[n], 4, 1);
        } else if (!strcmp(cmd, "dot")) {
            card[n][5] = argb;
            tg_popup_write_card(map[n], card[n], 4, 1);
        } else if (!strcmp(cmd, "busy")) {
            __atomic_store_n(&g_ui_busy, n, __ATOMIC_RELAXED);
        } else if (!strcmp(cmd, "run")) {
            ui_run(150);
        } else if (!strcmp(cmd, "stack")) {
            for (int i = 0; i < root.n; i++) {
                const view *g = root.kid[i], *image = g->kid[0], *bmp = image->kid[15];
                printf("%d:%08x ", g->at.x1, bmp->px[5]);
            }
            puts("");
        } else if (!strcmp(cmd, "damage")) {
            puts(damage);
            damage[0] = 0;
        } else if (!strcmp(cmd, "shown")) {
            printf("%d\n", api->overlay_shown());
        } else if (!strcmp(cmd, "cards")) {
            snprintf(path, sizeof path, "%s/%s", rundir, TG_FILE_OVERLAY_CARDS);
            int fd = open(path, O_RDONLY);
            puts(fd >= 0 && flock(fd, LOCK_SH | LOCK_NB) < 0 ? "held" : "free");
            if (fd >= 0) close(fd);
        }
        puts("--");
        fflush(stdout);
    }
    return 0;
}
