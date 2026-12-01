/*
 * tgd — tinkerglass launcher, supervisor and installer (one small binary).
 *
 *   tgd boot                  init service at power-on: no-op unless armed
 *   tgd start [--detach]      start a session now (init service or ADB shell)
 *   tgd stop                  stop the session, stock UI back
 *   tgd status [--pb]         JSON; --pb: the control protocol's TgdStatus (core.link)
 *   tgd log [-n N]            the ring log
 *   tgd commit <stage> [--ram]  install the staged version (atomic swap); --ram:
 *                             into a tmpfs over /vendor/tinkerglass (until reboot)
 *   tgd finalize              delete the previous version (after a healthy start)
 *   tgd rollback              swap back to the previous version
 *   tgd uninstall [--purge]   remove everything we installed
 *   tgd leave-ram             end a RAM try now (as a restart would)
 *   tgd arm | disarm          boot start on/off (plants/removes the /cache trigger)
 *   tgd safe on|off           kill switch: no sessions at all while on
 *   tgd config get <mod>      a mod's settings, defaults filled in
 *   tgd config set <mod> k=v… change some (checked against the schema, merged, atomic); says
 *                             whether a changed one needs a UI reload
 *   tgd journal <text>        add a line to the log (host actions)
 *
 * Every command prints one JSON object on stdout (`status --pb` protobuf instead). SPDX-License-Identifier: AGPL-3.0-or-later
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

#ifndef TG_HOST
#include <sys/system_properties.h>
#endif

#include "tgd.h"
#include "boot.h"
#include "pb_encode.h"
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

/* One fill, two outputs: JSON for the ADB shell, protobuf (the control protocol's TgdStatus) for
 * core.link, which passes it on typed. */
typedef tinkerglass_control_v1_TgdStatus tgd_status;
#define SET(dst, src) snprintf((dst), sizeof(dst), "%s", (src))

static void read_trim(const char *dir, const char *name, char *out, size_t n) {
    char p[TGC_PATH_MAX];
    PJ(p, dir, name);
    if (tgc_read(p, out, n) < 0) { out[0] = 0; return; }
    size_t l = strlen(out);
    while (l && (out[l - 1] == '\n' || out[l - 1] == ' ')) out[--l] = 0;
}

