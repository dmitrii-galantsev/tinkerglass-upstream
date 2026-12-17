#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/vfs.h>
#include <time.h>
#include "tg.h"
#include "tg_status.h"
#include "tg_realview_contract.h"
#include "gate.h"
#include "readback.h"

#include "offhead.h"

TG_MOD("realview");

typedef struct {
    void **media;
    void (*scale)(void *, int);
    void *(*virtual_lv)(void);
    void (*center)(void *);
    int applied, original;
} screen;

typedef struct {
    void *(*get)(void);
    void (*set)(void *, int);
    int (*read)(void);
    int applied, original;
} camera;

static ew_gate rv_gate;
static const tg_host *rv_host;

__attribute__((visibility("default")))
int DuVSTEnableCondition_OnGetIsVSTSwitchPermitted(void *self) {
    if (!rv_gate.real_get) *(void **)&rv_gate.real_get = dlsym(RTLD_NEXT, TG_RV_EW_GET);
    return gate_get(&rv_gate, self);
}

__attribute__((visibility("default")))
int DuVSTEnableCondition_updateVSTEnable(void *self) {
    if (!rv_gate.real_update) *(void **)&rv_gate.real_update = dlsym(RTLD_NEXT, TG_RV_EW_UPDATE);
    return gate_update(&rv_gate, self);
}

__attribute__((visibility("default")))
void DuVSTEnableCondition__Init(void *self) {
    gate_see(&rv_gate, self);
    if (!rv_gate.real_init) *(void **)&rv_gate.real_init = dlsym(RTLD_NEXT, TG_RV_EW_INIT);
    if (rv_gate.real_init) rv_gate.real_init(self);
}

static int rv_gate_arm(char *why, size_t len) {
    if (why && len) why[0] = 0;
    if (!rv_gate.real_update) *(void **)&rv_gate.real_update = dlsym(RTLD_NEXT, TG_RV_EW_UPDATE);
    if (!rv_gate.real_get) *(void **)&rv_gate.real_get = dlsym(RTLD_NEXT, TG_RV_EW_GET);
    if (!rv_gate.real_set) *(void **)&rv_gate.real_set = dlsym(RTLD_NEXT, TG_RV_EW_SET);
    if (!rv_gate.real_init) *(void **)&rv_gate.real_init = dlsym(RTLD_NEXT, TG_RV_EW_INIT);
    if (!rv_gate.ew_push) *(void **)&rv_gate.ew_push = dlsym(RTLD_DEFAULT, TG_RV_EW_PUSH);
    if (!rv_gate.real_update || !rv_gate.real_get || !rv_gate.real_set || !rv_gate.real_init)
        return ew_gate_why(why, len, "symbols: EW VST condition symbols missing");
    if (!rv_gate.ew_push) return ew_gate_why(why, len, "symbols: EW proximity push symbol missing");
    if (dlsym(RTLD_DEFAULT, TG_RV_EW_GET) != (void *)&DuVSTEnableCondition_OnGetIsVSTSwitchPermitted)
        return ew_gate_why(why, len, "binding: EW VST condition getter not interposed");
    if (dlsym(RTLD_DEFAULT, TG_RV_EW_UPDATE) != (void *)&DuVSTEnableCondition_updateVSTEnable)
        return ew_gate_why(why, len, "binding: EW VST condition update not interposed");
    if (dlsym(RTLD_DEFAULT, TG_RV_EW_INIT) != (void *)&DuVSTEnableCondition__Init)
        return ew_gate_why(why, len, "binding: EW VST condition init not interposed");
    if (gate_arm_slots(&rv_gate, (void *)&DuVSTEnableCondition_OnGetIsVSTSwitchPermitted, TG_RV_GETTER_SLOTS, why, len)) return -1;
    if (gate_begin(&rv_gate, why, len)) {
        gate_unpatch_slots(&rv_gate);
        return -1;
    }
    if (gate_arm_proximity(&rv_gate, TG_RV_PUSH_MS / TG_RV_PUSH_STEP_MS, TG_RV_PUSH_STEP_MS, why, len)) {
        gate_restore(&rv_gate);
        return -1;
    }
    return 0;
}

