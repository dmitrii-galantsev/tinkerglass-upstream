// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_dirty.h"
#include <string.h>

#define ALL_BITS ((1u << FH_TILES_X) - 1)

void fh_dirty_clear(fh_dirty *d) { memset(d, 0, sizeof *d); }

void fh_dirty_all(fh_dirty *d) {
    for (int y = 0; y < FH_TILES_Y; y++) d->row[y] = ALL_BITS;
}

void fh_dirty_add(fh_dirty *d, int x, int y, int w, int h) {
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > TG_UI_W) x1 = TG_UI_W;
    if (y1 > TG_UI_H) y1 = TG_UI_H;
    if (x >= x1 || y >= y1) return;
    const int tx0 = x / FH_TILE, tx1 = (x1 - 1) / FH_TILE, ty0 = y / FH_TILE, ty1 = (y1 - 1) / FH_TILE;
    const uint32_t mask = (uint32_t)(((2u << tx1) - 1u) & ~((1u << tx0) - 1u)) & ALL_BITS;
    for (int ty = ty0; ty <= ty1; ty++) d->row[ty] |= mask;
}

void fh_dirty_merge(fh_dirty *d, const fh_dirty *o) {
    for (int y = 0; y < FH_TILES_Y; y++) d->row[y] |= o->row[y];
}

int fh_dirty_empty(const fh_dirty *d) {
    for (int y = 0; y < FH_TILES_Y; y++) if (d->row[y]) return 0;
    return 1;
}

int fh_dirty_count(const fh_dirty *d) {
    int n = 0;
    for (int y = 0; y < FH_TILES_Y; y++) n += __builtin_popcount(d->row[y]);
    return n;
}

typedef struct { int tx0, tx1, ty0, ty1; } run_box;

int fh_dirty_boxes(const fh_dirty *d, tg_ui_box *out, int max) {
    run_box open[FH_TILES_X / 2 + 1], next[FH_TILES_X / 2 + 1];
    int nopen = 0, n = 0;
    for (int ty = 0; ty <= FH_TILES_Y; ty++) {
        const uint32_t row = ty < FH_TILES_Y ? d->row[ty] : 0;
        int nnext = 0;
        char used[FH_TILES_X / 2 + 1];
        memset(used, 0, sizeof used);
        for (int tx = 0; tx < FH_TILES_X;) {
            if (!(row >> tx & 1)) { tx++; continue; }
            int e = tx;
            while (e < FH_TILES_X && (row >> e & 1)) e++;
            int found = -1;
            for (int i = 0; i < nopen; i++)
                if (!used[i] && open[i].tx0 == tx && open[i].tx1 == e) { found = i; break; }
            if (found >= 0) { used[found] = 1; next[nnext] = open[found]; }
            else { next[nnext].tx0 = tx; next[nnext].tx1 = e; next[nnext].ty0 = ty; }
            next[nnext].ty1 = ty + 1;
            nnext++;
            tx = e;
        }
        for (int i = 0; i < nopen; i++) {
            if (used[i]) continue;
            if (n >= max) return -1;
            const run_box *r = &open[i];
            int x1 = r->tx1 * FH_TILE, y1 = r->ty1 * FH_TILE;
            if (x1 > TG_UI_W) x1 = TG_UI_W;
            if (y1 > TG_UI_H) y1 = TG_UI_H;
            out[n].x = (int16_t)(r->tx0 * FH_TILE);
            out[n].y = (int16_t)(r->ty0 * FH_TILE);
            out[n].w = (int16_t)(x1 - r->tx0 * FH_TILE);
            out[n].h = (int16_t)(y1 - r->ty0 * FH_TILE);
            n++;
        }
        memcpy(open, next, (size_t)nnext * sizeof open[0]);
        nopen = nnext;
    }
    return n;
}

long fh_dirty_pixels(const tg_ui_box *b, int n) {
    long s = 0;
    for (int i = 0; i < n; i++) s += (long)b[i].w * b[i].h;
    return s;
}