static void status_fill(tgd_status *st) {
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

static void j_str(const char *k, const char *v) { printf(",\"%s\":", k); tgc_json_str(stdout, v); }
static void j_opt(const char *k, const char *v) { j_str(k, v[0] ? v : NULL); }   /* "" is null */
static void j_bool(const char *k, int v) { printf(",\"%s\":%s", k, v ? "true" : "false"); }
static void j_tri(const char *k, int has, int v) { printf(",\"%s\":%s", k, !has ? "null" : v ? "true" : "false"); }

static void status_json(const tgd_status *st) {
    printf("{\"ok\":true");
    j_str("tgd", st->tgd);
    j_bool("installed", st->installed);
    if (st->installed) {
        j_str("version", st->version);
        j_str("dir", st->dir);
        printf(",\"mods\":[");
        for (pb_size_t i = 0; i < st->mods_count; i++) {
            printf("%s{\"id\":", i ? "," : "");
            tgc_json_str(stdout, st->mods[i].id);
            j_str("version", st->mods[i].version);
            j_str("kind", st->mods[i].kind);
            printf("}");
        }
        printf("]");
    } else if (st->index_error[0]) {
        j_str("index_error", st->index_error);
    }
    j_opt("tree", st->tree);
    j_bool("ram", st->ram);
    printf(",\"other_versions\":[");
    for (pb_size_t i = 0; i < st->other_versions_count; i++) {
        if (i) putchar(',');
        tgc_json_str(stdout, st->other_versions[i]);
    }
    printf("]");
    j_bool("boot_start_installed", st->boot_start_installed);
    j_tri("boot_trigger", st->has_boot_trigger, st->boot_trigger);
    j_bool("armed", st->armed);
    j_bool("disabled", st->disabled);
    printf(",\"attempts\":%u,\"attempts_max\":%u", (unsigned)st->attempts, (unsigned)st->attempts_max);
    printf(",\"usb\":{\"enabled\":%s,\"active\":%s}", st->usb.enabled ? "true" : "false", st->usb.active ? "true" : "false");
    printf(",\"build\":{\"current\":");
    tgc_json_str(stdout, st->build.current);
    j_opt("installed", st->build.installed);
    printf("}");
    j_opt("last_boot", st->last_boot);
    j_opt("last_crash", st->last_crash);
    if (st->has_battery)
        printf(",\"battery\":{\"soc\":%u,\"charging\":%s,\"temp_c10\":%d}", (unsigned)st->battery.soc,
               st->battery.charging ? "true" : "false", (int)st->battery.temp_c10);
    else
        printf(",\"battery\":null");
    printf(",\"session\":{\"running\":%s", st->session.running ? "true" : "false");
    j_opt("info", st->session.info);
    j_opt("health", st->session.health);
    printf("}");
    j_str("stock_ui", st->stock_ui);
    j_tri("vendor_ro", st->has_vendor_ro, st->vendor_ro);
    printf("}\n");
}

static bool pb_write_stdout(pb_ostream_t *s, const pb_byte_t *buf, size_t n) {
    (void)s;
    return fwrite(buf, 1, n, stdout) == n;
}

/* tgd status [--pb]: --pb writes the TgdStatus message alone (binary, no framing) */
static int cmd_status(int pb) {
    static tgd_status st;
    status_fill(&st);
    if (pb) {
        pb_ostream_t os = { pb_write_stdout, NULL, SIZE_MAX, 0, NULL };
        if (!pb_encode(&os, tinkerglass_control_v1_TgdStatus_fields, &st)) {
            tgc_log('E', "tgd", "status: cannot encode: %s", PB_GET_ERROR(&os));
            return 1;
        }
        return st.error[0] ? 1 : 0;
    }
    if (st.error[0]) return tgd_fail("%s", st.error);
    status_json(&st);
    return 0;
}

/* ---- log ------------------------------------------------------------------ */

static int cmd_log(int lines) {
    char p[TGC_PATH_MAX], p1[TGC_PATH_MAX];
    PJ(p, TG_PATH_LOG, TG_FILE_LOG);
    snprintf(p1, sizeof p1, "%s.1", p);
    /* concatenate old + current, print the last `lines` lines */
    size_t cap = 2 * TG_LIMIT_LOG_BYTES + 4096, len = 0;
    char *buf = malloc(cap + 1);
    if (!buf) return tgd_fail("out of memory");
    const char *files[2] = { p1, p };
    for (int i = 0; i < 2; i++) {
        long r = tgc_read(files[i], buf + len, cap - len + 1);
        if (r > 0) len += (size_t)r;
    }
    /* a power cut during a write leaves NUL bytes in the file (ext4 fills the gap with
     * zeros); drop them so the rest of the log still prints */
    size_t k = 0;
    for (size_t i = 0; i < len; i++) if (buf[i]) buf[k++] = buf[i];
    len = k;
    buf[len] = 0;
    size_t start = len;
    int seen = 0;
    while (start > 0) {
        if (buf[start - 1] == '\n' && start != len && ++seen >= lines) break;
        start--;
    }
    fputs("{\"ok\":true,\"log\":", stdout);
    tgc_json_str(stdout, buf + start);
    fputs("}\n", stdout);
    free(buf);
    return 0;
}

/* ---- small state commands ------------------------------------------------- */

static int ok(void) { fputs("{\"ok\":true}\n", stdout); return 0; }

/* ---- settings: the same writer as the settings app and core.link (tgc_cfg_*) --------------- */

static void print_config(const char *mod) {
    tgc_cfg_field f[32];
    int n = tgc_cfg_fields(mod, f, 32);
    fputs("\"config\":{", stdout);
    for (int i = 0; i < n; i++) {
        char v[TGC_CFG_VALUE];
        if (tgc_cfg_get(mod, f[i].key, v, sizeof v) < 0) v[0] = 0;
        if (i) putchar(',');
        tgc_json_str(stdout, f[i].key);
        putchar(':');
        tgc_json_str(stdout, v);
    }
    putchar('}');
}

/* tgd config get <mod> | set <mod> key=value ... */
static int cmd_config(int argc, char **argv) {
    if (argc < 4 || !tgc_valid_token(argv[3], 63)) return tgd_fail("usage: tgd config get <mod> | set <mod> key=value ...");
    const char *mod = argv[3];
    int reload = 0;
    if (!strcmp(argv[2], "set")) {
        enum { MAXK = 32 };
        const char *keys[MAXK], *vals[MAXK];
        static char kv[MAXK][TGC_CFG_KEY + TGC_CFG_VALUE];
        int n = 0;
        for (int i = 4; i < argc && n < MAXK; i++, n++) {
            snprintf(kv[n], sizeof kv[n], "%s", argv[i]);
            char *eq = strchr(kv[n], '=');
            if (!eq || eq == kv[n]) return tgd_fail("expected key=value, got \"%s\"", argv[i]);
            *eq = 0;
            keys[n] = kv[n];
            vals[n] = eq + 1;
        }
        char bad[TGC_CFG_KEY];
        if (tgc_cfg_set(mod, n, keys, vals, &reload, bad, sizeof bad) < 0)
            return bad[0] ? tgd_fail("%s has no setting \"%s\"", mod, bad) : tgd_fail("cannot save the settings of %s: %s", mod, strerror(errno));
        tgc_log('I', "tgd", "settings of %s changed (%d key%s)%s", mod, n, n == 1 ? "" : "s", reload ? ", reload needed" : "");
    } else if (strcmp(argv[2], "get")) {
        return tgd_fail("usage: tgd config get <mod> | set <mod> key=value ...");
    }
    printf("{\"ok\":true,\"mod\":");
    tgc_json_str(stdout, mod);
    printf(",\"reload\":%s,", reload ? "true" : "false");
    print_config(mod);
    fputs("}\n", stdout);
    return 0;
}

static int cmd_arm(int on) {
    char p[TGC_PATH_MAX];
    PJ(p, TG_PATH_STATE, TG_FILE_ARMED);
    if (!on) {
        unlink(p);
        if (boot_trigger_remove() < 0) return tgd_fail("boot start disarmed, but /cache could not be cleaned");
        tgc_log('I', "tgd", "boot start disarmed");
        return ok();
    }
    if (tgd_is_ram()) return tgd_fail("boot start needs a real install, not a RAM one");
    char rc[TGC_PATH_MAX];
    P(rc, TG_PATH_BOOT_RC);
    if (!tgc_exists(rc)) return tgd_fail("boot start is not installed (%s is missing): reinstall", TG_PATH_BOOT_RC);
    char d[TGC_PATH_MAX];
    PJ(d, TG_PATH_STATE, TG_FILE_DISABLED);
    if (tgc_exists(d)) return tgd_fail("the kill switch is on (tgd safe off first)");
    char a[TGC_PATH_MAX];
    PJ(a, TG_PATH_STATE, TG_FILE_ATTEMPTS);
    if (tgc_write_long(a, 0) < 0 || tgc_write_str(p, "armed\n") < 0)
        return tgd_fail("cannot write state: %s", strerror(errno));
    int planted = boot_trigger_plant();
    if (planted < 0) {
        unlink(p);
        if (planted == BOOT_TRIGGER_FOREIGN)
            return tgd_fail("DJI has a saved command pending in %s for the next boot; not armed "
                            "(power-cycle once, then arm again)", TG_PATH_CACHE_DIR);
        return tgd_fail("armed, but the boot trigger could not be planted (see the log); not armed");
    }
    tgc_log('I', "tgd", "boot start armed");
    return ok();
}

static int cmd_safe(int on) {
    char p[TGC_PATH_MAX];
    PJ(p, TG_PATH_STATE, TG_FILE_DISABLED);
    if (on) {
        if (tgc_write_str(p, "disabled\n") < 0) return tgd_fail("cannot write state: %s", strerror(errno));
        /* an armed trigger stays: the next boot proves the handoff and removes
         * it itself, without ever touching the UI */
        tgc_log('I', "tgd", "kill switch on");
    } else {
        unlink(p);
        tgc_log('I', "tgd", "kill switch off");
        PJ(p, TG_PATH_STATE, TG_FILE_ARMED);
        if (tgc_exists(p) && !boot_trigger_present() && boot_trigger_plant() < 0)
            return tgd_fail("kill switch off, but the boot trigger could not be planted (see the log)");
    }
    return ok();
}

static int cmd_stop(void) {
    if (tgd_session_stop(TGD_STOP_WAIT_MS) < 0) return tgd_fail("session did not stop");
    char st[32];
    plat_service_state(TG_INIT_UI_SERVICE, st, sizeof st);
    if (strcmp(st, "running")) plat_service(TG_INIT_UI_SERVICE, 1);
    return ok();
}

/* ---- power: the session reboots, a shell may not ------------------------------------------ */

/* Reboot the goggles. init owns sys.powerctl and refuses it to the ADB shell's domain (`su`:
 * "failed to set property"), so the running session asks: it stops like a normal stop (apps,
 * cores, the stock UI back), syncs, and then sets the property itself — measured on the goggles:
 * accepted from `dji_services`, init shuts down in order. Where that is refused or ignored, the
 * kernel's own trigger takes over (the one dji_sys' reboot uses too). Does not return. */
void tgd_power_reboot(void) {
    tgc_log('I', "tgd", "rebooting the goggles");
#ifdef TG_HOST
    return;                                   /* the host test: there is nothing to reboot */
#endif
    sync();
    FILE *f = fopen("/proc/sysrq-trigger", "we");
    if (f) { fputc('s', f); fclose(f); }      /* everything out before init's shutdown */
#ifdef TG_HOST
    int rc = -1;
#else
    errno = 0;
    int rc = __system_property_set("sys.powerctl", "reboot");   /* no exec: the property service's own check */
#endif
    tgc_log('I', "tgd", "sys.powerctl reboot: %d (%s)", rc, rc ? strerror(errno) : "accepted");
    /* init shuts down in order (journal, mounts) when it takes it; a refused property (the
     * session's domain may not hold it on every build) or an init that ignores it leaves the
     * reboot to the kernel's own trigger, the one dji_sys uses. */
    for (int i = 0; i < (rc == 0 ? 100 : 0); i++) tgc_sleep_ms(100);
    tgc_log('W', "tgd", "init did not take sys.powerctl; /proc/sysrq-trigger b");
    sync();                                   /* the log line above must survive the hard reset */
    f = fopen("/proc/sysrq-trigger", "we");
    if (f) { fputc('b', f); fclose(f); }
    for (;;) tgc_sleep_ms(1000);
}

/* tgd power reboot: ask the running session (the request file it watches, like stop.req). */
static int cmd_power(const char *what) {
    if (!what || strcmp(what, "reboot")) return tgd_fail("usage: tgd power reboot");
    if (!tgd_session_running())
        return tgd_fail("no session runs: the session reboots the goggles (init refuses sys.powerctl "
                        "to this shell), so the mods have to be running");
    char p[TGC_PATH_MAX];
    PJ(p, TG_PATH_RUN, TG_FILE_POWER_REQ);
    if (tgc_write_str(p, "reboot\n") < 0) return tgd_fail("cannot write %s: %s", p, strerror(errno));
    return ok();
}

static void usage(void) {
    fputs("usage: tgd boot|start [--detach]|stop|status [--pb]|log [-n N]|commit <stage> [--ram]|\n"
          "           finalize|rollback|uninstall [--purge]|leave-ram|arm|disarm|safe on|off|usb [on|off]|\n"
          "           power reboot|config get|set <mod> [key=value ...]|journal <text>|version\n",
          stderr);
}

int main(int argc, char **argv) {
    /* Same modes whoever starts us: the ADB shell has umask 000, init 077. */
    umask(022);
    if (argc < 2) { usage(); return 2; }
    const char *c = argv[1];
    int has = 0;
    for (int i = 2; i < argc; i++) has |= !strcmp(argv[i], "--detach") ? 1 : !strcmp(argv[i], "--purge") ? 4 : !strcmp(argv[i], "--ram") ? 8 : 0;

    if (!strcmp(c, "boot")) return cmd_session(1, 0);
    if (!strcmp(c, "start")) return cmd_session(0, has & 1);
    if (!strcmp(c, "stop")) return cmd_stop();
    if (!strcmp(c, "status")) return cmd_status(argc >= 3 && !strcmp(argv[2], "--pb"));
    if (!strcmp(c, "log")) {
        int n = 200;
        if (argc >= 4 && !strcmp(argv[2], "-n")) n = atoi(argv[3]);
        return cmd_log(n > 0 ? n : 200);
    }
    if (!strcmp(c, "commit")) {
        if (argc < 3) { usage(); return 2; }
        return cmd_commit(argv[2], has & 8);
    }
    if (!strcmp(c, "finalize")) return cmd_finalize();
    if (!strcmp(c, "rollback")) return cmd_rollback();
    if (!strcmp(c, "uninstall")) return cmd_uninstall(has & 4);
    if (!strcmp(c, "leave-ram")) return cmd_leave_ram();
    if (!strcmp(c, "arm")) return cmd_arm(1);
    if (!strcmp(c, "disarm")) return cmd_arm(0);
    if (!strcmp(c, "safe") && argc >= 3) return cmd_safe(!strcmp(argv[2], "on"));
    if (!strcmp(c, "usb")) return cmd_usb(argc >= 3 ? argv[2] : NULL);
    if (!strcmp(c, "power")) return cmd_power(argc >= 3 ? argv[2] : NULL);
    if (!strcmp(c, "config")) return cmd_config(argc, argv);
    if (!strcmp(c, "journal") && argc >= 3) {
        char msg[400] = "";
        for (int i = 2; i < argc; i++) {
            strncat(msg, argv[i], sizeof msg - strlen(msg) - 2);
            if (i + 1 < argc) strncat(msg, " ", sizeof msg - strlen(msg) - 1);
        }
        tgc_log('I', "journal", "%s", msg);
        return ok();
    }
    if (!strcmp(c, "version")) { printf("{\"ok\":true,\"tgd\":\"%s\",\"sdk\":%d}\n", TG_BUILD_VERSION, TG_SDK); return 0; }
    usage();
    return 2;
}
