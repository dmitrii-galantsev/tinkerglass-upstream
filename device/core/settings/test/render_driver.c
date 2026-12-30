/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>
#include <sys/statvfs.h>

/* Home's "Data N% used" reads the filesystem the test runs on, which other processes fill and empty: a fixed
 * reading keeps a refresh from drawing for a reason the test does not control. */
static int fixed_statvfs(const char *path, struct statvfs *v) {
    (void)path;
    memset(v, 0, sizeof *v);
    v->f_frsize = 4096;
    v->f_blocks = 100;
    v->f_bfree = 90;
    return 0;
}
#define statvfs(path, v) fixed_statvfs(path, v)

#define main settings_main
#include "../settings.c"
#undef main

#include "frame_hash.h"
#include "ui_internal.h"

/* The console's loop one step per line, so a host test can change files between refreshes:
 * "poll" refreshes with the last CPU sample old enough for a share, "early" with one that is not, "down" is a
 * key on the rail, "key NAME" any key (and redraws, like main), "back-poll" does Back then a config poll before
 * rendering, as main can; each step prints the pane, selection and toast text, if any. With TG_FRAME_HASH set, a
 * step prints only the hash of the frame (frame_hash.h), so a test needs no dump to compare them. */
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
        if (getenv("TG_FRAME_HASH")) {
            printf("%s %016llx\n", tg_ui_move(f.it, f.n, 0, 0) >= 0 ? "items" : "empty",
                   (unsigned long long)frame_hash(ui->px, (size_t)TG_UI_W * TG_UI_H));
            fflush(stdout);
            continue;
        }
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
