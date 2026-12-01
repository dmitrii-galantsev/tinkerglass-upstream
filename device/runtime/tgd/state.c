/*
 * Reading tinkerglass' state: the installed version, the session, boot start, the battery, and
 * the status made of them. Shared by tgd (`tgd status`, as JSON for the ADB shell) and core.link
 * (Request.status), so both report the same. Nothing here changes state except tgd_session_stop
 * (a request file the session acts on).
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tgd.h"
#include "boot.h"
#include "tinkerglass-control.pb.h"

int tgd_fail(const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    tgc_log('E', "tgd", "%s", msg);
    fputs("{\"ok\":false,\"error\":", stdout);
    tgc_json_str(stdout, msg);
    fputs("}\n", stdout);
    return 1;
}

void tgd_current_dir(char *out, int n) {
    char cur[TGC_PATH_MAX], target[TGC_PATH_MAX];
    out[0] = 0;
    P(cur, TG_PATH_CURRENT);
    ssize_t r = readlink(cur, target, sizeof target - 1);
    if (r <= 0) return;
    target[r] = 0;
    const char *base = strrchr(target, '/');
    snprintf(out, (size_t)n, "%s", base ? base + 1 : target);
}

int tgd_load_current(idx_t *x, char *err, int errlen) {
    char p[TGC_PATH_MAX];
    PJ(p, TG_PATH_CURRENT, TG_FILE_INDEX);
    return idx_load(x, p, err, errlen);
}

void tgd_build_id(char *out, int n) {
    static const char *props[] = TG_INIT_BUILD_PROPERTIES;
    int off = 0;
    out[0] = 0;
    for (int i = 0; i < TG_INIT_BUILD_PROPERTIES_COUNT && off < n; i++) {
        char v[128];
        plat_prop_get(props[i], v, sizeof v);
        off += snprintf(out + off, (size_t)(n - off), "%s%s", i ? "|" : "", v);
    }
}

int tgd_session_running(void) {
    char p[TGC_PATH_MAX];
    PJ(p, TG_PATH_RUN, "session.lock");
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    int running = flock(fd, LOCK_EX | LOCK_NB) < 0 && errno == EWOULDBLOCK;
    close(fd);
    return running;
}

int tgd_session_stop(int timeout_ms) {
    if (!tgd_session_running()) return 0;
    char p[TGC_PATH_MAX];
    PJ(p, TG_PATH_RUN, TG_FILE_STOP_REQ);
    tgc_write_str(p, "stop\n");
    for (int t = 0; t < timeout_ms; t += 100) {
        if (!tgd_session_running()) return 0;
        tgc_sleep_ms(100);
    }
    return -1;
}

/* ---- battery -------------------------------------------------------------- */

/* The goggles' own battery is the pack's MCU report: dji_sys logs it about every two seconds
 * ("DUSS7F  : 1,10,real_soc:97,bat_on_charge:1,...,temperature:250,..."). Nothing else exposes
 * it: there is no /sys/class/power_supply and no battery service. The log's tail is enough,
 * and both the session and the ADB shell may read it. 1 = found. */
#define BATTERY_TAIL 65536

static int battery_read(int *soc, int *charging, int *temp_c10) {
    char path[TGC_PATH_MAX];
    P(path, TG_PATH_BLACKBOX_LOG);          /* tgc_path: the host tests' root */
    FILE *f = fopen(path, "re");
    if (!f) return 0;
    char *buf = NULL;
    int found = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long n = ftell(f), take = n > BATTERY_TAIL ? BATTERY_TAIL : n;
        buf = take > 0 ? malloc((size_t)take + 1) : NULL;
        if (buf && fseek(f, n - take, SEEK_SET) == 0) {
            size_t got = fread(buf, 1, (size_t)take, f);
            buf[got] = 0;
            char *last = NULL;
            for (char *q = strstr(buf, "real_soc:"); q; q = strstr(q + 1, "real_soc:")) last = q;
            if (last) {
                int v = 0, ch = 0, t = 0;
                if (sscanf(last, "real_soc:%d", &v) == 1) {
                    *soc = v;
                    char *c = strstr(last, "bat_on_charge:");
                    *charging = c && sscanf(c, "bat_on_charge:%d", &ch) == 1 && ch != 0;
                    char *tt = strstr(last, "temperature:");
                    *temp_c10 = tt && sscanf(tt, "temperature:%d", &t) == 1 ? t : 0;
                    found = 1;
                }
            }
        }
    }
    free(buf);
    fclose(f);
    return found;
}

/* ---- status --------------------------------------------------------------- */

typedef tinkerglass_control_v1_TgdStatus tgd_status;
#define SET(dst, src) snprintf((dst), sizeof(dst), "%s", (src))

