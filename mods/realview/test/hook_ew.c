/* Stand-in libew_gls.so for the E0c gate host test: the exported VST enable condition,
 * away proximity (real_perm 0), forced setters and an observer value read through the
 * preempted getter. VARIANT 1 omits OnSetIsVSTSwitchPermitted, 3 has a proximity push that
 * never changes the permission, 4 has no proximity push symbol and 5 has an update that
 * returns early after an attached push.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <dlfcn.h>

#ifndef VARIANT
#define VARIANT 0
#endif

static int stored, real_perm, observed = -1, updates, pushes = -1, push_last = -1;
static int inited;
static void *condition_self;
int DuVSTEnableCondition_updateVSTEnable(void *);

__attribute__((visibility("default"))) void DuVSTEnableCondition__Init(void *self) {
    condition_self = self;
    inited++;
}
__attribute__((visibility("default"))) int fake_inited(void) { return inited; }
__attribute__((visibility("default"))) int fake_pushes(void) { return pushes; }
__attribute__((visibility("default"))) int fake_push_last(void) { return push_last; }

#if VARIANT != 4
__attribute__((visibility("default"))) void gls_sysmode_push_proximity(int away) {
    if (pushes < 0) pushes = 0;
    pushes++;
    push_last = away;
#if VARIANT != 3
    real_perm = away ? 0 : 1;
    int (*update)(void *) = (int (*)(void *))dlsym(RTLD_DEFAULT, "DuVSTEnableCondition_updateVSTEnable");
    if (condition_self && update) update(condition_self);
#endif
}
#endif

__attribute__((visibility("hidden"), noinline)) int ew_local_get(void *self) {
    (void)self;
    return stored;
}
__attribute__((visibility("default"), alias("ew_local_get"))) int DuVSTEnableCondition_OnGetIsVSTSwitchPermitted(void *self);
/* libew_gls reaches its getter through a relative pointer in writable data, which a preload cannot
 * interpose; this table reproduces that. */
__attribute__((visibility("default"))) int (*fake_binding_get)(void *) = ew_local_get;
#if VARIANT == 2
__attribute__((visibility("default"))) int (*fake_binding_dup)(void *) = ew_local_get;
#endif
__attribute__((visibility("default"))) int fake_binding_value(void *self) { return fake_binding_get(self); }
#if VARIANT != 1
__attribute__((visibility("default"))) void DuVSTEnableCondition_OnSetIsVSTSwitchPermitted(void *self, int v) {
    (void)self;
    stored = v;
}
#endif
__attribute__((visibility("default"))) int DuVSTEnableCondition_updateVSTEnable(void *self) {
    updates++;
#if VARIANT == 5
    if (real_perm) return 0;
#endif
    if (stored != real_perm) {
        stored = real_perm;
        observed = fake_binding_get(self);
    }
    return 0;
}
__attribute__((visibility("default"))) int fake_observed(void) { return observed; }
__attribute__((visibility("default"))) int fake_stored(void) { return stored; }
__attribute__((visibility("default"))) int fake_updates(void) { return updates; }
