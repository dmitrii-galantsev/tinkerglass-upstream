// SPDX-License-Identifier: AGPL-3.0-or-later
/* guard/aircraft.c: the aircraft-state observer and crash recovery, against fake UI symbols and a fake recovery binary.
 * cc -O2 -Wall -Wextra -Werror -std=gnu11 -DTG_HOST -pthread -Wl,--export-dynamic -I device/sdk -I mods/foxhunt/gen \
 *    -o /tmp/fh_guard_test mods/foxhunt/test/fh_guard_test.c mods/foxhunt/guard/aircraft.c -ldl */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "guard/aircraft.h"
#include "radio/fh_coord.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); fails++; } } while (0)

static char g_data[256], g_files[220], g_log[240];
static int g_connected, g_motors, g_null_status;

static void fake_log(char level, const char *comp, const char *fmt, ...) {
    (void)level; (void)comp; (void)fmt;
}
static int fake_path(int kind, const char *mod, char *out, int outlen) {
    (void)mod;
    const char *p = kind == TG_PATH_KIND_DATA ? g_data : kind == TG_PATH_KIND_FILES ? g_files : g_data;
    int n = snprintf(out, (size_t)outlen, "%s", p);
    return n < outlen ? n : -1;
}
static int fake_cfg(const char *m, const char *k, char *o, int n) { (void)m; (void)k; (void)o; (void)n; return -1; }
static int fake_cfg_many(const char *m, int c, const char *const *k, char *const *o, int n) {
    (void)m; (void)c; (void)k; (void)o; (void)n; return -1;
}
static int fake_register(const char *n, int v, const void *a) { (void)n; (void)v; (void)a; return 0; }
static const void *fake_get(const char *n, int v) { (void)n; (void)v; return NULL; }
static const tg_host g_host = { TG_SDK_VERSION, "foxhunt", fake_log, fake_cfg, fake_path, fake_register, fake_get, fake_cfg_many };

/* symbols the guard resolves with dlsym(RTLD_DEFAULT) */
char DuOSDgCommonStatus;
char __vmt_DuOSDCommonStatus;
static int g_obj;
void *EwGetAutoObject(void *sym, void *cls) { (void)sym; (void)cls; return g_null_status ? NULL : &g_obj; }
int DuOSDCommonStatus_OnGetIsUavConnectedProp(void *self) { (void)self; return g_connected; }
int DuOSDCommonStatus_OnGetIsMotorUpProp(void *self) { (void)self; return g_motors; }

extern int CoreRoot__DoesNeedUpdate(void *root);

static int readf(const char *p, char *b, size_t n) {
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t k = read(fd, b, n - 1);
    close(fd);
    if (k < 0) return -1;
    b[k] = 0;
    return (int)k;
}
static void boot_id(char *out, size_t n) {
    out[0] = 0;
    if (readf("/proc/sys/kernel/random/boot_id", out, n) > 0) out[strcspn(out, "\r\n")] = 0;
}
static void snapshot(char *out, size_t n) {
    char p[320];
    snprintf(p, sizeof p, "%s/flying", g_data);
    if (readf(p, out, n) < 0) out[0] = 0;
}
static void wait_ms(int ms) { struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&t, NULL); }

