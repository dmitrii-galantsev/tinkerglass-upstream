#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <stdarg.h>
#include "../realview.c"
#define TG_HOST
#include "../pattern.c"

static int busy, releases, pushes, calls, returned;
static int allow(void) { return ++calls <= 2; }
static int acquire(void *d, uint8_t mode, int8_t *p) {
    assert(d && mode == 6 && *p == 6);
    *p = returned;
    return busy;
}
static int release(void *d, int8_t p) { assert(d && p == returned); releases++; return 0; }
static int blending(void *d, int8_t p, blend *b) {
    assert(d && p == 6 && b->enabled && !b->global && b->order == 2);
    return 0;
}
static int push(void *d, int8_t p, frame *fb) { assert(d && p == 6 && fb); pushes++; return 0; }
static int watch(void *d, int8_t p, cycle cb, void *ctx) {
    assert(d && p == 6 && cb == popped && !ctx);
    return 0;
}
static int synced(void *m, uint32_t dir) { assert(m && dir == 1); return 0; }
static int one_frame(void) { return pushes == 1; }

static void pattern(void) {
    FILE *f = tmpfile();
    assert(f);
    fputs("plane 6 - gfx1:\nuser enabled, actually enabled\nno input frame\n", f);
    rewind(f);
    assert(!idle(f));
    fputs("plane 6 - gfx1:\nuser disabled, actually disabled\nno input frame\n", f);
    rewind(f);
    assert(idle(f));
    fclose(f);
    static uint32_t pixels[TG_SCREEN_H][TG_SCREEN_W];
    draw(&pixels[0][0]);
    assert(pixels[64][64] == 0xff00ffff && pixels[TG_SCREEN_H-65][64] == 0x80ffff00);
    assert(!pixels[TG_SCREEN_H/2][TG_SCREEN_W/2]);
    output o = {acquire, release, blending, push, watch, synced};
    frame fb = {0};
    busy = 1;
    assert(show(&o, &o, &fb, allow, NULL) == -1 && !releases && !pushes);
    busy = calls = 0;
    returned = 5;
    assert(show(&o, &o, &fb, allow, NULL) == -1 && releases == 1 && !pushes);
    calls = 0;
    returned = 6;
    assert(!show(&o, &o, &fb, allow, NULL) && pushes == 1 && releases == 2);

    tg_popup_hdr *popup = calloc(1, sizeof *popup + sizeof pixels);
    assert(popup);
    *popup = (tg_popup_hdr){ .magic = TG_POPUP_MAGIC, .seq = 1, .w = TG_SCREEN_W, .h = TG_SCREEN_H };
    uint32_t last = 0;
    assert(!copy_hud(popup, &pixels[0][0], &last));
    popup->seq = 2;
    memset(tg_popup_pixels(popup), 255, sizeof pixels);
    assert(copy_hud(popup, &pixels[0][0], &last) < 0);
    for (int i = 1; i < TG_SCREEN_W * TG_SCREEN_H; i++) tg_popup_pixels(popup)[i] = 0xff03060bu;
    pool[0].pixels = pixels;
    pool[0].fb.memory = pixels;
    assert(!show(&o, &o, &fb, one_frame, popup) && pushes == 2 && releases == 3);
    assert(pool[0].busy && pixels[0][0] == 0xffffffff && !pixels[0][1]);
    popped(NULL, 6, &pool[0].fb, NULL);
    assert(!pool[0].busy);
    free(popup);
}

static int media, size, centers, sends;
static int virtual_permission, starts;
static int arm_calls, restore_calls, arm_fails, restore_fails;
static char arm_why[64];
static void set_permission(void *m, int value) { assert(m == &media); virtual_permission = value; }
static void toggle(void *m) { assert(m == &media); starts++; }
static int fake_arm(rv_hook *h, char *why, size_t len) {
    arm_calls++;
    if (arm_fails) {
        snprintf(why, len, "%s", arm_why);
        return -1;
    }
    h->patched = 1;
    return 0;
}
static int fake_restore(rv_hook *h) {
    restore_calls++;
    if (restore_fails) return -1;
    h->patched = 0;
    return 0;
}


