// SPDX-License-Identifier: AGPL-3.0-or-later
#include <string.h>
#include "tg_ui.h"

int main(void) {
    tg_ui *ui = tg_ui_open("foxhunt");
    if (!ui) return 1;
    uint32_t *px = tg_ui_pixels(ui);
    for (int i = 0; i < TG_UI_W * TG_UI_H; i++) px[i] = 0xff000000u;
    const char *t = "Fox Hunt";
    tg_ui_text(ui, TG_FONT_TITLE, (TG_UI_W - tg_ui_text_width(ui, TG_FONT_TITLE, t)) / 2, TG_UI_H / 2, t, 0xffffffffu);
    tg_ui_present(ui);
    for (;;) {
        int k = tg_ui_key(ui, -1);
        if (k == TG_UI_BACK || k == TG_UI_EXIT) break;
    }
    tg_ui_close(ui);
    return 0;
}
