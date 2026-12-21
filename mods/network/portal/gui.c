// SPDX-License-Identifier: AGPL-3.0-or-later
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gui.h"
#include "tg_contract.h"
#include "tg_network_contract.h"

#define GUI_MODS_MAX 24
#define GUI_FIELDS_MAX 32
#define GUI_WHEN_MAX 4
#define GUI_SCHEMA_MAX 65536
#define GUI_CONF_MAX 8192
#define GUI_STR 96

typedef struct {
    char type[8], key[40], label[64], def[GUI_STR], opts[512], unit[8];
    int min, max, step, live, secret, nwhen;
    char when_key[GUI_WHEN_MAX][40], when_vals[GUI_WHEN_MAX][256];
} gui_field_t;

typedef struct {
    char id[40], name[64], cfg[GUI_CONF_MAX];
    gui_field_t f[GUI_FIELDS_MAX];
    int nf;
} gui_mod_t;

static char g_schema[GUI_SCHEMA_MAX];
static char g_conf[GUI_CONF_MAX];
static gui_mod_t g_mod;

static int addf(char *buf, size_t cap, size_t *at, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static int addf(char *buf, size_t cap, size_t *at, const char *fmt, ...) {
    if (*at >= cap) return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *at, cap - *at, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *at) { *at = cap; return 0; }
    *at += (size_t)n;
    return 1;
}

static int add_json_string(char *buf, size_t cap, size_t *at, const char *s) {
    if (!addf(buf, cap, at, "\"")) return 0;
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        if (*p == '"' || *p == '\\') { if (!addf(buf, cap, at, "\\%c", *p)) return 0; }
        else if (*p == '\n') { if (!addf(buf, cap, at, "\\n")) return 0; }
        else if (*p == '\r') { if (!addf(buf, cap, at, "\\r")) return 0; }
        else if (*p == '\t') { if (!addf(buf, cap, at, "\\t")) return 0; }
        else if (*p < 0x20 || *p == 0x7f) { if (!addf(buf, cap, at, "\\u%04x", *p)) return 0; }
        else if (*p < 0x80) { if (!addf(buf, cap, at, "%c", *p)) return 0; }
        else {
            int len = *p >= 0xc2 && *p <= 0xdf ? 2 : *p >= 0xe0 && *p <= 0xef ? 3 : *p >= 0xf0 && *p <= 0xf4 ? 4 : 0;
            int ok = len > 0;
            for (int i = 1; ok && i < len; i++) ok = p[i] >= 0x80 && p[i] <= 0xbf;
            if (ok && len == 3 && *p == 0xe0 && p[1] < 0xa0) ok = 0;
            if (ok && len == 3 && *p == 0xed && p[1] >= 0xa0) ok = 0;
            if (ok && len == 4 && *p == 0xf0 && p[1] < 0x90) ok = 0;
            if (ok && len == 4 && *p == 0xf4 && p[1] >= 0x90) ok = 0;
            if (!ok) { if (!addf(buf, cap, at, "\\ufffd")) return 0; continue; }
            for (int i = 0; i < len; i++) if (!addf(buf, cap, at, "%c", p[i])) return 0;
            p += len - 1;
        }
    }
    return addf(buf, cap, at, "\"");
}

static void copy_to(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* first line key=value; 1 found */
static int conf_get(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *l = text; l && *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') {
            size_t len = strcspn(l + kl + 1, "\r\n");
            if (len >= n) len = n - 1;
            memcpy(out, l + kl + 1, len);
            out[len] = 0;
            return 1;
        }
        l = strchr(l, '\n');
        if (l) l++;
    }
    return 0;
}

static int read_regular(const char *path, char *buf, size_t cap, size_t max_size) {
    if (!path || !*path) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || (size_t)st.st_size > max_size) { close(fd); errno = EINVAL; return -1; }
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t r = read(fd, buf + used, cap - 1 - used);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { close(fd); return -1; }
        if (r == 0) break;
        used += (size_t)r;
    }
    close(fd);
    buf[used] = 0;
    return (int)used;
}

static void config_dir(const portal_opts_t *o, char *out, size_t n) {
    if (*o->config) {
        copy_to(out, n, o->config);
        char *slash = strrchr(out, '/');
        if (slash) {
            if (slash == out) slash[1] = 0;
            else *slash = 0;
            return;
        }
    }
    copy_to(out, n, TG_PATH_CONFIG);
}

static int mod_path(const portal_opts_t *o, const char *mod, char *out, size_t n) {
    char dir[320];
    config_dir(o, dir, sizeof dir);
    return snprintf(out, n, "%s/%s.conf", dir, mod) < (int)n ? 0 : -1;
}

/* ---- status ------------------------------------------------------------------------------- */

