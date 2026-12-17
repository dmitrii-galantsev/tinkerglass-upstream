/* Host driver for readback.h: dlopen a stand-in library RTLD_GLOBAL and print what the
 * readback resolves, "raw <1|2|0> src <1|2|0>". SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>

#include "../readback.h"

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!dlopen(argv[1], RTLD_NOW | RTLD_GLOBAL)) {
        fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    int src = -1;
    const int raw = rv_dewarp_read_source(&src);
    printf("raw %d src %d\n", raw, src);
    return 0;
}
