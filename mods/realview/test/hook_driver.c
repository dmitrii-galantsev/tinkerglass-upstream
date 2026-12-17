/* Host driver for proximity.h. argv[1]: folder with a stand-in libapp_util.so. stdin, one
 * command per line:
 *   set 0|1     what the real getAway answers
 *   arm         install the hook against the stand-in library
 *   inside      call the stand-in's doSetVirtualLvState(1)
 *   other       call the stand-in's rv_other
 *   restore     restore the slot
 *   prot        print the protection of the slot's page
 *   patched     print whether the hook state is patched
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include "../proximity.h"

static int away = 1;
__attribute__((visibility("default"))) _Bool _ZNK16ProximityManager7getAwayEv(const void *self) {
    (void)self;
    return away ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    char path[512];
    snprintf(path, sizeof path, "%s/libapp_util.so", argv[1]);
    void *lib = dlopen(path, RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    int (*inside)(int) = (int (*)(int))dlsym(lib, "_ZN16VirtualLvManager19doSetVirtualLvStateEb");
    int (*other)(const void *) = (int (*)(const void *))dlsym(lib, "rv_other");
    rv_hook hook = {0};
    char line[64], why[128] = {0};
    int v;
    while (fgets(line, sizeof line, stdin)) {
        if (sscanf(line, "set %d", &v) == 1) {
            away = v;
        } else if (!strncmp(line, "arm", 3)) {
            why[0] = 0;
            int r = rv_hook_install(&hook, "libapp_util.so", "_ZNK16ProximityManager7getAwayEv",
                                    "_ZN16VirtualLvManager19doSetVirtualLvStateEb", why, sizeof why);
            printf("arm %d %s\n", r, r ? why : "ok");
        } else if (!strncmp(line, "inside", 6)) {
            printf("inside %d\n", inside ? inside(1) : -99);
        } else if (!strncmp(line, "other", 5)) {
            printf("other %d\n", other ? other(&away) : -99);
        } else if (!strncmp(line, "restore", 7)) {
            printf("restore %d\n", rv_hook_restore(&hook));
        } else if (!strncmp(line, "prot", 4)) {
            printf("prot %d\n", rv_page_prot_of(hook.slot, -1));
        } else if (!strncmp(line, "patched", 7)) {
            printf("patched %d\n", hook.patched);
        }
    }
    return 0;
}
