// SPDX-License-Identifier: AGPL-3.0-or-later
#include <string.h>
#include "fh_s2w.h"

void fh_s2w_init(fh_s2w *p) { memset(p, 0, sizeof *p); }

int fh_s2w_feed(fh_s2w *p, const uint8_t *data, int n, fh_s2w_level *out, int max, int *chan_changed) {
    if (chan_changed) *chan_changed = 0;
    return 0;
}