static void read_trim(const char *dir, const char *name, char *out, size_t n) {
    char p[TGC_PATH_MAX];
    PJ(p, dir, name);
    if (tgc_read(p, out, n) < 0) { out[0] = 0; return; }
    size_t l = strlen(out);
    while (l && (out[l - 1] == '\n' || out[l - 1] == ' ')) out[--l] = 0;
}

void tgd_status_fill(tgd_status *st) {
    char p[TGC_PATH_MAX], cur[128];
    memset(st, 0, sizeof *st);
    /* Under SELinux enforcing the ADB root shell may not even look into
     * /data/vendor: say so instead of reporting an empty state. */
    P(p, TG_PATH_DATA_ROOT);
    if (access(p, X_OK) < 0 && errno == EACCES) {
        snprintf(st->error, sizeof st->error, "cannot read %s (permission denied): SELinux is enforcing for this "
                 "shell; the app and tg switch it to permissive for their session", TG_PATH_DATA_ROOT);
        return;
    }
    SET(st->tgd, TG_BUILD_VERSION);

    static idx_t x;                 /* large: not on the stack */
    char err[200];
    st->installed = tgd_load_current(&x, err, sizeof err) == 0;
    tgd_current_dir(cur, sizeof cur);
    if (st->installed) {
        if (tgd_tree_check(&x, st->tree, sizeof st->tree) == 0) st->tree[0] = 0;
        SET(st->version, x.version);
        SET(st->dir, cur);
        for (int i = 0; i < x.nmods && st->mods_count < sizeof st->mods / sizeof st->mods[0]; i++) {
            tinkerglass_control_v1_InstalledMod *m = &st->mods[st->mods_count++];
            SET(m->id, x.mods[i].id);
            SET(m->version, x.mods[i].version);
            SET(m->kind, x.mods[i].kind);
        }
        idx_free(&x);
    } else if (cur[0]) {
        SET(st->index_error, err);
    }
    st->ram = tgd_is_ram();

    /* other version dirs (a previous one waits for finalize/rollback) */
    P(p, TG_PATH_VENDOR_ROOT);
    DIR *d = opendir(p);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) && st->other_versions_count < sizeof st->other_versions / sizeof st->other_versions[0])
            if (e->d_name[0] == 'v' && strcmp(e->d_name, cur)) SET(st->other_versions[st->other_versions_count++], e->d_name);
        closedir(d);
    }

    P(p, TG_PATH_BOOT_RC);
    st->boot_start_installed = tgc_exists(p);
    st->has_boot_trigger = boot_trigger_readable();     /* not from the ADB shell under enforcing */
    st->boot_trigger = st->has_boot_trigger && boot_trigger_present();
    PJ(p, TG_PATH_STATE, TG_FILE_ARMED);
    st->armed = tgc_exists(p);
    PJ(p, TG_PATH_STATE, TG_FILE_DISABLED);
    st->disabled = tgc_exists(p);
    PJ(p, TG_PATH_STATE, TG_FILE_ATTEMPTS);
    st->attempts = (uint32_t)tgc_read_long(p, 0);
    st->attempts_max = TG_LIMIT_BOOT_ATTEMPTS_MAX;
    st->has_usb = true;
    st->usb.enabled = usb_mode_enabled();
    st->usb.active = usb_mode_active();
    st->has_build = true;
    tgd_build_id(st->build.current, sizeof st->build.current);
    read_trim(TG_PATH_STATE, TG_FILE_BUILD, st->build.installed, sizeof st->build.installed);
    read_trim(TG_PATH_STATE, TG_FILE_LAST_BOOT, st->last_boot, sizeof st->last_boot);
    read_trim(TG_PATH_STATE, TG_FILE_LAST_CRASH, st->last_crash, sizeof st->last_crash);
    int soc = 0, charging = 0, t = 0;
    if ((st->has_battery = battery_read(&soc, &charging, &t))) {
        st->battery.soc = (uint32_t)soc;
        st->battery.charging = charging;
        st->battery.temp_c10 = t;
    }
    st->has_session = true;
    st->session.running = tgd_session_running();
    if (st->session.running) {
        read_trim(TG_PATH_RUN, TG_FILE_SESSION, st->session.info, sizeof st->session.info);
        read_trim(TG_PATH_RUN, TG_FILE_HEALTH, st->session.health, sizeof st->session.health);
    }
    plat_service_state(TG_INIT_UI_SERVICE, st->stock_ui, sizeof st->stock_ui);
    int ro = plat_is_ro(TG_PATH_VENDOR_MOUNT);
    st->has_vendor_ro = ro == 0 || ro == 1;
    st->vendor_ro = ro == 1;
}


int tgd_is_ram(void) {
    char root[TGC_PATH_MAX];
    P(root, TG_PATH_VENDOR_ROOT);
    return plat_is_tmpfs(root);
}