static unsigned long long proc_start_at(const char *root, long pid) {
    char p[360], b[1024];
    snprintf(p, sizeof p, "%s/proc/%ld/stat", root && *root ? root : "", pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t r = read(fd, b, sizeof b - 1);
    close(fd);
    if (r <= 0) return 0;
    b[r] = 0;
    char *s = strrchr(b, ')');
    if (!s || s[1] != ' ' || s[2] == 'Z' || s[2] == 'X' || s[2] == 'x') return 0;
    s++;
    for (int field = 3; field < 22; field++) {
        s = strchr(s + 1, ' ');
        if (!s) return 0;
    }
    return strtoull(s, NULL, 10);
}

static int battery_read(const portal_opts_t *o, int *soc, int *charging, int *temp_c10) {
    if (!*o->system_log) return 0;
    int fd = open(o->system_log, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) { close(fd); return 0; }
    long n = (long)st.st_size;
    long take = n > 65536 ? 65536 : n;
    char *buf = take > 0 ? malloc((size_t)take + 1) : NULL;
    int found = 0;
    if (buf && lseek(fd, n - take, SEEK_SET) == n - take) {
        ssize_t got = read(fd, buf, (size_t)take);
        if (got > 0) {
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
    close(fd);
    return found;
}

int gui_screencast_http_port(const portal_opts_t *o) {
    int http_port = TG_NETWORK_GUI_SCREENCAST_DEFAULT_HTTP_PORT;
    char cdir[320], path[512], text[2048];
    config_dir(o, cdir, sizeof cdir);
    snprintf(path, sizeof path, "%s/%s.conf", cdir, TG_NETWORK_GUI_SCREENCAST_MOD);
    if (read_regular(path, text, sizeof text, 8192) > 0) {
        char port[16];
        if (conf_get(text, "http_port", port, sizeof port)) {
            char *end = NULL;
            long v = strtol(port, &end, 10);
            if (end && *end == 0 && v >= 1 && v <= 65535) http_port = (int)v;
        }
    }
    return http_port;
}

static void screencast_status(const portal_opts_t *o, char *value, size_t vn, char *detail, size_t dn, char *tone, size_t tn,
                              int *running, int *network, int *http_port) {
    *running = *network = 0;
    value[0] = detail[0] = tone[0] = 0;
    *http_port = gui_screencast_http_port(o);
    char path[512], text[2048];
    snprintf(path, sizeof path, "%s/%s", o->run, TG_NETWORK_GUI_SCREENCAST_STATUS);
    if (read_regular(path, text, sizeof text, 2048) <= 0) return;
    char pid_s[24], start_s[32];
    if (!conf_get(text, "pid", pid_s, sizeof pid_s) || !conf_get(text, "start", start_s, sizeof start_s)) return;
    long pid = strtol(pid_s, NULL, 10);
    unsigned long long start = strtoull(start_s, NULL, 10);
    if (pid <= 1 || !start || proc_start_at(o->root, pid) != start) return;
    *running = 1;
    conf_get(text, "value", value, vn);
    conf_get(text, "detail", detail, dn);
    conf_get(text, "tone", tone, tn);
    *network = strstr(value, "LAN") != NULL;
}

/* The platform version running now, from its index ("tinkerglass-index <format>", then "version <v>"),
 * not the compiled-in TG_BUILD_VERSION: that would make the portal's archive change with every platform build. */
static void running_version(const portal_opts_t *o, char *out, size_t n) {
    snprintf(out, n, "%s", "unknown");
    char head[512];
    int fd = o->index[0] ? open(o->index, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) return;
    ssize_t len = read(fd, head, sizeof head - 1);
    close(fd);
    if (len <= 0) return;
    head[len] = 0;
    char fmt[24], v[64];
    int used = 0;
    if (sscanf(head, "tinkerglass-index %23s\nversion %63[A-Za-z0-9._+-]%n", fmt, v, &used) != 2 || atoi(fmt) != TG_INDEX_FORMAT ||
        (head[used] != '\n' && head[used] != 0))
        return;
    snprintf(out, n, "%s", v);
}

int gui_status_json(const portal_opts_t *o, char *buf, size_t cap, size_t *at) {
    char version[64];
    running_version(o, version, sizeof version);
    if (!addf(buf, cap, at, "\"version\":") || !add_json_string(buf, cap, at, version)) return 0;
    if (!addf(buf, cap, at, ",\"id\":") || !add_json_string(buf, cap, at, o->id) ||
        !addf(buf, cap, at, ",\"hostname\":") || !add_json_string(buf, cap, at, o->hostname)) return 0;
    int soc = 0, charging = 0, temp = 0;
    if (battery_read(o, &soc, &charging, &temp)) {
        if (!addf(buf, cap, at, ",\"battery\":{\"soc\":%d,\"charging\":%s,\"temp_c10\":%d}", soc, charging ? "true" : "false", temp)) return 0;
    } else if (!addf(buf, cap, at, ",\"battery\":null")) return 0;
    char npath[512], text[2048], state[24] = "", mode[16] = "", address[32] = "", ssid[64] = "", portal[16] = "", band[16] = "", country[4] = "";
    snprintf(npath, sizeof npath, "%s/%s/%s", o->run, TG_NETWORK_MOD, TG_NETWORK_STATE_FILE);
    if (read_regular(npath, text, sizeof text, 2048) > 0) {
        conf_get(text, "state", state, sizeof state);
        conf_get(text, "mode", mode, sizeof mode);
        conf_get(text, "address", address, sizeof address);
        conf_get(text, "ssid", ssid, sizeof ssid);
        conf_get(text, "portal", portal, sizeof portal);
        conf_get(text, "band", band, sizeof band);
        conf_get(text, "country", country, sizeof country);
    }
    int up = !strcmp(state, "up");
    if (!addf(buf, cap, at, ",\"network\":{\"up\":%s,\"mode\":", up ? "true" : "false") ||
        !add_json_string(buf, cap, at, mode) || !addf(buf, cap, at, ",\"address\":") || !add_json_string(buf, cap, at, address) ||
        !addf(buf, cap, at, ",\"ssid\":") || !add_json_string(buf, cap, at, ssid) ||
        !addf(buf, cap, at, ",\"portal\":\"%s\",\"band\":", portal) || !add_json_string(buf, cap, at, band) ||
        !addf(buf, cap, at, ",\"country\":") || !add_json_string(buf, cap, at, country) || !addf(buf, cap, at, "}")) return 0;
    char sval[64], sdetail[160], stone[16];
    int running = 0, net = 0, http_port = 0;
    screencast_status(o, sval, sizeof sval, sdetail, sizeof sdetail, stone, sizeof stone, &running, &net, &http_port);
    if (!addf(buf, cap, at, ",\"screencast\":{\"running\":%s,\"network\":%s,\"value\":", running ? "true" : "false", net ? "true" : "false") ||
        !add_json_string(buf, cap, at, sval) || !addf(buf, cap, at, ",\"detail\":") || !add_json_string(buf, cap, at, sdetail) ||
        !addf(buf, cap, at, ",\"tone\":") || !add_json_string(buf, cap, at, stone) ||
        !addf(buf, cap, at, ",\"http_port\":%d}", http_port)) return 0;
    return 1;
}

int gui_menu_has_mod(const portal_opts_t *o, const char *mod) {
    char text[65536];
    if (read_regular(o->menu, text, sizeof text, 65536) <= 0) return 0;
    size_t ml = strlen(mod);
    for (const char *l = text; l && *l;) {
        if (!strncmp(l, mod, ml) && l[ml] == '.') {
            const char *nl = strchr(l, '\n');
            size_t len = nl ? (size_t)(nl - l) : strlen(l);
            char line[1024];
            if (len < sizeof line) {
                memcpy(line, l, len); line[len] = 0;
                char *t[9] = { 0 };
                int nf = 0;
                char *p = line;
                while (nf < 9) {
                    t[nf++] = p;
                    char *tab = strchr(p, '\t');
                    if (!tab) break;
                    *tab = 0; p = tab + 1;
                }
                const char *kind = nf >= 8 ? t[7] : "app";
                if (strcmp(kind, "hidden")) return 1;
            }
        }
        l = strchr(l, '\n');
        if (l) l++;
    }
    return 0;
}

/* ---- settings schema ---------------------------------------------------------------------- */

static int split_tabs(char *line, char **t, int max) {
    int n = 0;
    char *p = line;
    while (n < max) {
        t[n++] = p;
        char *tab = strchr(p, '\t');
        if (!tab) break;
        *tab = 0;
        p = tab + 1;
    }
    return n;
}

static gui_field_t *field_find(gui_mod_t *m, const char *key) {
    for (int i = 0; i < m->nf; i++) if (!strcmp(m->f[i].key, key)) return &m->f[i];
    return NULL;
}

static void field_parse(gui_mod_t *m, char **t, int n) {
    if (m->nf >= GUI_FIELDS_MAX) return;
    const char *type = t[0];
    int is_enum = !strcmp(type, "enum"), is_int = !strcmp(type, "int");
    if (!is_enum && !is_int && strcmp(type, "bool") && strcmp(type, "string") && strcmp(type, "pin")) return;
    if (n < 5 || (is_enum && n < 6) || (is_int && n < 6)) return;
    gui_field_t *f = &m->f[m->nf];
    memset(f, 0, sizeof *f);
    copy_to(f->type, sizeof f->type, type);
    copy_to(f->key, sizeof f->key, t[2]);
    copy_to(f->def, sizeof f->def, t[3]);
    copy_to(f->label, sizeof f->label, t[4]);
    if (is_enum) copy_to(f->opts, sizeof f->opts, t[5]);
    if (is_int) {
        char *o[4] = { 0 };
        int k = 0;
        char *p = t[5];
        while (k < 4) {
            o[k++] = p;
            char *bar = strchr(p, '|');
            if (!bar) break;
            *bar = 0; p = bar + 1;
        }
        if (k >= 3) {
            f->min = atoi(o[0]); f->max = atoi(o[1]); f->step = atoi(o[2]) > 0 ? atoi(o[2]) : 1;
            if (k == 4) copy_to(f->unit, sizeof f->unit, o[3]);
        }
    }
    m->nf++;
}

static int opt_match(const char *opts, const char *v) {
    const char *p = opts;
    for (;;) {
        const char *bar = strchr(p, '|');
        size_t len = bar ? (size_t)(bar - p) : strlen(p);
        if (strlen(v) == len && !strncmp(p, v, len)) return 1;
        if (!bar) return 0;
        p = bar + 1;
    }
}

static void effective_value(const gui_field_t *f, const char *cfg, char *out, size_t n) {
    char v[GUI_STR];
    int have = conf_get(cfg, f->key, v, sizeof v);
    if (!strcmp(f->type, "bool")) {
        if (have && (!strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "on"))) { copy_to(out, n, "1"); return; }
        if (have && (!strcmp(v, "0") || !strcmp(v, "false") || !strcmp(v, "off"))) { copy_to(out, n, "0"); return; }
        copy_to(out, n, f->def);
    } else if (!strcmp(f->type, "int")) {
        if (have && *v) {
            char *end = NULL;
            errno = 0;
            long x = strtol(v, &end, 10);
            if (!errno && end && *end == 0) {
                if (x < f->min) x = f->min;
                if (x > f->max) x = f->max;
                snprintf(out, n, "%ld", x);
                return;
            }
        }
        copy_to(out, n, f->def);
    } else if (!strcmp(f->type, "enum")) {
        if (have && opt_match(f->opts, v)) copy_to(out, n, v);
        else copy_to(out, n, f->def);
    } else if (!strcmp(f->type, "pin")) {
        int ok = have && (int)strlen(v) == TG_LIMIT_SETTINGS_PIN_DIGITS;
        for (const char *p = v; ok && *p; p++) ok = *p >= '0' && *p <= '9';
        copy_to(out, n, ok ? v : f->def);
    } else {
        copy_to(out, n, have ? v : f->def);
    }
}

static int emit_field_json(const gui_field_t *f, const char *cfg, char *buf, size_t cap, size_t *at) {
    if (!addf(buf, cap, at, "{\"key\":") || !add_json_string(buf, cap, at, f->key) ||
        !addf(buf, cap, at, ",\"type\":") || !add_json_string(buf, cap, at, f->type) ||
        !addf(buf, cap, at, ",\"label\":") || !add_json_string(buf, cap, at, f->label) ||
        !addf(buf, cap, at, ",\"live\":%s", f->live ? "true" : "false")) return 0;
    int secret = f->secret || !strcmp(f->type, "pin");
    if (secret && !addf(buf, cap, at, ",\"secret\":true")) return 0;
    if (!strcmp(f->type, "pin")) {
        if (!addf(buf, cap, at, ",\"digits\":%d", TG_LIMIT_SETTINGS_PIN_DIGITS)) return 0;
    } else if (!strcmp(f->type, "enum")) {
        if (!addf(buf, cap, at, ",\"options\":[")) return 0;
        const char *p = f->opts;
        int first = 1;
        for (;;) {
            const char *bar = strchr(p, '|');
            char opt[128];
            size_t len = bar ? (size_t)(bar - p) : strlen(p);
            if (len >= sizeof opt) len = sizeof opt - 1;
            memcpy(opt, p, len); opt[len] = 0;
            if (!first && !addf(buf, cap, at, ",")) return 0;
            first = 0;
            if (!add_json_string(buf, cap, at, opt)) return 0;
            if (!bar) break;
            p = bar + 1;
        }
        if (!addf(buf, cap, at, "]")) return 0;
    } else if (!strcmp(f->type, "int")) {
        if (!addf(buf, cap, at, ",\"min\":%d,\"max\":%d,\"step\":%d", f->min, f->max, f->step)) return 0;
        if (*f->unit && (!addf(buf, cap, at, ",\"unit\":") || !add_json_string(buf, cap, at, f->unit))) return 0;
    }
    if (secret) {
        if (!strcmp(f->type, "string")) {
            char eff[GUI_STR];
            effective_value(f, cfg, eff, sizeof eff);
            if (!addf(buf, cap, at, ",\"set\":%s", *eff ? "true" : "false")) return 0;
        }
    } else {
        char eff[GUI_STR];
        effective_value(f, cfg, eff, sizeof eff);
        if (!addf(buf, cap, at, ",\"value\":") || !add_json_string(buf, cap, at, eff)) return 0;
    }
    if (f->nwhen) {
        if (!addf(buf, cap, at, ",\"when\":{")) return 0;
        for (int i = 0; i < f->nwhen; i++) {
            if (i && !addf(buf, cap, at, ",")) return 0;
            if (!add_json_string(buf, cap, at, f->when_key[i]) || !addf(buf, cap, at, ":[")) return 0;
            const char *p = f->when_vals[i];
            int first = 1;
            for (;;) {
                const char *bar = strchr(p, '|');
                char val[128];
                size_t len = bar ? (size_t)(bar - p) : strlen(p);
                if (len >= sizeof val) len = sizeof val - 1;
                memcpy(val, p, len); val[len] = 0;
                if (!first && !addf(buf, cap, at, ",")) return 0;
                first = 0;
                if (!add_json_string(buf, cap, at, val)) return 0;
                if (!bar) break;
                p = bar + 1;
            }
            if (!addf(buf, cap, at, "]")) return 0;
        }
        if (!addf(buf, cap, at, "}")) return 0;
    }
    return addf(buf, cap, at, "}");
}

/* Hosted responses omit Network entirely: even its non-secret fields can be credentials. The local GUI keeps the full schema. */
int gui_config_json(const portal_opts_t *o, char *buf, size_t cap, size_t *len, int hosted) {
    int n = read_regular(o->settings, g_schema, sizeof g_schema, GUI_SCHEMA_MAX);
    size_t at = 0;
    if (!addf(buf, cap, &at, "{\"ok\":true,\"pin_digits\":%d,\"mods\":[", TG_LIMIT_SETTINGS_PIN_DIGITS)) return 0;
    if (n > 0) {
        int have = 0, first_mod = 1;
        char *save = NULL;
        for (char *line = strtok_r(g_schema, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *t[8] = { 0 };
            int nf = split_tabs(line, t, 8);
            if (!strcmp(t[0], "mod") && nf >= 3) {
                if (have && g_mod.nf && !(hosted && !strcmp(g_mod.id, TG_NETWORK_MOD))) {
                    char cpath[512];
                    if (mod_path(o, g_mod.id, cpath, sizeof cpath) == 0) {
                        if (read_regular(cpath, g_conf, sizeof g_conf, GUI_CONF_MAX) < 0) g_conf[0] = 0;
                    } else g_conf[0] = 0;
                    if (!first_mod && !addf(buf, cap, &at, ",")) { *len = 0; return 0; }
                    first_mod = 0;
                    if (!addf(buf, cap, &at, "{\"id\":") || !add_json_string(buf, cap, &at, g_mod.id) ||
                        !addf(buf, cap, &at, ",\"name\":") || !add_json_string(buf, cap, &at, g_mod.name) ||
                        !addf(buf, cap, &at, ",\"fields\":[")) { *len = 0; return 0; }
                    int first = 1;
                    for (int i = 0; i < g_mod.nf; i++) {
                        if (!first && !addf(buf, cap, &at, ",")) { *len = 0; return 0; }
                        first = 0;
                        if (!emit_field_json(&g_mod.f[i], g_conf, buf, cap, &at)) { *len = 0; return 0; }
                    }
                    if (!addf(buf, cap, &at, "]}")) { *len = 0; return 0; }
                }
                memset(&g_mod, 0, sizeof g_mod);
                copy_to(g_mod.id, sizeof g_mod.id, t[1]);
                copy_to(g_mod.name, sizeof g_mod.name, t[2]);
                have = 1;
                continue;
            }
            if (!have || nf < 2 || strcmp(t[1], g_mod.id)) continue;
            if (!strcmp(t[0], "live") && nf >= 3) {
                gui_field_t *f = field_find(&g_mod, t[2]);
                if (f) f->live = 1;
            } else if (!strcmp(t[0], "secret") && nf >= 3) {
                gui_field_t *f = field_find(&g_mod, t[2]);
                if (f) f->secret = 1;
            } else if (!strcmp(t[0], "when") && nf >= 5) {
                gui_field_t *f = field_find(&g_mod, t[2]);
                if (f && f->nwhen < GUI_WHEN_MAX) {
                    copy_to(f->when_key[f->nwhen], sizeof f->when_key[0], t[3]);
                    copy_to(f->when_vals[f->nwhen], sizeof f->when_vals[0], t[4]);
                    f->nwhen++;
                }
            } else if (nf >= 5) {
                field_parse(&g_mod, t, nf);
            }
        }
        if (have && g_mod.nf && !(hosted && !strcmp(g_mod.id, TG_NETWORK_MOD))) {
            char cpath[512];
            if (mod_path(o, g_mod.id, cpath, sizeof cpath) == 0) {
                if (read_regular(cpath, g_conf, sizeof g_conf, GUI_CONF_MAX) < 0) g_conf[0] = 0;
            } else g_conf[0] = 0;
            if (!first_mod && !addf(buf, cap, &at, ",")) { *len = 0; return 0; }
            if (!addf(buf, cap, &at, "{\"id\":") || !add_json_string(buf, cap, &at, g_mod.id) ||
                !addf(buf, cap, &at, ",\"name\":") || !add_json_string(buf, cap, &at, g_mod.name) ||
                !addf(buf, cap, &at, ",\"fields\":[")) { *len = 0; return 0; }
            int first = 1;
            for (int i = 0; i < g_mod.nf; i++) {
                if (!first && !addf(buf, cap, &at, ",")) { *len = 0; return 0; }
                first = 0;
                if (!emit_field_json(&g_mod.f[i], g_conf, buf, cap, &at)) { *len = 0; return 0; }
            }
            if (!addf(buf, cap, &at, "]}")) { *len = 0; return 0; }
        }
    }
    if (!addf(buf, cap, &at, "]}")) return 0;
    *len = at;
    return 1;
}

/* ---- config writes ------------------------------------------------------------------------ */

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int form_next(const char *body, size_t len, size_t *pos, char *key, size_t kn, char *val, size_t vn) {
    if (!body || *pos >= len) return 0;
    size_t i = *pos, end = i;
    while (end < len && body[end] != '&') end++;
    size_t eq = i;
    while (eq < end && body[eq] != '=') eq++;
    size_t at = 0;
    for (size_t j = i; j < eq; j++) {
        if (at + 1 >= kn) return -1;
        key[at++] = body[j];
    }
    key[at] = 0;
    at = 0;
    if (eq < end) {
        for (size_t j = eq + 1; j < end;) {
            unsigned char c = (unsigned char)body[j++];
            if (c == '+') c = ' ';
            else if (c == '%') {
                if (j + 1 >= end) return -1;
                int hi = hexval((unsigned char)body[j]), lo = hexval((unsigned char)body[j + 1]);
                if (hi < 0 || lo < 0) return -1;
                c = (unsigned char)(hi * 16 + lo);
                j += 2;
            }
            if (at + 1 >= vn) return -1;
            val[at++] = (char)c;
        }
    }
    val[at] = 0;
    *pos = end < len ? end + 1 : len;
    return 1;
}

static int mod_token_ok(const char *s) {
    size_t n = strlen(s);
    if (n < 1 || n > 31) return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) return 0;
    return 1;
}

static int schema_load_mod(const portal_opts_t *o, const char *mod) {
    int n = read_regular(o->settings, g_schema, sizeof g_schema, GUI_SCHEMA_MAX);
    memset(&g_mod, 0, sizeof g_mod);
    if (n <= 0) return 0;
    int have = 0;
    char *save = NULL;
    for (char *line = strtok_r(g_schema, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *t[8] = { 0 };
        int nf = split_tabs(line, t, 8);
        if (!strcmp(t[0], "mod") && nf >= 3) {
            if (have) break;
            if (!strcmp(t[1], mod)) {
                have = 1;
                copy_to(g_mod.id, sizeof g_mod.id, t[1]);
                copy_to(g_mod.name, sizeof g_mod.name, t[2]);
            }
            continue;
        }
        if (!have || nf < 2 || strcmp(t[1], mod)) continue;
        if (!strcmp(t[0], "live") && nf >= 3) {
            gui_field_t *f = field_find(&g_mod, t[2]);
            if (f) f->live = 1;
        } else if (!strcmp(t[0], "secret") && nf >= 3) {
            gui_field_t *f = field_find(&g_mod, t[2]);
            if (f) f->secret = 1;
        } else if (!strcmp(t[0], "when") && nf >= 5) {
            gui_field_t *f = field_find(&g_mod, t[2]);
            if (f && f->nwhen < GUI_WHEN_MAX) {
                copy_to(f->when_key[f->nwhen], sizeof f->when_key[0], t[3]);
                copy_to(f->when_vals[f->nwhen], sizeof f->when_vals[0], t[4]);
                f->nwhen++;
            }
        } else if (nf >= 5) {
            field_parse(&g_mod, t, nf);
        }
    }
    return have && g_mod.nf > 0;
}

static int normalize_field(const gui_field_t *f, const char *in, char *out, size_t n) {
    if (!strcmp(f->type, "bool")) {
        if (!strcmp(in, "1") || !strcmp(in, "true") || !strcmp(in, "on")) { copy_to(out, n, "1"); return 0; }
        if (!strcmp(in, "0") || !strcmp(in, "false") || !strcmp(in, "off")) { copy_to(out, n, "0"); return 0; }
        return -1;
    }
    if (!strcmp(f->type, "enum")) {
        if (!opt_match(f->opts, in)) return -1;
        copy_to(out, n, in);
        return 0;
    }
    if (!strcmp(f->type, "int")) {
        if (!*in) return -1;
        char *end = NULL;
        errno = 0;
        long x = strtol(in, &end, 10);
        if (errno || !end || *end) return -1;
        if (x < f->min) x = f->min;
        if (x > f->max) x = f->max;
        snprintf(out, n, "%ld", x);
        return 0;
    }
    if (!strcmp(f->type, "pin")) {
        size_t l = strlen(in);
        if (l != (size_t)TG_LIMIT_SETTINGS_PIN_DIGITS) return -1;
        for (const char *p = in; *p; p++) if (*p < '0' || *p > '9') return -1;
        copy_to(out, n, in);
        return 0;
    }
    size_t k = 0;
    for (const char *p = in; *p && k + 1 < n; p++) out[k++] = *p == '\n' || *p == '\r' ? ' ' : *p;
    out[k] = 0;
    return 0;
}

static int fsync_dir(const char *dir) {
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    int r = fsync(fd);
    close(fd);
    return r;
}

static int write_config_file(const char *path, const char *dir, const char *mod, const char *text, size_t len) {
    char tmp[640];
    snprintf(tmp, sizeof tmp, "%s/.%s.conf.tmp.%d", dir, mod, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return -1;
    size_t at = 0;
    while (at < len) {
        ssize_t w = write(fd, text + at, len - at);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { int e = errno; close(fd); unlink(tmp); errno = e; return -1; }
        at += (size_t)w;
    }
    int rc = fsync(fd) == 0 ? 0 : -1;
    if (rc == 0 && fchmod(fd, 0644) < 0) rc = -1;
    int e = errno;
    if (close(fd) < 0 && rc == 0) { rc = -1; e = errno; }
    if (rc == 0 && rename(tmp, path) < 0) { rc = -1; e = errno; }
    if (rc < 0) unlink(tmp);
    if (rc == 0) fsync_dir(dir);
    errno = e;
    return rc;
}

static int write_flag_file(const portal_opts_t *o, const char *name, const char *text) {
    char path[512], tmp[560];
    int k = snprintf(path, sizeof path, "%s/%s", o->run, name);
    if (k < 0 || (size_t)k >= sizeof path) { errno = ENAMETOOLONG; return -1; }
    snprintf(tmp, sizeof tmp, "%s/.%s.gui.%d", o->run, name, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(text), at = 0;
    while (at < len) {
        ssize_t w = write(fd, text + at, len - at);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { int e = errno; close(fd); unlink(tmp); errno = e; return -1; }
        at += (size_t)w;
    }
    int rc = close(fd) < 0 ? -1 : 0;
    if (rc == 0 && rename(tmp, path) < 0) rc = -1;
    if (rc < 0) unlink(tmp);
    return rc;
}

typedef struct { char key[40], val[GUI_STR]; } cfg_kv_t;

/* Fields the hosted web app may not write: every secret value and PIN in any mod, and every
 * setting of the Network mod itself (its manifest's string/pin fields hold the Wi-Fi credentials
 * and control PIN, the rest the hotspot, portal and security choices). */
static int hosted_write_denied(const gui_mod_t *m, const gui_field_t *f) {
    if (f->secret || !strcmp(f->type, "pin")) return 1;
    return !strcmp(m->id, TG_NETWORK_MOD);
}

void gui_config_set(const portal_opts_t *o, const char *body, size_t len, int hosted, gui_cfg_result_t *res) {
    memset(res, 0, sizeof *res);
    res->status = 400;
    copy_to(res->error, sizeof res->error, "Bad settings");
    if (!body || memchr(body, 0, len)) return;
    char mod[40] = "", apply[16] = "";
    cfg_kv_t updates[GUI_FIELDS_MAX];
    int nup = 0;
    size_t pos = 0;
    char key[64], val[256];
    int r;
    while ((r = form_next(body, len, &pos, key, sizeof key, val, sizeof val)) > 0) {
        if (!strcmp(key, "mod")) copy_to(mod, sizeof mod, val);
        else if (!strcmp(key, "apply")) copy_to(apply, sizeof apply, val);
        else {
            if (nup >= GUI_FIELDS_MAX || strlen(key) >= sizeof updates[nup].key) { res->status = 400; copy_to(res->error, sizeof res->error, "Too many settings"); return; }
            if (strcmp(key, "mod") && strcmp(key, "apply")) {
                copy_to(updates[nup].key, sizeof updates[nup].key, key);
                copy_to(updates[nup].val, sizeof updates[nup].val, val);
                nup++;
            }
        }
    }
    if (r < 0) { res->status = 400; copy_to(res->error, sizeof res->error, "Bad form"); return; }
    if (!mod_token_ok(mod)) { res->status = 400; copy_to(res->error, sizeof res->error, "Bad mod"); return; }
    if (!schema_load_mod(o, mod)) { res->status = 404; copy_to(res->error, sizeof res->error, "No such mod"); return; }
    char path[512], dir[320];
    config_dir(o, dir, sizeof dir);
    if (mod_path(o, mod, path, sizeof path) < 0) { res->status = 500; copy_to(res->error, sizeof res->error, "Path too long"); return; }
    g_conf[0] = 0;
    if (read_regular(path, g_conf, sizeof g_conf, GUI_CONF_MAX) < 0 && errno != ENOENT) {
        res->status = 500; copy_to(res->error, sizeof res->error, "Cannot read settings"); return;
    }
    for (int i = 0; i < nup; i++) {
        gui_field_t *f = field_find(&g_mod, updates[i].key);
        if (!f) { res->status = 400; copy_to(res->error, sizeof res->error, "Unknown setting"); return; }
        if (hosted && hosted_write_denied(&g_mod, f)) {
            res->status = 403;
            snprintf(res->error, sizeof res->error, "Setting %s is not allowed from the web app", f->key);
            return;
        }
        char norm[GUI_STR];
        if (normalize_field(f, updates[i].val, norm, sizeof norm) < 0) {
            res->status = 400;
            if (!strcmp(f->type, "pin")) snprintf(res->error, sizeof res->error, "PIN must be %d digits", TG_LIMIT_SETTINGS_PIN_DIGITS);
            else snprintf(res->error, sizeof res->error, "Bad value for %s", f->key);
            return;
        }
        char old[GUI_STR];
        int had = conf_get(g_conf, updates[i].key, old, sizeof old);
        if (!f->live && strcmp(had ? old : f->def, norm)) res->reload_needed = 1;
        copy_to(updates[i].val, sizeof updates[i].val, norm);
    }
    if (nup == 0) {
        res->status = 200;
        res->error[0] = 0;
        return;
    }
    int apply_changes = !strcmp(apply, "1") || !strcmp(apply, "true") || !strcmp(apply, "on");
    if (hosted && res->reload_needed && apply_changes) {
        res->status = 403;
        copy_to(res->error, sizeof res->error, "Reload is not allowed from the web app");
        return;
    }
    char lockp[512];
    snprintf(lockp, sizeof lockp, "%s/.lock", dir);
    int lock = open(lockp, O_RDONLY | O_CREAT | O_CLOEXEC, 0644);
    if (lock >= 0) flock(lock, LOCK_EX);
    g_conf[0] = 0;
    if (read_regular(path, g_conf, sizeof g_conf, GUI_CONF_MAX) < 0 && errno != ENOENT) {
        if (lock >= 0) close(lock);
        res->status = 500; copy_to(res->error, sizeof res->error, "Cannot read settings"); return;
    }
    cfg_kv_t merged[GUI_FIELDS_MAX];
    int nm = 0;
    for (int i = 0; i < nup; i++) {
        int at = -1;
        for (int j = 0; j < nm; j++) if (!strcmp(merged[j].key, updates[i].key)) at = j;
        if (at < 0 && nm < GUI_FIELDS_MAX) {
            at = nm++;
            copy_to(merged[at].key, sizeof merged[at].key, updates[i].key);
            copy_to(merged[at].val, sizeof merged[at].val, updates[i].val);
        } else if (at >= 0) copy_to(merged[at].val, sizeof merged[at].val, updates[i].val);
    }
    int done[GUI_FIELDS_MAX] = { 0 };
    char out[GUI_CONF_MAX];
    size_t olen = 0;
    char *line = g_conf;
    while (line && *line && olen < sizeof out) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        int mine = -1;
        for (int i = 0; i < nm; i++) {
            size_t kl = strlen(merged[i].key);
            if (!strncmp(line, merged[i].key, kl) && line[kl] == '=') mine = i;
        }
        if (mine < 0) {
            if (*line) {
                int k = snprintf(out + olen, sizeof out - olen, "%s\n", line);
                if (k > 0 && (size_t)k < sizeof out - olen) olen += (size_t)k; else break;
            }
        } else if (!done[mine]++) {
            int k = snprintf(out + olen, sizeof out - olen, "%s=%s\n", merged[mine].key, merged[mine].val);
            if (k > 0 && (size_t)k < sizeof out - olen) olen += (size_t)k; else break;
        }
        line = nl ? nl + 1 : NULL;
    }
    for (int i = 0; i < nm && olen < sizeof out; i++) {
        if (done[i]) continue;
        int k = snprintf(out + olen, sizeof out - olen, "%s=%s\n", merged[i].key, merged[i].val);
        if (k > 0 && (size_t)k < sizeof out - olen) olen += (size_t)k; else break;
    }
    int wrc = olen < sizeof out ? write_config_file(path, dir, mod, out, olen) : -1;
    if (lock >= 0) close(lock);
    if (wrc < 0) { res->status = 500; copy_to(res->error, sizeof res->error, "Cannot write settings"); return; }
    res->changed = nm;
    for (int i = 0; i < nm && i < 32; i++) copy_to(res->changed_keys[i], sizeof res->changed_keys[i], merged[i].key);
    if (res->reload_needed && apply_changes) {
        if (write_flag_file(o, TG_FILE_RELOAD_REQ, "gui\n") < 0) {
            res->status = 503; copy_to(res->error, sizeof res->error, "Saved, but cannot reload"); return;
        }
        res->reloading = 1;
    }
    res->status = 200;
    res->error[0] = 0;
}