static void offhead_test(void) {
    offhead b = { .manager = &media, .permission = set_permission, .toggle = toggle,
                  .arm_hook = fake_arm, .restore_hook = fake_restore, .need_hook = 1 };
    assert(!offhead_step(&b, 0, 0, 1, 1));
    assert(offhead_step(&b, 1, 0, 0, 2) < 0 && !virtual_permission && !starts && !arm_calls);
    assert(!strcmp(b.reason, "aircraft guard, radio or view not safe"));
    assert(!offhead_step(&b, 1, 0, 1, 3) && !starts && !arm_calls);
    assert(!offhead_step(&b, 0, 0, 1, 4));
    assert(offhead_step(&b, 1, 1, 1, 5) < 0 && !starts && !strcmp(b.reason, "Real View is not off"));
    assert(!offhead_step(&b, 0, 0, 1, 6));
    assert(offhead_step(&b, 1, 0, 1, 7) == 1 && starts == 1 && virtual_permission && arm_calls == 1 && b.hook.patched);
    assert(!offhead_step(&b, 1, 0, 1, 8) && starts == 1 && arm_calls == 1);
    assert(offhead_step(&b, 1, 1, 1, 9) == 2 && !virtual_permission && restore_calls == 1 && !b.hook.patched);
    assert(!offhead_step(&b, 1, 0, 1, 10) && starts == 1 && arm_calls == 1);
    assert(!offhead_step(&b, 0, 0, 1, 11));
    assert(offhead_step(&b, 1, 0, 1, 12) == 1 && virtual_permission && arm_calls == 2 && b.hook.patched);
    assert(offhead_step(&b, 1, 0, 1, 12 + TG_RV_PERMIT_MS) == 2 && !virtual_permission && restore_calls == 2 && !b.hook.patched);
    assert(!offhead_step(&b, 0, 0, 1, 5000));
    assert(offhead_step(&b, 1, 0, 1, 5001) == 1 && arm_calls == 3);
    assert(offhead_step(&b, 0, 0, 0, 5002) == 2 && !virtual_permission && restore_calls == 3 && !b.hook.patched);
    b.permission = NULL;
    assert(offhead_step(&b, 1, 0, 1, 5003) == 1 && !virtual_permission && starts == 4 && arm_calls == 4);
    assert(offhead_step(&b, 0, 0, 1, 5004) == 2 && restore_calls == 4 && !b.hook.patched);

    offhead m = { .manager = &media, .permission = set_permission, .toggle = toggle,
                  .arm_hook = fake_arm, .restore_hook = fake_restore, .need_hook = 1 };
    arm_fails = 1;
    snprintf(arm_why, sizeof arm_why, "%s", "ProximityManager::getAway import slot missing");
    virtual_permission = 1;
    starts = 0;
    arm_calls = restore_calls = 0;
    assert(offhead_step(&m, 1, 0, 1, 100) < 0 && virtual_permission == 1 && !starts && !m.hook.patched);
    assert(arm_calls == 1 && !strcmp(m.reason, "ProximityManager::getAway import slot missing"));
    assert(!offhead_step(&m, 1, 0, 1, 101) && arm_calls == 1 && !starts);
    assert(!offhead_step(&m, 0, 0, 1, 150));
    virtual_permission = 0;
    arm_fails = 0;
    assert(offhead_step(&m, 1, 0, 1, 200) == 1 && virtual_permission && starts == 1 && m.hook.patched);
    restore_fails = 1;
    assert(offhead_step(&m, 1, 1, 1, 201) < 0 && !virtual_permission && m.hook.patched);
    assert(!strcmp(m.reason, "proximity hook restore failed"));
    restore_fails = 0;
    assert(offhead_step(&m, 1, 1, 1, 202) == 2 && restore_calls == 2 && !m.hook.patched);
    m.arm_hook = NULL;
    assert(offhead_step(&m, 0, 0, 1, 203) == 0);
    assert(offhead_step(&m, 1, 0, 1, 204) < 0 && !strcmp(m.reason, "proximity hook unavailable"));

    /* type 0: direct stock request, no libapp_util proximity hook */
    offhead d = { .manager = &media, .toggle = toggle, .arm_hook = fake_arm, .restore_hook = fake_restore };
    virtual_permission = 0;
    starts = 0;
    arm_calls = restore_calls = 0;
    assert(offhead_step(&d, 0, 0, 1, 300) == 0);
    assert(offhead_step(&d, 1, 0, 1, 301) == 1 && starts == 1 && arm_calls == 0);
    assert(offhead_step(&d, 1, 1, 1, 302) == 2 && starts == 1 && restore_calls == 0);
}
static void *lv(void) { return &centers; }
static void center(void *self) { assert(self == lv()); centers++; }
static void scale(void *self, int value) { assert(self == &media); size = value; sends++; }
static void *camera_manager(void) { return &media; }
static int back;
static int read_back(void) { return back; }

