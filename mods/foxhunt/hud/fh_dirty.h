// SPDX-License-Identifier: AGPL-3.0-or-later
/* The set of 64 x 64 canvas tiles changed since the last present, and its row runs as boxes for tg_ui_present_rects. */
#ifndef FH_DIRTY_H
#define FH_DIRTY_H
#include <stdint.h>
#include "tg_ui.h"

#define FH_TILE 64
#define FH_TILES_X ((TG_UI_W + FH_TILE - 1) / FH_TILE)      /* 30 */
#define FH_TILES_Y ((TG_UI_H + FH_TILE - 1) / FH_TILE)      /* 17 */

typedef struct { uint32_t row[FH_TILES_Y]; } fh_dirty;   /* bit x of row y: tile (x, y) */

void fh_dirty_clear(fh_dirty *d);
void fh_dirty_all(fh_dirty *d);
void fh_dirty_add(fh_dirty *d, int x, int y, int w, int h);       /* pixels, clipped to the canvas */
void fh_dirty_merge(fh_dirty *d, const fh_dirty *o);
int fh_dirty_empty(const fh_dirty *d);
int fh_dirty_count(const fh_dirty *d);                             /* tiles */
/* Runs of tiles in each row, rows with equal runs joined, clipped to the canvas. Returns the count; when more than max
 * are needed, returns -1 and the caller presents the whole canvas. */
int fh_dirty_boxes(const fh_dirty *d, tg_ui_box *out, int max);
long fh_dirty_pixels(const tg_ui_box *b, int n);

#endif
