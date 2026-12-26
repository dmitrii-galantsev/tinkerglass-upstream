/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The console as style.test.ts renders it, many times in one program: each request runs the console's own main in a
 * fork, which starts from the state a fresh console has without starting a new program, and only the frame on screen
 * when it closed comes back. No frame is written to a file.
 *
 * Requests come from the file argv[1] (a FIFO) in groups: a line with their number, then one line each,
 *   <root> TAB <keys> TAB <fonts> TAB hash|ppm|pam
 * which runs the console with TG_ROOT, TG_UI_KEYS and TG_UI_FONTS. The answers go to argv[2] in the same order:
 * "<16 hex digits>\n" (frame_hash.h), or "<size>\n" and the frame as TG_UI_DUMP writes it; a console that fails
 * answers "error <wait status>\n". Up to argv[3] consoles of a group run at once.
 * SETTINGS_C names the settings.c to build: this tree's, or an older one when the fixtures are recorded. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include "frame_hash.h"
#include "tg_ui.h"
#include "ui_internal.h"

#define FRAME_PX ((size_t)TG_UI_W * TG_UI_H)
#define MAX_JOBS 8
#define MAX_GROUP 512

/* shared with a fork: the frame on screen when its console closed */
typedef struct { int closed; uint32_t px[FRAME_PX]; } slot_t;
static slot_t *g_slots, *g_out;

static void close_and_keep(tg_ui *ui) {
    memcpy(g_out->px, ui->px, sizeof g_out->px);
    g_out->closed = 1;
    tg_ui_close(ui);
}

/* Home's "Data N% used" reads the filesystem the test runs on: a fixed reading, as in render_driver.c */
static int fixed_statvfs(const char *path, struct statvfs *v) {
    (void)path;
    memset(v, 0, sizeof *v);
    v->f_frsize = 4096;
    v->f_blocks = 100;
    v->f_bfree = 90;
    return 0;
}

#define statvfs(path, v) fixed_statvfs(path, v)
#define tg_ui_close close_and_keep
#define main settings_main
#include SETTINGS_C
#undef main
#undef tg_ui_close
#undef statvfs

typedef struct { char line[8192]; char *root, *keys, *fonts, *what; pid_t pid; slot_t *slot; } job_t;
static job_t g_jobs[MAX_GROUP];
static unsigned char g_frame[128 + FRAME_PX * 4];   /* a PAM header is 71 bytes */

static FILE *g_answers;

static pid_t start(job_t *j) {
    j->slot->closed = 0;
    fflush(g_answers);       /* a console that calls exit() must not write our answers again */
    const pid_t p = fork();
    if (p != 0) return p;
    g_out = j->slot;
    dup2(STDERR_FILENO, STDOUT_FILENO);
    setenv("TG_ROOT", j->root, 1);
    setenv("TG_UI_KEYS", j->keys, 1);
    setenv("TG_UI_FONTS", j->fonts, 1);
    unsetenv("TG_UI_DUMP");
    alarm(20);
    char *args[] = { "settings", NULL };
    _exit(settings_main(1, args));
}

static void answer(FILE *out, const job_t *j, int st) {
    const uint32_t *px = j->slot->px;
    if (j->pid < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0 || !j->slot->closed) {
        fprintf(out, "error %d\n", st);
        return;
    }
    if (!strcmp(j->what, "hash")) {
        fprintf(out, "%016llx\n", (unsigned long long)frame_hash(px, FRAME_PX));
        return;
    }
    const int alpha = !strcmp(j->what, "pam");
    size_t n;
    if (alpha) n = (size_t)sprintf((char *)g_frame, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", TG_UI_W, TG_UI_H);
    else n = (size_t)sprintf((char *)g_frame, "P6\n%d %d\n255\n", TG_UI_W, TG_UI_H);
    for (size_t i = 0; i < FRAME_PX; i++) {
        g_frame[n++] = (unsigned char)(px[i] >> 16);
        g_frame[n++] = (unsigned char)(px[i] >> 8);
        g_frame[n++] = (unsigned char)px[i];
        if (alpha) g_frame[n++] = (unsigned char)(px[i] >> 24);
    }
    fprintf(out, "%zu\n", n);
    fwrite(g_frame, 1, n, out);
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    FILE *in = fopen(argv[1], "r"), *out = fopen(argv[2], "w");
    int jobs = atoi(argv[3]);
    if (jobs < 1) jobs = 1;
    if (jobs > MAX_JOBS) jobs = MAX_JOBS;
    g_slots = mmap(NULL, sizeof *g_slots * (size_t)jobs, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (!in || !out || g_slots == MAP_FAILED) return 2;
    g_answers = out;
    char count[32];
    while (fgets(count, sizeof count, in)) {
        const int n = atoi(count);
        if (n < 1 || n > MAX_GROUP) return 2;
        for (int i = 0; i < n; i++) {
            job_t *j = &g_jobs[i];
            if (!fgets(j->line, sizeof j->line, in)) return 2;
            j->line[strcspn(j->line, "\n")] = 0;
            char *s = j->line;
            j->root = strsep(&s, "\t");
            j->keys = strsep(&s, "\t");
            j->fonts = strsep(&s, "\t");
            j->what = strsep(&s, "\t");
            if (!j->what) return 2;
        }
        fflush(out);
        /* job i runs in slot i % jobs: it starts once job i - jobs, the last one there, is answered */
        for (int i = 0; i < n && i < jobs; i++) {
            g_jobs[i].slot = &g_slots[i];
            g_jobs[i].pid = start(&g_jobs[i]);
        }
        for (int i = 0; i < n; i++) {
            int st = -1;
            if (g_jobs[i].pid > 0) waitpid(g_jobs[i].pid, &st, 0);
            answer(out, &g_jobs[i], st);
            if (i + jobs >= n) continue;
            g_jobs[i + jobs].slot = g_jobs[i].slot;
            g_jobs[i + jobs].pid = start(&g_jobs[i + jobs]);
        }
        fflush(out);
    }
    return 0;
}
