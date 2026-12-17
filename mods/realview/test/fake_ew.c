/* Stand-in symbols for the dewarp readback host test. VARIANT selects which source exists:
 * 0 dji_glasses wrapper only, 1 EW camera device (legacy wrapper answers 0), 2 EW device
 * without its status getter, 3 nothing. FAKE_STATUS is the value the source reports.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdlib.h>

#ifndef VARIANT
#define VARIANT 0
#endif

#if VARIANT <= 1
static int status(void) {
    const char *s = getenv("FAKE_STATUS");
    return s ? atoi(s) : 0;
}
#endif

#if VARIANT == 0
__attribute__((visibility("default"))) int camera_get_dewarp_status(void) { return status(); }
#elif VARIANT == 1
__attribute__((visibility("default"))) int camera_get_dewarp_status(void) { return 0; }
__attribute__((visibility("default"))) char DeviceCameragDewarp[8];
__attribute__((visibility("default"))) char __vmt_DeviceCameraDewarp[8];
__attribute__((visibility("default"))) void *EwGetAutoObject(void *dev, void *vmt) {
    return dev && vmt ? dev : NULL;
}
__attribute__((visibility("default"))) int DeviceCameraDewarp_OnGetStatus(void *obj) {
    return obj ? status() : 0;
}
#elif VARIANT == 2
__attribute__((visibility("default"))) char DeviceCameragDewarp[8];
__attribute__((visibility("default"))) char __vmt_DeviceCameraDewarp[8];
__attribute__((visibility("default"))) void *EwGetAutoObject(void *dev, void *vmt) {
    return dev && vmt ? dev : NULL;
}
#endif
