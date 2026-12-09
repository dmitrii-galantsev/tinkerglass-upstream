// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stdio.h>

int main(int argc, char **argv) {
    (void)argc;
    fprintf(stderr, "usage: %s info <session dir> | csv <type> <session dir> | check <session dir>\n", argv[0]);
    return 2;
}
