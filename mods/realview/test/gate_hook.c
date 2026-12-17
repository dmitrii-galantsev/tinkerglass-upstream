/* Preload library for the E0c gate host test: the exported hooks and arm/restore helpers of
 * mods/realview/realview.c, resolving the real symbols with RTLD_NEXT.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>

#include "../gate.h"
#include "tg_realview_contract.h"

static ew_gate rv_gate;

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

__attribute__((visibility("default")))
int gate_hook_arm(char *why, size_t len) {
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
    if (gate_arm_slots(&rv_gate, (void *)&DuVSTEnableCondition_OnGetIsVSTSwitchPermitted, 1, why, len)) return -1;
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

__attribute__((visibility("default"))) int gate_hook_slots(void) { return rv_gate.nslots ? rv_gate.nslots : rv_gate.seen_repl; }
__attribute__((visibility("default"))) void gate_hook_restore(void) { gate_restore(&rv_gate); }