static void rv_gate_restore(void) {
    if (!__atomic_load_n(&rv_gate.armed, __ATOMIC_ACQUIRE)) return;
    const int served = __atomic_load_n(&rv_gate.served, __ATOMIC_RELAXED);
    gate_restore(&rv_gate);
    const int restored = gate_wait_get(&rv_gate, 0, TG_RV_RESTORE_MS / TG_RV_PUSH_STEP_MS, TG_RV_PUSH_STEP_MS);
    const int seen = rv_gate.real_get && rv_gate.self ? rv_gate.real_get(rv_gate.self) : -1;
    if (rv_host && restored) TG_LOG(rv_host, TG_INFO, "type 0 gate restored after %d permission reads, EW proximity restored (permission %d)", served, seen);
    if (rv_host && !restored) TG_LOG(rv_host, TG_WARN, "type 0 gate restored after %d permission reads; EW proximity restore unconfirmed (permission %d after %d ms)", served, seen, TG_RV_RESTORE_MS);
}

static int dewarp_step(camera *c, int requested, int saved) {
    if ((saved != 1 && saved != 2) || (requested != 1 && requested != 2)) requested = 0;
    if (!c->applied && requested == saved) return 0;
    if (c->applied == requested) return 0;
    if (!c->applied && requested) {
        const int now = c->read ? c->read() : 0;
        if (!now) return -2;
        if (now != saved) return -3;
        c->original = now;
    }
    void *manager = c->get ? c->get() : NULL;
    if (!manager || !c->set) return -1;
    int value = requested ? requested : c->original;
    c->set(manager, value);
    c->applied = requested;
    return value;
}

typedef struct {
    void *vst;
    int (*state)(void *);
    int (*type)(void *);
    int (*set_type)(void *, int, int);
} type_set;

/* 1 requested and read back, -1 refused, -2 skipped while Real View is not off, 0 nothing. */
static int settype_step(type_set *t, int requested, int *last, int *readback, char *why, size_t len) {
    if (requested != 0 && requested != 1) {
        *last = requested;
        return 0;
    }
    if (requested == *last) return 0;
    *last = requested;
    if (!t->vst || !t->state || !t->type || !t->set_type) {
        snprintf(why, len, "VstManager type symbols missing");
        return -1;
    }
    const int state = t->state(t->vst);
    if (state != 0) {
        snprintf(why, len, "Real View is not off (state %d)", state);
        return -2;
    }
    const int rc = t->set_type(t->vst, requested, TG_RV_SET_TYPE_SOURCE);
    if (rc) {
        snprintf(why, len, "type request returned %d", rc);
        return -1;
    }
    *readback = t->type(t->vst);
    return 1;
}

static int scale_step(screen *s, int requested, int saved) {
    if (requested < TG_RV_MENU_MIN || requested > TG_RV_SCALE_MAX || requested % TG_RV_STEP ||
        saved < TG_RV_MENU_MIN || saved > TG_RV_MENU_MAX || saved % TG_RV_STEP) requested = 0;
    if (s->applied == requested) return 0;
    void *media = s->media ? *s->media : NULL;
    if (!media || !s->scale) return -1;
    if (!requested) {
        s->scale(media, s->original);
        s->applied = 0;
        return s->original;
    }
    void *lv = s->virtual_lv ? s->virtual_lv() : NULL;
    if (!lv || !s->center) return -1;
    if (!s->applied) s->original = saved;
    s->scale(media, requested);
    s->center(lv);
    s->applied = requested;
    return requested;
}

static int hunting(const char *path) {
    tg_status status;
    struct stat last = {0};
    return tg_status_load(path, &last, &status) == 1 && status.pid > 1 && status.start &&
           !strcmp(status.shortv, "Hunt") && tg_status_writer_alive(&status);
}

static int projected(FILE *f) {
    char line[256];
    int gfx = 0, frame = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "VOP 1", 5)) break;
        if (strstr(line, "plane ")) gfx = strstr(line, "plane 5 - gfx0:") != NULL;
        if (gfx && strstr(line, "fmt: argb8888")) frame = 1;
        if (gfx && frame && strstr(line, "order: 1, alpha: pixel")) return 1;
    }
    return 0;
}

static int virtual_view(void) {
    FILE *f = fopen(TG_RV_PLANES, "re");
    if (!f) return 0;
    int yes = projected(f);
    fclose(f);
    return yes;
}

