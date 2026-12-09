// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_dirty.h"

void fh_dirty_clear(fh_dirty *d) {}
void fh_dirty_all(fh_dirty *d) {}
void fh_dirty_add(fh_dirty *d, int x, int y, int w, int h) {}
void fh_dirty_merge(fh_dirty *d, const fh_dirty *o) {}
int fh_dirty_empty(const fh_dirty *d) { return 1; }
int fh_dirty_count(const fh_dirty *d) { return 0; }
int fh_dirty_boxes(const fh_dirty *d, tg_ui_box *out, int max) { return 0; }
long fh_dirty_pixels(const tg_ui_box *b, int n) { return 0; }
