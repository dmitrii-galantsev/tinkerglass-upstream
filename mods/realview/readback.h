/*
 * Read DJI's goggles dewarp option. Two sources, both resolved by exported symbol:
 * dji_glasses' camera_get_dewarp_status, then EW's DeviceCameraDewarp auto object through
 * EwGetAutoObject and DeviceCameraDewarp_OnGetStatus. Value 1 is off, 2 is on; EW status
 * 1..4 maps to the goggles bit as the round-3 RE found. No source means no baseline.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef RV_READBACK_H
#define RV_READBACK_H

#include <dlfcn.h>
#include "tg_realview_contract.h"

static int rv_dewarp_raw(int status) {
    switch (status) {
    case 1: case 3: return 2;
    case 2: case 4: return 1;
    default: return 0;
    }
}

static int rv_ew_dewarp_status(void) {
    void *(*auto_obj)(void *, void *) = NULL;
    int (*get)(void *) = NULL;
    *(void **)&auto_obj = dlsym(RTLD_DEFAULT, TG_RV_AUTO_OBJECT);
    void *dev = dlsym(RTLD_DEFAULT, TG_RV_DEWARP_DEV);
    void *vmt = dlsym(RTLD_DEFAULT, TG_RV_DEWARP_VMT);
    *(void **)&get = dlsym(RTLD_DEFAULT, TG_RV_DEWARP_GET);
    if (!auto_obj || !dev || !vmt || !get) return 0;
    void *obj = auto_obj(dev, vmt);
    return obj ? get(obj) : 0;
}

/* source: 1 dji_glasses wrapper, 2 EW camera device, 0 unavailable. */
static int rv_dewarp_read_source(int *source) {
    int (*legacy)(void) = NULL;
    *(void **)&legacy = dlsym(RTLD_DEFAULT, TG_RV_DEWARP_LEGACY);
    int raw = legacy ? rv_dewarp_raw(legacy()) : 0;
    if (raw) { if (source) *source = 1; return raw; }
    raw = rv_dewarp_raw(rv_ew_dewarp_status());
    if (raw) { if (source) *source = 2; return raw; }
    if (source) *source = 0;
    return 0;
}

__attribute__((unused)) static int rv_dewarp_read(void) { return rv_dewarp_read_source(NULL); }

#endif