static int permit(int fd, int enabled, const char *path) {
    if (!enabled) {
        if (fd >= 0) close(fd);
        return -1;
    }
    if (fd >= 0) return fd;
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    if (fd >= 0 && fcntl(fd, F_SETLK, &l)) { close(fd); return -1; }
    return fd;
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void *worker(void *arg) {
    const tg_host *h = arg;
    screen s = {0};
    camera c = {0};
    offhead b = {0};
    int failed = 0, fd = -1, hud = -1, camera_failed = 0, armed = 0;
    int last_read = -1, last_src = -1, e0c_from = -1, e0c_opened = 0, set_last = -1;
    uint64_t e0c_until = 0;
    e0c_latch e0c_l = {0};
    const char *keys[] = {"scale", "saved_scale", "automatic", "pattern", "mirror", "dewarp", "saved_dewarp", "worn", "view_type", "read_dewarp", "e0c", "set_type"};
    enum { count = sizeof keys / sizeof keys[0] };
    for (;;) {
        /* while E0c is armed, sample the VST state at the push step so a short view open is
         * seen (and a close restores the gate promptly, not only at the timeout). */
        const int sleep_ms = __atomic_load_n(&rv_gate.armed, __ATOMIC_ACQUIRE) ? TG_RV_PUSH_STEP_MS : TG_RV_POLL_MS;
        usleep(sleep_ms * 1000);
        char values[count][16] = {0};
        char *out[count];
        for (int i = 0; i < count; i++) out[i] = values[i];
        int ok = !h->cfg_get_many(NULL, count, keys, out, sizeof values[0]);
        int target = ok ? atoi(values[0]) : 0;
        int pattern = ok && atoi(values[3]);
        int mirror = ok && atoi(values[4]);
        int dewarp = ok ? atoi(values[5]) : 0;
        int worn = ok && atoi(values[7]);
        int e0c = ok && atoi(values[10]);
        int set_type = ok && values[11][0] ? atoi(values[11]) : -1;
        const int e0c_arm = ok ? e0c_latch_arm(&e0c_l, e0c, __atomic_load_n(&rv_gate.armed, __ATOMIC_ACQUIRE)) : 0;
        if (ok && (atoi(values[9]) || c.applied || dewarp)) {
            int src = 0;
            const int current = rv_dewarp_read_source(&src);
            if (current != last_read || src != last_src) {
                if (current) TG_LOG(h, TG_INFO, "DJI goggles dewarp readback=%d (%s)", current, src == 1 ? "dji_glasses" : "EW");
                else TG_LOG(h, TG_WARN, "DJI goggles dewarp readback unavailable");
                last_read = current;
                last_src = src;
            }
        } else last_read = last_src = -1;
        if (ok && !target && !pattern && !mirror && !dewarp && !worn && !e0c) armed = 1;
        void *(*get)(void) = dlsym(RTLD_DEFAULT, "_ZN10VstManager11getInstanceEv");
        int (*state)(void *) = dlsym(RTLD_DEFAULT, "_ZNK10VstManager11getVstStateEv");
        void *v = get ? get() : NULL;
        int on = v && state ? state(v) : -1;
        /* set_type is a bench repair for a type left by an earlier run: it must run even when the
         * start latch (all switches seen off once) is still closed by a saved e0c=1. */
        if (set_type != set_last && (set_type == 0 || set_type == 1)) {
            type_set t = { .vst = v, .state = state,
                .type = dlsym(RTLD_DEFAULT, TG_RV_VST_TYPE_GET),
                .set_type = dlsym(RTLD_DEFAULT, TG_RV_VST_TYPE_SET) };
            int readback = -1;
            char why[96] = {0};
            int r = settype_step(&t, set_type, &set_last, &readback, why, sizeof why);
            if (r == 1) TG_LOG(h, TG_INFO, "DJI Real View type set to %d (read back %d)", set_type, readback);
            else if (r == -2) TG_LOG(h, TG_WARN, "DJI Real View type %d skipped: %s", set_type, why);
            else if (r == -1) TG_LOG(h, TG_WARN, "DJI Real View type %d refused: %s", set_type, why);
        } else if (set_type != 0 && set_type != 1) set_last = set_type;
        if (!armed || (!target && !s.applied && !pattern && fd < 0 && !mirror && hud < 0 && !dewarp && !c.applied && !worn && !b.used && !e0c && !__atomic_load_n(&rv_gate.armed, __ATOMIC_ACQUIRE))) continue;
        if ((mirror || atoi(values[2])) && !hunting(TG_PATH_RUN "/" TG_RV_HUNT_STATUS)) {
            mirror = 0;
            if (atoi(values[2])) target = pattern = dewarp = 0;
        }
        if (e0c_arm) {
            char why[96] = {0};
            if (rv_gate_arm(why, sizeof why)) TG_LOG(h, TG_WARN, "type 0 gate refused: %s", why);
            else {
                e0c_from = on;
                e0c_opened = on == 1;
                e0c_until = mono_ms() + TG_RV_GATE_MS;
                const int slots = rv_gate.nslots ? rv_gate.nslots : rv_gate.seen_repl;
                const void *slot = rv_gate.nslots ? (void *)rv_gate.slots[0].slot : rv_gate.repl_slot;
                TG_LOG(h, TG_INFO, "type 0 gate armed: symbols and binding ok, condition captured, %d getter slot(s) at %p in segment %p (%s), EW proximity attached, VST state %d, timeout %d ms",
                       slots, slot, (void *)rv_gate.seg0, rv_gate.nslots ? "patched" : "already the preload",
                       on, TG_RV_GATE_MS);
            }
        }
        if (__atomic_load_n(&rv_gate.armed, __ATOMIC_ACQUIRE)) {
            if (on == 1) e0c_opened = 1;
            if (gate_restore_due(e0c, on, e0c_from, e0c_opened, mono_ms(), e0c_until)) rv_gate_restore();
        }
        if (on == 1 || on == 0) {
            const int type = ok ? atoi(values[8]) : 0;
            offhead_poll(&b, h, worn, type, v, on);
        }
        if (on != 1) target = pattern = mirror = dewarp = 0;
        else if ((target || pattern) && !virtual_view()) target = pattern = 0;
        fd = permit(fd, pattern, TG_PATH_RUN "/" TG_RV_PERMIT);
        hud = permit(hud, mirror, TG_PATH_RUN "/" TG_RV_MIRROR);
        if (target && !s.applied) {
            s.media = dlsym(RTLD_DEFAULT, "_ZN19MediaServiceManager9mInstanceE");
            s.scale = dlsym(RTLD_DEFAULT, "_ZN19MediaServiceManager22setVirtualLvPercentageEi");
            if (!s.scale) s.scale = dlsym(RTLD_DEFAULT, "_ZN19MediaServiceManager22setVirtualLvPercentageEj");
            if (!s.scale) s.scale = dlsym(RTLD_DEFAULT, "_ZN19MediaServiceManager22setVirtualLvPercentageEh");
            s.virtual_lv = dlsym(RTLD_DEFAULT, "_ZN16VirtualLvManager11getInstanceEv");
            s.center = dlsym(RTLD_DEFAULT, "_ZN16VirtualLvManager17recenterVirtualLvEv");
        }
        int sent = scale_step(&s, target, atoi(values[1]));
        if (sent > 0) TG_LOG(h, TG_INFO, "requested virtual screen %d%% (%s)", sent, s.applied ? "recenter" : "restore");
        if (sent < 0 && !failed) TG_LOG(h, TG_WARN, "virtual screen manager or symbol unavailable");
        failed = sent < 0;
        if (dewarp && !c.applied) {
            c.get = dlsym(RTLD_DEFAULT, "_ZN13CameraManager11getInstanceEv");
            c.set = dlsym(RTLD_DEFAULT, "_ZN13CameraManager22setGogglesDewarpStatusEi");
            if (!c.set) c.set = dlsym(RTLD_DEFAULT, "_ZN13CameraManager22setGogglesDewarpStatusEj");
            if (!c.set) c.set = dlsym(RTLD_DEFAULT, "_ZN13CameraManager22setGogglesDewarpStatusEh");
            c.read = rv_dewarp_read;
        }
        int value = dewarp_step(&c, dewarp, atoi(values[6]));
        if (value > 0) TG_LOG(h, TG_INFO, "requested goggles dewarp %d (%s)", value, c.applied ? "trial" : "restore");
        if (value == -2 && camera_failed != -2) TG_LOG(h, TG_WARN, "goggles dewarp refused: no verified readback");
        if (value == -3 && camera_failed != -3) TG_LOG(h, TG_WARN, "goggles dewarp refused: readback does not match saved %d", atoi(values[6]));
        if (value == -1 && camera_failed != -1) TG_LOG(h, TG_WARN, "goggles dewarp manager or symbol unavailable");
        camera_failed = value < 0 ? value : 0;
    }
    return NULL;
}

__attribute__((visibility("default")))
int tg_mod_init(const tg_host *host) {
    rv_host = host;
    struct statfs fs;
    if (statfs(TG_PATH_VENDOR_ROOT, &fs) || fs.f_type != 0x01021994) {
        TG_LOG(host, TG_WARN, "Real View bench requires a RAM install");
        return 0;
    }
    atexit(rv_hook_restore_live);
    atexit(rv_gate_restore);
    pthread_t th;
    if (pthread_create(&th, NULL, worker, (void *)host)) return -1;
    pthread_detach(th);
    return 0;
}