static void dewarp(void) {
    const int expected[] = {0, 2, 1, 2, 1, 0};
    for (int ew = 0; ew <= 5; ew++) assert(rv_dewarp_raw(ew) == expected[ew]);
    assert(!sends);
    camera c = { .get = camera_manager, .set = scale, .read = read_back };
    assert(!dewarp_step(&c, 1, 0) && !dewarp_step(&c, 3, 1));
    assert(!dewarp_step(&c, 1, 1) && !sends);
    back = 2;
    assert(dewarp_step(&c, 2, 1) == -3 && !sends);
    back = 0;
    assert(dewarp_step(&c, 2, 1) == -2 && !sends);
    back = 1;
    assert(dewarp_step(&c, 2, 1) == 2 && size == 2 && c.original == 1 && sends == 1);
    assert(!dewarp_step(&c, 2, 2) && sends == 1);
    c.get = NULL;
    back = 0;
    assert(dewarp_step(&c, 0, 0) < 0 && c.applied == 2);
    c.get = camera_manager;
    assert(dewarp_step(&c, 0, 2) == 1 && size == 1 && sends == 2 && !c.applied);
    assert(!dewarp_step(&c, 0, 0) && !c.applied);
    sends = 0;
}

static int vst_sets, vst_set_type, vst_set_source, vst_state, vst_type, vst_echo;
static int fake_vst_set(void *self, int type, int source) {
    assert(self == &media);
    vst_sets++;
    vst_set_type = type;
    vst_set_source = source;
    if (vst_echo) vst_type = type;
    return 0;
}
static int fake_vst_type(void *self) { assert(self == &media); return vst_type; }
static int fake_vst_state(void *self) { assert(self == &media); return vst_state; }

static void settype(void) {
    type_set t = { .vst = &media, .state = fake_vst_state, .type = fake_vst_type, .set_type = fake_vst_set };
    char why[64] = {0};
    int last = -1, readback = -1;
    vst_echo = 1;
    assert(!settype_step(&t, -1, &last, &readback, why, sizeof why) && last == -1 && !vst_sets);
    assert(settype_step(&t, 1, &last, &readback, why, sizeof why) == 1);
    assert(vst_sets == 1 && vst_set_type == 1 && vst_set_source == TG_RV_SET_TYPE_SOURCE && readback == 1 && last == 1);
    assert(!settype_step(&t, 1, &last, &readback, why, sizeof why) && vst_sets == 1);
    assert(settype_step(&t, 0, &last, &readback, why, sizeof why) == 1);
    assert(vst_sets == 2 && vst_set_type == 0 && readback == 0 && last == 0);
    assert(!settype_step(&t, 0, &last, &readback, why, sizeof why) && vst_sets == 2);
    assert(settype_step(&t, 1, &last, &readback, why, sizeof why) == 1 && vst_sets == 3);
    vst_echo = 0;
    vst_type = 0;
    assert(settype_step(&t, 0, &last, &readback, why, sizeof why) == 1 && vst_sets == 4 && readback == 0);
    vst_echo = 1;
    assert(!settype_step(&t, -1, &last, &readback, why, sizeof why) && last == -1);
    assert(settype_step(&t, 1, &last, &readback, why, sizeof why) == 1 && vst_sets == 5 && last == 1);

    vst_state = 1;
    last = -1;
    assert(settype_step(&t, 0, &last, &readback, why, sizeof why) == -2);
    assert(vst_sets == 5 && last == 0 && strstr(why, "not off"));
    assert(!settype_step(&t, 0, &last, &readback, why, sizeof why));
    vst_state = 0;

    type_set missing = t;
    missing.set_type = NULL;
    last = -1;
    assert(settype_step(&missing, 1, &last, &readback, why, sizeof why) == -1 && strstr(why, "symbols") && vst_sets == 5);
    missing = t;
    missing.type = NULL;
    last = -1;
    assert(settype_step(&missing, 1, &last, &readback, why, sizeof why) == -1 && vst_sets == 5);
    missing = t;
    missing.vst = NULL;
    last = -1;
    assert(settype_step(&missing, 1, &last, &readback, why, sizeof why) == -1 && vst_sets == 5);
}