int main(void) {
    if (!freopen("/dev/null", "w", stderr)) return 1;
    char root[200];
    snprintf(root, sizeof root, "%s/fh-guard-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(root)) return 1;
    setenv("TG_ROOT", root, 1);
    snprintf(g_data, sizeof g_data, "%s/data", root);
    CHECK(!mkdir(g_data, 0755));
    snprintf(g_data, sizeof g_data, "%s%s", root, TG_PATH_DATA_ROOT);
    CHECK(!mkdir(g_data, 0755));
    snprintf(g_data, sizeof g_data, "%s%s", root, TG_PATH_DATA);
    snprintf(g_files, sizeof g_files, "%s/files", root);
    char dir[300], exe[320], cmd[512], b[512], boot[80];
    snprintf(dir, sizeof dir, "%s/bin", g_files);
    if (mkdir(root, 0755) != 0 && errno != EEXIST) fails++;
    if (mkdir(g_data, 0755) != 0 && errno != EEXIST) fails++;
    if (mkdir(g_files, 0755) != 0 && errno != EEXIST) fails++;
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) fails++;
    snprintf(exe, sizeof exe, "%s/foxhunt_radio", dir);
    snprintf(g_log, sizeof g_log, "%s/recover.log", root);
    snprintf(cmd, sizeof cmd, "#!/bin/sh\necho \"$@\" >> %s\n", g_log);
    FILE *f = fopen(exe, "w");
    if (f) { fputs(cmd, f); fclose(f); chmod(exe, 0755); }

    CHECK(foxhunt_guard_start(&g_host) == 0);
    snapshot(b, sizeof b);
    CHECK(strstr(b, "safe=0\n") != NULL && strstr(b, "state=unavailable\n") != NULL);

    int root_obj = 1;
    CoreRoot__DoesNeedUpdate(&root_obj);
    CoreRoot__DoesNeedUpdate(&root_obj);
    snapshot(b, sizeof b);
    boot_id(boot, sizeof boot);
    CHECK(strstr(b, "safe=1\n") != NULL && strstr(b, "state=safe\n") != NULL);
    CHECK(strstr(b, "boot=") != NULL && strstr(b, boot) != NULL);

    g_connected = 1; g_motors = 1;
    wait_ms(300);
    CoreRoot__DoesNeedUpdate(&root_obj);
    snapshot(b, sizeof b);
    CHECK(strstr(b, "safe=0\n") != NULL && strstr(b, "state=connected\n") != NULL);
    CHECK(strstr(b, "motors=1\n") != NULL);

    g_connected = 0; g_motors = 0;
    wait_ms(300);
    CoreRoot__DoesNeedUpdate(&root_obj);
    snapshot(b, sizeof b);
    CHECK(strstr(b, "safe=0\n") != NULL && strstr(b, "state=lost-link\n") != NULL);

    g_null_status = 1;
    wait_ms(300);
    CoreRoot__DoesNeedUpdate(&root_obj);
    snapshot(b, sizeof b);
    CHECK(strstr(b, "safe=0\n") != NULL && strstr(b, "state=unavailable\n") != NULL);

    int data = fh_data();
    tg_rc_state s;
    uint64_t grant;
    CHECK(data >= 0 && !tg_rc_provision(data) && !tg_rc_read(data, &s));
    CHECK(!tg_rc_update(data, &s, TG_RC_START, TG_RC_NONE, 1));
    CHECK(!fh_select(data, &grant) && !tg_rc_read(data, &s));
    int lease = tg_rc_update(data, &s, TG_RC_TAKE, TG_RC_FOXHUNT, 0);
    CHECK(lease >= 0);
    char owner[320];
    snprintf(owner, sizeof owner, "%s/%s", g_data, TG_FILE_FOXHUNT_RADIO_OWNER);
    f = fopen(owner, "w");
    CHECK(f != NULL);
    if (f) { fputs("restoring\n", f); fclose(f); }
    close(lease);
    close(data);
    wait_ms(2400);
    CHECK(access(g_log, F_OK) != 0);
    f = fopen(owner, "w");
    CHECK(f != NULL);
    if (f) { fprintf(f, "%s\n", boot); fclose(f); }
    for (int i = 0; i < 50; i++) {
        if (readf(g_log, b, sizeof b) > 0 && strstr(b, "recover") && strstr(b, g_data)) break;
        wait_ms(100);
    }
    CHECK(readf(g_log, b, sizeof b) > 0 && strstr(b, "recover") != NULL && strstr(b, g_data) != NULL);

    snprintf(cmd, sizeof cmd, "rm -rf %s", root);
    if (system(cmd) != 0) fails++;
    puts(fails ? "FAILED" : "ok");
    return fails != 0;
}
