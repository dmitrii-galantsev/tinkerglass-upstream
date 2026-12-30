/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define main settings_main
#include "../settings.c"
#undef main

/* The console's loop one step per line, so a host test can change files between refreshes:
 * "poll" refreshes with the last CPU sample old enough for a share, "early" with one that is not, "down" is a
 * key on the rail, "key NAME" any key (and redraws, like main), "back-poll" does Back then a config poll before
 * rendering, as main can; each step prints the pane, selection and toast text, if any. */
static int key_named(const char *name) {
    static const struct { const char *name; int key; } keys[] = {
        { "UP", TG_UI_UP }, { "DOWN", TG_UI_DOWN }, { "LEFT", TG_UI_LEFT }, { "RIGHT", TG_UI_RIGHT },
        { "OK", TG_UI_OK }, { "BACK", TG_UI_BACK },
    };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (!strcmp(name, keys[i].name)) return keys[i].key;
    return TG_UI_NONE;
}

int main(void) {
    g_sources[0].label = "tinkerglass";
    tgc_join(g_sources[0].path, sizeof g_sources[0].path, TG_PATH_LOG, TG_FILE_LOG);
    g_nsources = 1;
    init_state();
    tg_ui *ui = tg_ui_open_popup("settings");
    if (!ui) return 1;
    console_t c = { .page = -1, .sect = -1, .follow = { .i = -1 }, .action = ACT_NONE };
    frame_t f;
    char cmd[64];
    refresh(ui, &c);
    render(ui, &c, &f);
    while (fgets(cmd, sizeof cmd, stdin)) {
        if (!strcmp(cmd, "down\n")) { handle_key(ui, &c, &f, TG_UI_DOWN); g_drawn = 0; }
        else if (!strcmp(cmd, "back-poll\n")) {
            handle_key(ui, &c, &f, TG_UI_BACK); g_drawn = 0;
            refresh_configs(&c, tgc_mono_ms());
        } else if (!strncmp(cmd, "key ", 4)) {
            cmd[strcspn(cmd, "\n")] = 0;
            int k = key_named(cmd + 4);
            if (k != TG_UI_NONE) { handle_key(ui, &c, &f, k); g_drawn = 0; }
        } else {
            g_cpu.ms = tgc_mono_ms() + (strcmp(cmd, "early\n") ? -CPU_WINDOW_MS : CPU_WINDOW_MS);
            refresh(ui, &c);
        }
        render(ui, &c, &f);
        char toast[200] = "";
        if (toast_visible(&c, tgc_mono_ms())) toast_text(&c, toast, sizeof toast);
        const char *sel = c.field >= 0 && c.field < f.n ? f.it[c.field].label : "";
        const char *val = c.field >= 0 && c.field < f.n && f.it[c.field].value ? f.it[c.field].value : "";
        printf("%s\t%s\t%s\t%s\t%s\n", tg_ui_move(f.it, f.n, 0, 0) >= 0 ? "items" : "empty", toast,
               c.page >= 0 ? (c.sect >= 0 ? g_mods[c.page].sect[c.sect].label : g_mods[c.page].name) : "", sel, val);
        fflush(stdout);
    }
    return 0;
}