static ew_gate *tg_gate;
static int g_stored, g_real, g_observed, g_updates;
static int fake_ew_update(void *self) {
    assert(self == &media);
    g_updates++;
    if (g_real != g_stored) {
        g_stored = g_real;
        g_observed = gate_get(tg_gate, self);
    }
    return 0;
}
static int fake_ew_get(void *self) { assert(self == &media); return g_real; }
static int g_set_calls;
static void fake_ew_set(void *self, int v) { assert(self == &media); g_stored = v; g_set_calls++; }
static int g_push_calls, g_push_last, g_push_works;
static void fake_ew_push_perm(int away) {
    g_push_calls++;
    g_push_last = away;
    if (g_push_works) { g_real = away ? 0 : 1; g_stored = g_real; }
}
static void fake_ew_push_stuck(int away) {
    g_push_calls++;
    g_push_last = away;
}

static void gate_test(void) {
    ew_gate g = { .real_update = fake_ew_update, .real_get = fake_ew_get, .real_set = fake_ew_set };
    char why[64];
    tg_gate = &g;
    assert(gate_begin(&g, why, sizeof why) < 0 && !strcmp(why, "condition: EW VST condition not seen yet") && !g.armed);
    assert(!g.self);
    g_real = g_stored = 0;
    g_updates = 0;
    assert(!gate_get(&g, &media) && g.self == &media && !g.served && !g.armed);
    assert(!gate_begin(&g, why, sizeof why) && g.armed && g_updates == 2 && g_observed == 1 && g_stored == 0 && g.served == 1);
    const int served = g.served, sets = g_set_calls;
    assert(gate_get(&g, &media) == 1 && g.served == served + 1);
    assert(gate_update(&g, &media) == 0 && g_observed == 1 && g_stored == 0 && g_set_calls == sets);
    const int served2 = g.served;
    gate_restore(&g);
    assert(!g.armed && g_observed == 0 && g_stored == 0);
    assert(gate_get(&g, &media) == 0 && g.served == served2);
    g_real = 1;
    assert(!gate_begin(&g, why, sizeof why) && g.armed && g_observed == 1);
    gate_restore(&g);
    assert(!g.armed && g_observed == 1 && g_stored == 1 && gate_get(&g, &media) == 1);
    ew_gate m = { .real_update = fake_ew_update, .real_get = fake_ew_get };
    assert(gate_begin(&m, why, sizeof why) < 0 && !strcmp(why, "symbols: EW VST condition symbols missing"));
    g.self = NULL;
    gate_see(&g, &media);
    assert(g.self == &media);
    e0c_latch l = {0};
    assert(!e0c_latch_arm(&l, 0, 0) && !l.seen);
    assert(e0c_latch_arm(&l, 1, 0) && l.seen);
    assert(!e0c_latch_arm(&l, 1, 0));
    assert(!e0c_latch_arm(&l, 1, 1));
    assert(!e0c_latch_arm(&l, 0, 0) && !l.seen);
    assert(e0c_latch_arm(&l, 1, 0));
    assert(!e0c_latch_arm(&l, 1, 0));
    assert(!gate_restore_due(1, 0, 0, 0, 10, 20));
    assert(!gate_restore_due(1, 1, 0, 0, 11, 20));      /* holds while the view it enabled is ON */
    assert(!gate_restore_due(1, 1, 0, 1, 12, 20));
    assert(gate_restore_due(1, 0, 0, 1, 13, 20));       /* restored once the view is closed again */
    assert(!gate_restore_due(1, 0, 0, 0, 14, 20));      /* never saw ON: waits for the timeout */
    assert(!gate_restore_due(1, 1, 1, 1, 15, 20));      /* armed while ON: holds to close it */
    assert(gate_restore_due(1, 0, 1, 1, 16, 20));
    assert(gate_restore_due(1, 1, 0, 1, 25, 20));       /* bounded timeout */
    assert(gate_restore_due(0, 0, 0, 0, 12, 20));
    g_real = g_stored = 0;
    g_push_calls = 0;
    g_push_last = -1;
    g_push_works = 1;
    ew_gate p = { .real_update = fake_ew_update, .real_get = fake_ew_get, .real_set = fake_ew_set, .ew_push = fake_ew_push_perm };
    tg_gate = &p;
    p.self = &media;
    assert(!gate_arm_proximity(&p, 3, 1, why, sizeof why));
    assert(g_push_calls == 1 && g_push_last == 0 && g_real == 1 && gate_wait_get(&p, 1, 1, 1));
    p.armed = 1;
    gate_restore(&p);
    assert(!p.armed && g_push_calls == 2 && g_push_last == 1 && g_real == 0 && g_stored == 0);
    g_push_works = 0;
    ew_gate q = { .real_update = fake_ew_update, .real_get = fake_ew_get, .real_set = fake_ew_set, .ew_push = fake_ew_push_stuck };
    tg_gate = &q;
    q.self = &media;
    g_real = g_stored = 0;
    g_push_calls = 0;
    assert(gate_arm_proximity(&q, 2, 1, why, sizeof why) < 0);
    assert(!strcmp(why, "proximity: EW permission stayed 0 after attached push"));
    assert(g_push_calls == 2 && g_push_last == 1);
    ew_gate r = { .real_update = fake_ew_update, .real_get = fake_ew_get, .real_set = fake_ew_set };
    r.self = &media;
    assert(gate_arm_proximity(&r, 1, 1, why, sizeof why) < 0);
    assert(!strcmp(why, "symbols: EW proximity push symbol missing"));
}

