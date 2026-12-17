/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host driver for tg_ui_present_rects. One command per stdin line; each answers one line.
 *   fill X Y W H ARGB    paint the canvas (no present)
 *   rects X Y W H ...    present_rects with these boxes (4 numbers each)
 *   rects0               present_rects with a non-NULL array and n == 0
 *   null                 present_rects(NULL, 0)
 *   plain                tg_ui_present
 *   stress SEED FRAMES MAXBOXES [noise]   random boxes, each painted (in one colour, or a random one per pixel)
 *                        before its present
 * Answers "rc N". Run with TG_UI_CHECK_RECTS=1 to have a wrong box abort the process. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tg_ui.h"
#include "ui_internal.h"

static uint32_t rng;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

static void paint(tg_ui *ui, int x0, int y0, int x1, int y1, uint32_t argb) {
    uint32_t *px = tg_ui_pixels(ui);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > TG_UI_W) x1 = TG_UI_W;
    if (y1 > TG_UI_H) y1 = TG_UI_H;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) px[(size_t)y * TG_UI_W + x] = argb;
}

int main(void) {
    if (getenv("TEST_POPUP")) {
        tg_ui *popup = tg_ui_open_overlay("presenttest");
        if (!popup) return 2;
        tg_popup_hdr *h = popup->popup_map;
        uint32_t seq = tg_popup_begin(h);
        const tg_ui_box boxes[] = { { 1918, 1078, 2, 2 }, { 0, 0, 2, 2 } };
        uint32_t *pixels = tg_ui_pixels(popup);
        pixels[0] = 0x80ff0000;
        pixels[TG_UI_W * TG_UI_H - 1] = 0xff112233;
        if (tg_ui_present_rects(popup, boxes, 2)) return 3;
        tg_ui_present_stat stat;
        tg_ui_present_stats(popup, &stat);
        printf("px %u\n", stat.px);
        if (tg_popup_begin(h) != seq + 2 || h->dx0 || h->dy0 || h->dx1 != TG_UI_W || h->dy1 != TG_UI_H ||
            tg_popup_pixels(h)[0] != 0x80800000 || tg_popup_pixels(h)[TG_UI_W * TG_UI_H - 1] != 0xff112233) return 4;
        if (tg_ui_present_rects(popup, boxes, 2) || tg_popup_begin(h) != seq + 2) return 5;
        tg_ui_close(popup);
        return 0;
    }
    tg_ui *ui = tg_ui_open("presenttest");
    if (!ui) return 2;
    char line[8192];
    while (fgets(line, sizeof line, stdin)) {
        char *tok = strtok(line, " \n");
        if (!tok) continue;
        if (!strcmp(tok, "fill")) {
            long v[5];
            for (int i = 0; i < 5; i++) v[i] = strtol(strtok(NULL, " \n"), NULL, i == 4 ? 16 : 10);
            paint(ui, (int)v[0], (int)v[1], (int)(v[0] + v[2]), (int)(v[1] + v[3]), (uint32_t)v[4]);
            puts("filled");
        } else if (!strcmp(tok, "rects")) {
            static tg_ui_box b[256];
            int n = 0;
            char *a;
            while (n < 256 && (a = strtok(NULL, " \n"))) {
                int v[4] = { atoi(a), 0, 0, 0 };
                for (int i = 1; i < 4; i++) v[i] = atoi(strtok(NULL, " \n"));
                b[n++] = (tg_ui_box){ (int16_t)v[0], (int16_t)v[1], (int16_t)v[2], (int16_t)v[3] };
            }
            printf("rc %d\n", tg_ui_present_rects(ui, b, n));
        } else if (!strcmp(tok, "rects0")) {
            tg_ui_box none[1] = { { 0, 0, 100, 100 } };
            printf("rc %d\n", tg_ui_present_rects(ui, none, 0));
        } else if (!strcmp(tok, "null")) {
            printf("rc %d\n", tg_ui_present_rects(ui, NULL, 0));
        } else if (!strcmp(tok, "plain")) {
            printf("rc %d\n", tg_ui_present(ui));
        } else if (!strcmp(tok, "stress")) {
            rng = (uint32_t)strtoul(strtok(NULL, " \n"), NULL, 10);
            int frames = atoi(strtok(NULL, " \n")), maxb = atoi(strtok(NULL, " \n"));
            const char *mode = strtok(NULL, " \n");
            const int noise = mode && !strcmp(mode, "noise");
            int bad = 0;
            for (int f = 0; f < frames; f++) {
                static tg_ui_box b[256];
                int n = 1 + (int)(rnd() % (unsigned)maxb);
                for (int i = 0; i < n; i++) {
                    int x = (int)(rnd() % 2100) - 100, y = (int)(rnd() % 1260) - 100;
                    int w = (int)(rnd() % (rnd() % 8 ? 90 : 700)), h = (int)(rnd() % (rnd() % 8 ? 60 : 400));
                    b[i] = (tg_ui_box){ (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h };
                    if (w > 0 && h > 0 && !noise) paint(ui, x, y, x + w, y + h, 0xff000000u | rnd());
                    for (int yy = y < 0 ? 0 : y; noise && yy < y + h && yy < TG_UI_H; yy++)
                        for (int xx = x < 0 ? 0 : x; xx < x + w && xx < TG_UI_W; xx++)
                            tg_ui_pixels(ui)[(size_t)yy * TG_UI_W + xx] = rnd() << 8 | (rnd() & 255);
                }
                if (tg_ui_present_rects(ui, b, n) != 0) bad++;
            }
            printf("rc %d\n", bad);
        } else {
            puts("unknown");
        }
        fflush(stdout);
    }
    tg_ui_close(ui);
    return 0;
}
