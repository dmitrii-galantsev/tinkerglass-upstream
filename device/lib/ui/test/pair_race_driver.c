// SPDX-License-Identifier: AGPL-3.0-or-later
/* A writer thread installs two themes' palette and style files in turn, as the themes mod does (the style file first,
 * each by rename); the main thread loads them as tg_ui apps do. Whatever it holds after a load is a pair that was
 * written together. Prints one line for pair_race.test.ts. */
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tgc.h"
#include "ui_internal.h"

#define ROUNDS 400      /* a theme change per 3 ms: far faster than anyone changes a theme */
static char pal_path[TGC_PATH_MAX], ext_path[TGC_PATH_MAX];

static void install(const char *path, const void *data, size_t n) {
    char tmp[TGC_PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, data, n) != (ssize_t)n || close(fd) < 0 || rename(tmp, path) < 0) { perror(path); _exit(2); }
}

/* pair k: card 0xff111111 or 0xff222222, row height 100 or 120 */
static void publish(int k) {
    tg_style_file f = { .head = { .magic = TG_PALETTE_MAGIC, .version = TG_PALETTE_VERSION } };
    for (int i = 0; i < TG_PAL_COUNT; i++) f.head.palette.color[i] = 0xff000000u;
    f.head.palette.color[TG_PAL_CARD] = k ? 0xff222222u : 0xff111111u;
    uint64_t h = tg_style_pair_hash(&f, sizeof f.head);
    tg_style_ext_file x = { .magic = TG_STYLE_EXT_MAGIC, .version = TG_STYLE_EXT_VERSION };
    x.ext.flags = TG_STYLEX_RING;
    x.ext.row_h = k ? 120 : 100;
    x.ext.palette_hash_lo = (uint32_t)h;
    x.ext.palette_hash_hi = (uint32_t)(h >> 32);
    install(ext_path, &x, sizeof x);
    install(pal_path, &f, sizeof f.head);
}

static atomic_int done;
static void *writer(void *arg) {
    (void)arg;
    for (int i = 0; i < ROUNDS; i++) { publish(i % 2); usleep(3000); }
    atomic_store(&done, 1);
    return NULL;
}

int main(void) {
    tgc_join(pal_path, sizeof pal_path, TG_PATH_RUN, TG_FILE_UI_PALETTE);
    tgc_join(ext_path, sizeof ext_path, TG_PATH_RUN, TG_FILE_UI_STYLE_EXT);
    tg_ui *ui = tg_ui_open_canvas("pair-race");
    if (!ui) { puts("open failed"); return 1; }
    publish(0);
    pthread_t t;
    pthread_create(&t, NULL, writer, NULL);
    long loads = 0, changes = 0, torn = 0, seen[2] = { 0, 0 };
    while (!atomic_load(&done)) {
        changes += tg_ui_load_palette(ui);
        loads++;
        usleep(100);    /* a load every 0.1 ms still lands between the two renames many times, without a core spinning */
        if (!ui->palette || !ui->ext) { torn++; continue; }
        int k = ui->palette->color[TG_PAL_CARD] == 0xff222222u;
        if (ui->ext->row_h != (k ? 120u : 100u)) torn++;
        seen[k]++;
    }
    pthread_join(t, NULL);
    printf("torn=%ld both=%d changed=%d\n", torn, seen[0] > 0 && seen[1] > 0, changes > 10);
    tg_ui_close(ui);
    return 0;
}