static char rv_last_level, rv_last_log[160];
static void rv_log(char level, const char *component, const char *fmt, ...) {
    (void)component;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(rv_last_log, sizeof rv_last_log, fmt, ap);
    va_end(ap);
    rv_last_level = level;
}
static const tg_host rv_host_stub = { .mod_id = "realview", .log = rv_log };
static int rv_pushes, rv_get_calls, rv_get_latency;
static int rv_get(void *self) { assert(self == &media); rv_get_calls++; return rv_get_calls <= rv_get_latency; }
static void rv_set(void *self, int v) { assert(self == &media); (void)v; }
static int rv_update(void *self) { assert(self == &media); return 0; }
static void rv_push(int away) { assert(away == 1); rv_pushes++; }

static void restore_test(void) {
    rv_gate = (ew_gate){ .real_update = rv_update, .real_get = rv_get, .real_set = rv_set, .ew_push = rv_push,
                         .armed = 1, .self = &media, .served = 3 };
    rv_host = &rv_host_stub;
    rv_last_level = 0;
    rv_last_log[0] = 0;
    rv_pushes = rv_get_calls = 0;
    rv_get_latency = 18;
    rv_gate_restore();
    assert(!rv_gate.armed && rv_pushes == 1 && rv_get_calls == 20);
    assert(rv_last_level == TG_INFO && strstr(rv_last_log, "EW proximity restored (permission 0)"));
    rv_host = NULL;
    rv_gate = (ew_gate){0};
}

static int latch_calls, latch_req, latch_src;
__attribute__((visibility("default"))) void *latch_get(void) __asm__("_ZN10VstManager11getInstanceEv");
void *latch_get(void) { return &media; }
__attribute__((visibility("default"))) int latch_state(void *self) __asm__("_ZNK10VstManager11getVstStateEv");
int latch_state(void *self) { assert(self == &media); return vst_state; }
__attribute__((visibility("default"))) int latch_type(void *self) __asm__("_ZNK10VstManager10getVstTypeEv");
int latch_type(void *self) { assert(self == &media); return vst_type; }
__attribute__((visibility("default"))) int latch_set(void *self, int t, int src)
    __asm__("_ZN10VstManager15setVstTypeAsyncE19LIVEVIEW_VST_TYPE_t24VST_TYPE_SWITCH_SOURCE_E");
int latch_set(void *self, int t, int src) {
    assert(self == &media);
    latch_calls++;
    latch_req = t;
    latch_src = src;
    return 0;
}
static int latch_polls;
static int latch_cfg(const char *mod, int count, const char *const *keys, char *const *out, int outlen) {
    (void)mod; (void)keys;
    if (latch_polls++) return -1;
    static const char *vals[] = {"0", "0", "0", "0", "0", "0", "0", "0", "1", "0", "1", "1"};
    if (count != 12) return -1;
    for (int i = 0; i < count; i++) snprintf(out[i], (size_t)outlen, "%s", vals[i]);
    return 0;
}
static void *latch_worker(void *arg) { return worker(arg); }

/* A saved config with e0c=1 keeps the worker's start latch closed; set_type must still run and
 * send one request with source 0. */
static void settype_latch_test(void) {
    const tg_host host = { .mod_id = "realview", .log = rv_log, .cfg_get_many = latch_cfg };
    vst_state = 0;
    vst_type = 0;
    latch_calls = latch_req = latch_src = latch_polls = 0;
    rv_last_log[0] = 0;
    rv_last_level = 0;
    pthread_t th;
    assert(!pthread_create(&th, NULL, latch_worker, (void *)&host));
    for (int i = 0; i < 60 && !latch_calls; i++) usleep(20000);
    usleep(300000);
    assert(latch_calls == 1 && latch_req == 1 && latch_src == TG_RV_SET_TYPE_SOURCE);
    assert(latch_polls >= 2);
    assert(strstr(rv_last_log, "DJI Real View type set to 1 (read back 0)"));
}

int main(void) {
    offhead_test();
    settype();
    dewarp();
    gate_test();
    restore_test();
    pattern();
    void *manager = &media;
    screen s = { .media = &manager, .scale = scale, .virtual_lv = lv, .center = center };
    assert(!scale_step(&s, 0, 120));
    assert(!scale_step(&s, 210, 120));
    assert(!scale_step(&s, 200, 0));
    assert(!scale_step(&s, 20, 120));
    assert(!sends);
    assert(scale_step(&s, 200, 120) == 200 && centers == 1 && size == 200);
    assert(!scale_step(&s, 200, 120) && sends == 1);
    assert(scale_step(&s, 170, 150) == 170 && centers == 2);
    manager = NULL;
    assert(scale_step(&s, 0, 0) < 0 && s.applied);
    manager = &media;
    assert(scale_step(&s, 0, 0) == 120 && size == 120 && !s.applied && centers == 2);
    s.center = NULL;
    assert(scale_step(&s, 200, 120) < 0 && sends == 3);
    s.center = center;
    assert(scale_step(&s, 150, 120) == 150 && centers == 3);
    assert(scale_step(&s, 0, 0) == 120 && !s.applied);

    char buf[256];
    int n = tg_status_self(buf, sizeof buf);
    strcpy(buf + n, "short=Pick\n");
    assert(!tg_status_store("status", buf) && !hunting("status"));
    strcpy(buf + n, "short=Hunt\n");
    assert(!tg_status_store("status", buf) && hunting("status"));
    assert(!tg_status_store("status", "pid=2\nstart=1\nshort=Hunt\n") && !hunting("status"));

    FILE *f = tmpfile();
    assert(f);
    fputs("plane 5 - gfx0:\nframe: fmt: argb8888\norder: 2, alpha: pixel\n", f);
    rewind(f);
    assert(!projected(f));
    fputs("plane 5 - gfx0:\nframe: fmt: argb8888\norder: 1, alpha: pixel\n", f);
    rewind(f);
    assert(projected(f));
    fclose(f);
    settype_latch_test();
    return 0;
}
