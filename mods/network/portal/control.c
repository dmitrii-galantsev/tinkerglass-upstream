// SPDX-License-Identifier: AGPL-3.0-or-later
/* The portal's goggle GUI and control API, on the link's address only: a 4-digit PIN from
 * config/network.conf opens a session cookie (or a session token for webviews that drop cookies),
 * and a browser the user asks to remember gets a long-lived token kept hashed in the mod's data dir;
 * then bounded actions press the goggles' buttons through the input devices (the same events tg dev
 * key writes), start an installed menu app through core.menu's launch request, start or stop Screen
 * Cast, reload the UI or power off, and installed mod settings are read and saved through the
 * shared schema. Sessions are RAM only and slide while used; remembered browsers survive a restart.
 * Nothing is logged with the PIN, and API answers carry no CORS beyond the hosted app's. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "control.h"
#include "policy.h"
#include "gui.h"
#include "sha256.h"
#include "tg_request.h"

#define MAX_APPS 32

typedef struct {
    char id[64], label[96];
} app_entry_t;

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void copy_to(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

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

static void reply_json(control_reply_t *out, const char *status, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void reply_json(control_reply_t *out, const char *status, const char *fmt, ...) {
    out->status = status;
    out->type = "application/json";
    out->extra[0] = 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out->body, sizeof out->body, fmt, ap);
    va_end(ap);
    out->len = n < 0 || (size_t)n >= sizeof out->body ? 0 : (size_t)n;
}

/* ---- sessions and attempts --------------------------------------------------------------- */

void control_init(control_state_t *s) { memset(s, 0, sizeof *s); }

static int same_peer(const struct in_addr *a, const struct in_addr *b) { return a->s_addr == b->s_addr; }

static long long session_ms(const portal_opts_t *o) { return o->session_ms > 0 ? o->session_ms : TG_NETWORK_CONTROL_SESSION_MS; }
static long long touch_s(const portal_opts_t *o) { return o->touch_s > 0 ? o->touch_s : TG_NETWORK_CONTROL_DEVICE_TOUCH_S; }

static long long raw_wall_s(void) {
#ifdef TG_PORTAL_HOST_TEST
    const char *path = getenv("TG_PORTAL_WALL_FILE");
    if (path && *path) {
        char text[64], *end = NULL;
        int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd >= 0) {
            ssize_t n = read(fd, text, sizeof text - 1);
            close(fd);
            if (n > 0) {
                text[n] = 0;
                long long v = strtoll(text, &end, 10);
                if (end && *end == '\n') end++;
                if (end && !*end && v >= 0) return v;
            }
        }
    }
#endif
    return (long long)time(NULL);
}

/* Time for remembered browsers runs on the portal's own scale: once the wall clock is trusted, seconds follow
 * CLOCK_MONOTONIC and later jumps of the wall clock are ignored. -1 until then. */
static long long scale_now(const control_state_t *s, long long mono_ms) {
    return s->anchored ? s->anchor_wall_s + (mono_ms - s->anchor_mono_ms) / 1000 : -1;
}

static int token_eq(const char *a, const char *b) {
    unsigned char d = 0;
    for (size_t i = 0; i < CONTROL_TOKEN_LEN; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

static int token_valid(const char *t) {
    if (!t) return 0;
    size_t n = strlen(t);
    if (n != CONTROL_TOKEN_LEN && n != DEVICE_TOKEN_LEN) return 0;
    for (const char *p = t; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
    return 1;
}

/* One cookie per goggles: the legacy name stands alone, a named goggles adds its id, so two goggles that
 * answer to tinkerglass.local do not sign each other out. */
static void cookie_name(const portal_opts_t *o, char out[24]) {
    if (o->id[0]) snprintf(out, 24, "tgctl-%.16s", o->id);
    else copy_to(out, 24, "tgctl");
}

/* Every cookie of that name that holds a token: an old cookie scoped to /control comes first in the
 * header and must not hide the one that works. */
static int cookie_tokens(const char *header, const char *name, char out[4][DEVICE_TOKEN_LEN + 1]) {
    if (!header) return 0;
    size_t nl = strlen(name);
    int found = 0;
    const char *p = header;
    while (*p && found < 4) {
        while (*p == ' ' || *p == '\t' || *p == ';') p++;
        if (!*p) break;
        const char *end = strchr(p, ';');
        if (!end) end = p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        if (eq && (size_t)(eq - p) == nl && !strncmp(p, name, nl)) {
            const char *v = eq + 1;
            while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
            size_t n = (size_t)(end - v);
            if (n == CONTROL_TOKEN_LEN || n == DEVICE_TOKEN_LEN) {
                memcpy(out[found], v, n);
                out[found][n] = 0;
                if (token_valid(out[found])) found++;
            }
        }
        p = *end ? end + 1 : end;
    }
    return found;
}

static control_session_t *session_find(control_state_t *s, const portal_opts_t *o, const struct in_addr *peer, const char *token, long long now, int hosted) {
    if (!token_valid(token) || strlen(token) != CONTROL_TOKEN_LEN) return NULL;
    for (int i = 0; i < s->nsessions; i++) {
        control_session_t *x = &s->sessions[i];
        if (!x->token[0]) continue;
        if (x->expires <= now) { x->token[0] = 0; continue; }
        if (x->hosted == hosted && same_peer(&x->peer, peer) && token_eq(x->token, token)) {
            x->expires = now + session_ms(o);
            return x;
        }
    }
    return NULL;
}

static int random_token(char out[CONTROL_TOKEN_LEN + 1]) {
    unsigned char b[CONTROL_TOKEN_LEN / 2];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t got = 0;
    while (got < sizeof b) {
        ssize_t r = read(fd, b + got, sizeof b - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { close(fd); return -1; }
        got += (size_t)r;
    }
    close(fd);
    static const char HEX[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof b; i++) {
        out[2 * i] = HEX[b[i] >> 4];
        out[2 * i + 1] = HEX[b[i] & 15];
    }
    out[CONTROL_TOKEN_LEN] = 0;
    return 0;
}

static control_session_t *session_new(control_state_t *s, const portal_opts_t *o, const struct in_addr *peer, long long now, int hosted) {
    char token[CONTROL_TOKEN_LEN + 1];
    if (random_token(token) < 0) return NULL;
    int slot = -1;
    for (int i = 0; i < s->nsessions; i++) if (!s->sessions[i].token[0] || s->sessions[i].expires <= now) { slot = i; break; }
    if (slot < 0 && s->nsessions < TG_NETWORK_CONTROL_SESSIONS_MAX) slot = s->nsessions++;
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < s->nsessions; i++)
            if (s->sessions[i].expires < s->sessions[slot].expires) slot = i;
    }
    control_session_t *x = &s->sessions[slot];
    memcpy(x->token, token, sizeof token);
    x->peer = *peer;
    x->expires = now + session_ms(o);
    x->hosted = hosted;
    return x;
}

static control_attempt_t *attempt_slot(control_state_t *s, const struct in_addr *peer, long long now, int create) {
    for (int i = 0; i < s->nattempts; i++) {
        control_attempt_t *a = &s->attempts[i];
        if (!same_peer(&a->peer, peer)) continue;
        if (a->until && now >= a->until) { a->fails = 0; a->until = 0; }
        return a;
    }
    if (!create) return NULL;
    int slot;
    if (s->nattempts < TG_NETWORK_CONTROL_ATTEMPTS_MAX) slot = s->nattempts++;
    else { slot = s->next_attempt; s->next_attempt = (slot + 1) % TG_NETWORK_CONTROL_ATTEMPTS_MAX; }
    control_attempt_t *a = &s->attempts[slot];
    memset(a, 0, sizeof *a);
    a->peer = *peer;
    return a;
}

/* ---- config, forms, CSRF ---------------------------------------------------------------- */

static void sig_from_stat(const struct stat *st, char out[DEVICE_SIG_MAX]) {
    snprintf(out, DEVICE_SIG_MAX, "%lld:%lld:%lld:%lld", (long long)st->st_ino, (long long)st->st_size,
             (long long)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec,
             (long long)st->st_ctim.tv_sec * 1000000000LL + st->st_ctim.tv_nsec);
}

static int same_stat(const struct stat *a, const struct stat *b) {
    return a->st_ino == b->st_ino && a->st_size == b->st_size &&
           a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           a->st_ctim.tv_sec == b->st_ctim.tv_sec && a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

/* PIN and stat from one open file description. Atomic rename gives the old inode consistently; an in-place
 * write that changes metadata during the read is retried. The default PIN keeps the old missing-config rule. */
/* 1 stable snapshot (including the documented default for a small invalid file), 0 missing config,
 * -1 unreadable or unstable. A large file is read only to the bound, but never guessed past it. */
static int read_pin_snapshot(const portal_opts_t *o, char out[16], char sig[DEVICE_SIG_MAX]) {
    copy_to(out, 16, TG_NETWORK_CONTROL_PIN_DEFAULT);
    copy_to(sig, DEVICE_SIG_MAX, "none");
    if (!*o->config) return 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        int fd = open(o->config, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
        if (fd < 0) return errno == ENOENT ? 0 : -1;
        struct stat before, after;
        char text[8192];
        size_t done = 0, want = 0;
        int ok = fstat(fd, &before) == 0 && S_ISREG(before.st_mode) && before.st_size >= 0;
        if (ok && before.st_size == 0) {
            sig_from_stat(&before, sig);
            close(fd);
            return 1;
        }
        if (ok) {
            want = before.st_size < (off_t)sizeof text ? (size_t)before.st_size : sizeof text - 1;
            while (done < want) {
                ssize_t n = read(fd, text + done, want - done);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                done += (size_t)n;
            }
            ok = done == want && fstat(fd, &after) == 0 && same_stat(&before, &after);
        }
        close(fd);
        if (!ok) continue;
        text[done] = 0;
        sig_from_stat(&after, sig);
        const char *key = TG_NETWORK_CONTROL_PIN_KEY;
        size_t kl = strlen(key);
        char val[16] = "";
        for (const char *l = text; l && *l;) {
            if (!strncmp(l, key, kl) && l[kl] == '=') {
                size_t len = strcspn(l + kl + 1, "\r\n");
                if (len < sizeof val) {
                    memcpy(val, l + kl + 1, len);
                    val[len] = 0;
                    break;
                }
            }
            l = strchr(l, '\n');
            if (l) l++;
        }
        int valid = (int)strlen(val) == TG_LIMIT_SETTINGS_PIN_DIGITS;
        for (const char *p = val; valid && *p; p++) valid = *p >= '0' && *p <= '9';
        if (valid) {
            copy_to(out, 16, val);
            return 1;
        }
        return before.st_size > (off_t)done ? -1 : 1;
    }
    return -1;
}

/* Host tests: write a new PIN after the first read, before store_ready sees the generation. */
static void login_race_hook(const portal_opts_t *o) {
#ifdef TG_PORTAL_HOST_TEST
    const char *pin = getenv("TG_PORTAL_LOGIN_RACE_PIN");
    if (!pin || !*pin) return;
    int fd = open(o->config, O_WRONLY | O_TRUNC | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return;
    dprintf(fd, "mode=hotspot\ncontrol_pin=%s\n", pin);
    close(fd);
#else
    (void)o;
#endif
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int form_value(const char *body, size_t len, const char *key, char *out, size_t cap) {
    if (!body || memchr(body, 0, len)) return 0;
    size_t kl = strlen(key);
    for (size_t i = 0; i < len;) {
        size_t end = i;
        while (end < len && body[end] != '&') end++;
        size_t eq = i;
        while (eq < end && body[eq] != '=') eq++;
        if (eq < end && eq - i == kl && !strncmp(body + i, key, kl)) {
            size_t at = 0;
            for (size_t j = eq + 1; j < end;) {
                unsigned char c = (unsigned char)body[j++];
                if (c == '+') c = ' ';
                else if (c == '%') {
                    if (j + 1 >= end) return 0;
                    int hi = hexval((unsigned char)body[j]), lo = hexval((unsigned char)body[j + 1]);
                    if (hi < 0 || lo < 0) return 0;
                    c = (unsigned char)(hi * 16 + lo);
                    j += 2;
                }
                if (at + 1 >= cap) return 0;
                out[at++] = (char)c;
            }
            out[at] = 0;
            return 1;
        }
        i = end < len ? end + 1 : len;
    }
    return 0;
}

static int pin_equal(const char *stored, const char *given, size_t given_len) {
    size_t n = strlen(stored);
    unsigned char d = given_len != n;
    for (size_t i = 0; i < n; i++) {
        unsigned char g = i < given_len ? (unsigned char)given[i] : 0;
        d |= (unsigned char)(g ^ (unsigned char)stored[i]);
    }
    return d == 0;
}

/* Origin is scheme://host[:port], with no path, credentials or query. Accept the link's own
 * address and its mDNS names (legacy tinkerglass.local and tinkerglass-<id>.local), on port 80
 * or the portal's own port: a phone that opened the GUI by name sends that name in Origin. */
static int origin_allowed(const char *origin, const portal_opts_t *o) {
    if (strncmp(origin, "http://", 7) != 0) return 0;
    const char *host = origin + 7;
    if (!*host) return 0;
    const char *colon = strchr(host, ':');
    const char *end = colon ? colon : host + strlen(host);
    if (colon) {
        if (!colon[1]) return 0;
        for (const char *p = colon + 1; *p; p++)
            if (*p < '0' || *p > '9') return 0;
        char *ep = NULL;
        const long port = strtol(colon + 1, &ep, 10);
        if (!ep || *ep || port < 1 || port > 65535) return 0;
        if (port != 80 && port != o->http_port) return 0;
    }
    const size_t n = (size_t)(end - host);
    if (!n || n >= 128) return 0;
    char h[128];
    memcpy(h, host, n);
    h[n] = 0;
    return portal_host_is_address(h, o->address) || portal_host_is_mdns(h);
}

/* ---- actions ---------------------------------------------------------------------------- */

static int write_ev(int fd, int type, int code, int value) {
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = (unsigned short)type;
    ev.code = (unsigned short)code;
    ev.value = value;
    ssize_t w;
    do w = write(fd, &ev, sizeof ev); while (w < 0 && errno == EINTR);
    return w == (ssize_t)sizeof ev ? 0 : -1;
}

int control_press_key(const portal_opts_t *o, const char *name) {
    struct { const char *name, *dev; int code; } keys[] = {
        { "UP", TG_KEY_UP_DEV, TG_KEY_UP_CODE },
        { "DOWN", TG_KEY_DOWN_DEV, TG_KEY_DOWN_CODE },
        { "LEFT", TG_KEY_LEFT_DEV, TG_KEY_LEFT_CODE },
        { "RIGHT", TG_KEY_RIGHT_DEV, TG_KEY_RIGHT_CODE },
        { "OK", TG_KEY_OK_DEV, TG_KEY_OK_CODE },
        { "BACK", TG_KEY_BACK_DEV, TG_KEY_BACK_CODE },
    };
    const int n = (int)(sizeof keys / sizeof keys[0]);
    for (int i = 0; i < n; i++) {
        if (strcmp(name, keys[i].name)) continue;
        char path[320];
        int k = snprintf(path, sizeof path, "%s/%s", o->input_dir, keys[i].dev);
        if (k < 0 || (size_t)k >= sizeof path) return -1;
        int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) return -1;
        /* A host test gives regular files for the input nodes; append there so taps stay separate.
         * Real evdev nodes do not seek. */
        (void)!lseek(fd, 0, SEEK_END);
        int rc = write_ev(fd, EV_KEY, keys[i].code, 1);
        if (rc == 0) rc = write_ev(fd, EV_SYN, SYN_REPORT, 0);
        if (rc == 0) {
            struct timespec ts = { TG_KEY_HOLD_MS / 1000, (long)(TG_KEY_HOLD_MS % 1000) * 1000000L };
            while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
            rc = write_ev(fd, EV_KEY, keys[i].code, 0);
        }
        if (rc == 0) rc = write_ev(fd, EV_SYN, SYN_REPORT, 0);
        int e = errno;
        close(fd);
        errno = e;
        return rc;
    }
    errno = EINVAL;
    return -1;
}

static int read_apps(const portal_opts_t *o, app_entry_t *apps, int max) {
    if (!*o->menu) return 0;
    int fd = open(o->menu, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > 65536) { close(fd); return 0; }
    char *buf = malloc((size_t)st.st_size + 1);
    if (!buf) { close(fd); return 0; }
    size_t used = 0;
    while (used < (size_t)st.st_size) {
        ssize_t r = read(fd, buf + used, (size_t)st.st_size - used);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        used += (size_t)r;
    }
    close(fd);
    buf[used] = 0;
    int n = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line && n < max; line = strtok_r(NULL, "\n", &save)) {
        char *t[9] = { 0 };
        int nf = 0;
        char *p = line;
        while (nf < 9) {
            t[nf++] = p;
            char *tab = strchr(p, '\t');
            if (!tab) break;
            *tab = 0;
            p = tab + 1;
        }
        if (nf < 7 || !t[0][0] || !t[5][0]) continue;
        const char *kind = nf >= 8 ? t[7] : "app";
        if (!strcmp(kind, "hidden") || !strcmp(kind, "toggle")) continue;
        size_t idl = strlen(t[0]);
        int id_ok = idl > 0 && idl < sizeof apps[n].id;
        for (size_t i = 0; id_ok && i < idl; i++) {
            unsigned char c = (unsigned char)t[0][i];
            id_ok = isalnum(c) || c == '.' || c == '_' || c == '-';
        }
        if (!id_ok) continue;
        copy_to(apps[n].id, sizeof apps[n].id, t[0]);
        copy_to(apps[n].label, sizeof apps[n].label, *t[2] ? t[2] : t[0]);
        n++;
    }
    free(buf);
    return n;
}

static int launch_line(const portal_opts_t *o, const char *line) {
    char prefix[512], path[TG_REQUEST_PATH];
    snprintf(prefix, sizeof prefix, "%s/%s", o->run, TG_FILE_LAUNCH);
    size_t len = strlen(line);
    if (!len || len >= 80) { errno = ENAMETOOLONG; return -1; }
    return tg_request_put(prefix, "control", line, len, path, sizeof path);
}

static int launch_app(const portal_opts_t *o, const char *entry) {
    app_entry_t apps[MAX_APPS];
    int n = read_apps(o, apps, MAX_APPS), found = 0;
    for (int i = 0; i < n && !found; i++) found = !strcmp(apps[i].id, entry);
    if (!found) { errno = ENOENT; return -1; }
    char line[80];
    int len = snprintf(line, sizeof line, "%s\n", entry);
    if (len < 0 || (size_t)len >= sizeof line) { errno = ENAMETOOLONG; return -1; }
    return launch_line(o, line);
}

static int write_flag(const portal_opts_t *o, const char *name, const char *text) {
    char path[512], tmp[540];
    int k = snprintf(path, sizeof path, "%s/%s", o->run, name);
    if (k < 0 || (size_t)k >= sizeof path) { errno = ENAMETOOLONG; return -1; }
    snprintf(tmp, sizeof tmp, "%s/.%s.control.%d", o->run, name, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(text);
    ssize_t w;
    do w = write(fd, text, len); while (w < 0 && errno == EINTR);
    int e = errno;
    close(fd);
    if (w != (ssize_t)len) { unlink(tmp); errno = e; return -1; }
    if (rename(tmp, path) < 0) { e = errno; unlink(tmp); errno = e; return -1; }
    return 0;
}

/* ---- API answers ------------------------------------------------------------------------- */

#define COOKIE_ATTRS "HttpOnly; SameSite=Strict; Path=/"
#define COOKIE_LEGACY_CLEAR "Set-Cookie: tgctl=; HttpOnly; SameSite=Strict; Path=/control; Max-Age=0\r\n"

static long long device_cookie_secs(void) { return (long long)TG_NETWORK_CONTROL_DEVICE_DAYS * 86400; }

/* extra: the cookie that carries token, and the 0.5.8 cookie (scoped to /control) put away */
static void set_cookie(const portal_opts_t *o, char *extra, size_t cap, const char *token, long long max_age) {
    char name[24];
    cookie_name(o, name);
    if (max_age > 0)
        snprintf(extra, cap, "Set-Cookie: %s=%s; " COOKIE_ATTRS "; Max-Age=%lld\r\n" COOKIE_LEGACY_CLEAR, name, token, max_age);
    else
        snprintf(extra, cap, "Set-Cookie: %s=%s; " COOKIE_ATTRS "\r\n" COOKIE_LEGACY_CLEAR, name, token);
}

static void clear_cookie(const portal_opts_t *o, char *extra, size_t cap) {
    char name[24];
    cookie_name(o, name);
    snprintf(extra, cap, "Set-Cookie: %s=; " COOKIE_ATTRS "; Max-Age=0\r\n" COOKIE_LEGACY_CLEAR, name);
}

/* A PIN change is a new generation of the store. The config file is the only place the PIN lives, so a change
 * is noticed by its stat first and then by comparing the PIN with the one this process saw last. A process
 * that has not seen the PIN yet cannot tell a PIN change from another setting written while it was not
 * running, and takes the file's change as one. */
static void sessions_follow_pin(control_state_t *s, const char *pin) {
    if (s->session_pin_known && strcmp(pin, s->session_pin)) {
        memset(s->sessions, 0, sizeof s->sessions);
        s->nsessions = 0;
    }
    copy_to(s->session_pin, sizeof s->session_pin, pin);
    s->session_pin_known = 1;
}

static void sessions_check_pin(control_state_t *s, const portal_opts_t *o) {
    char sig[DEVICE_SIG_MAX], pin[16];
    if (read_pin_snapshot(o, pin, sig) >= 0) sessions_follow_pin(s, pin);
}

static int pin_watch(control_state_t *s, const portal_opts_t *o, const char *path) {
    char sig[DEVICE_SIG_MAX], pin[16];
    int rc = read_pin_snapshot(o, pin, sig);
    if (rc >= 0) sessions_follow_pin(s, pin);
    if (s->devices.store_state == DEVICE_STORE_INVALID) return 1;
    if (rc < 0) return 0;
    int same_file = !strcmp(sig, s->devices.conf_sig);
    if (same_file) {
        int changed = s->pin_known && strcmp(pin, s->last_pin);
        copy_to(s->last_pin, sizeof s->last_pin, pin);
        s->pin_known = 1;
        if (changed) devices_new_generation(&s->devices, path, sig);
        return 1;
    }
    int same_pin = s->pin_known && !strcmp(pin, s->last_pin);
    copy_to(s->last_pin, sizeof s->last_pin, pin);
    s->pin_known = 1;
    if (same_pin) devices_set_sig(&s->devices, path, sig);
    else devices_new_generation(&s->devices, path, sig);
    return 1;
}

/* The wall clock is trusted when it is set; when it is earlier than what the store already holds only a
 * use of a browser (or a PIN login) says that this clock, not the store, is the one to follow. */
static void clock_check(control_state_t *s, const char *path, long long mono_ms, int proven) {
    if (s->anchored) return;
    long long raw = raw_wall_s();
    if (raw < TG_NETWORK_CONTROL_CLOCK_FLOOR_S) return;
    if (!proven && raw < devices_newest(&s->devices)) return;
    s->anchored = 1;
    s->anchor_wall_s = raw;
    s->anchor_mono_ms = mono_ms;
    devices_anchor(&s->devices, path, raw, mono_ms);
}

/* The store as this request should see it: current, of this PIN's generation, with idle records gone. */
static int store_ready(control_state_t *s, const portal_opts_t *o, long long mono_ms, int proven, char *path, size_t cap) {
    if (!devices_path(path, cap, o->data)) return 0;
    devices_sync(&s->devices, path);
    if (!pin_watch(s, o, path)) return 0;
    clock_check(s, path, mono_ms, proven);
    devices_gc(&s->devices, path, scale_now(s, mono_ms), TG_NETWORK_CONTROL_DEVICE_DAYS);
    return 1;
}

/* the portal's loop, a few times a second: a PIN written while it runs is seen before the next request */
void control_tick(control_state_t *s, const portal_opts_t *o) {
    char path[400];
    if (!devices_path(path, sizeof path, o->data)) { sessions_check_pin(s, o); return; }
    devices_sync(&s->devices, path);
    pin_watch(s, o, path);
    clock_check(s, path, now_ms(), 0);
}

/* The browser's proof for this request: a PIN session or a remembered browser, by cookie or token header.
 * A remembered browser is looked up in the file each time (it is read again only when it changed) so a
 * removed file or another PIN ends it at once; its idle clock slides and its cookie is renewed. */
static int request_auth(control_state_t *s, const control_request_t *req, long long now, int header_first) {
    s->cur_kind = 0;
    s->cur_id[0] = 0;
    s->cur_token[0] = 0;
    s->renew[0] = 0;
    s->auth_unavailable = 0;
    char cookies[4][DEVICE_TOKEN_LEN + 1], cands[5][DEVICE_TOKEN_LEN + 1];
    char name[24];
    cookie_name(req->o, name);
    int nc = cookie_tokens(req->cookie, name, cookies);
    int have_header = token_valid(req->token_header), n = 0;
    if (header_first && have_header) copy_to(cands[n++], DEVICE_TOKEN_LEN + 1, req->token_header);
    for (int j = 0; j < nc; j++) copy_to(cands[n++], DEVICE_TOKEN_LEN + 1, cookies[j]);
    if (!header_first && have_header) copy_to(cands[n++], DEVICE_TOKEN_LEN + 1, req->token_header);
    char path[400];
    for (int i = 0; i < n; i++)
        if (strlen(cands[i]) == CONTROL_TOKEN_LEN) { sessions_check_pin(s, req->o); break; }
    for (int i = 0; i < n; i++) {
        if (strlen(cands[i]) == CONTROL_TOKEN_LEN) {
            control_session_t *x = session_find(s, req->o, &req->peer, cands[i], now, req->hosted);
            if (!x) continue;
            s->cur_kind = 1;
            copy_to(s->cur_token, sizeof s->cur_token, cands[i]);
            return 1;
        }
        if (!store_ready(s, req->o, now, 0, path, sizeof path)) { s->auth_unavailable = 1; continue; }
        if (s->devices.store_state == DEVICE_STORE_INVALID) { s->auth_unavailable = 1; continue; }
        if (s->devices.store_state == DEVICE_STORE_MISSING) continue;
        int idx = devices_find(&s->devices, cands[i], req->hosted);
        if (idx >= 0 && !s->anchored) {
            /* a browser is in use: the wall clock, if it is set at all, is what counts from here */
            clock_check(s, path, now, 1);
            if (s->anchored) {
                devices_gc(&s->devices, path, scale_now(s, now), TG_NETWORK_CONTROL_DEVICE_DAYS);
                idx = devices_find(&s->devices, cands[i], req->hosted);
            }
        }
        if (idx < 0) continue;
        s->cur_kind = 2;
        copy_to(s->cur_id, sizeof s->cur_id, s->devices.list[idx].id);
        copy_to(s->cur_token, sizeof s->cur_token, cands[i]);
        if (devices_touch(&s->devices, path, idx, scale_now(s, now), now, touch_s(req->o)) > 0) copy_to(s->renew, sizeof s->renew, cands[i]);
        return 1;
    }
    return 0;
}

static int api_auth(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    if (request_auth(s, req, now, 0)) return 1;
    reply_json(out, "401 Unauthorized", "{\"ok\":false,\"error\":\"PIN required\"}");
    return 0;
}

static void csrf_check(const control_request_t *req, control_reply_t *out, int *ok) {
    *ok = 0;
    if (!req->control_header || strcmp(req->control_header, "1")) {
        reply_json(out, "403 Forbidden", "{\"ok\":false,\"error\":\"Forbidden\"}");
        return;
    }
    if (!req->hosted && req->origin && *req->origin && !origin_allowed(req->origin, req->o)) {
        reply_json(out, "403 Forbidden", "{\"ok\":false,\"error\":\"Forbidden\"}");
        return;
    }
    *ok = 1;
}

static void label_from(const control_request_t *req, char out[DEVICE_LABEL_MAX + 1]) {
    char raw[96] = "";
    if (!form_value(req->body, req->body_len, "label", raw, sizeof raw)) raw[0] = 0;
    size_t at = 0;
    for (const unsigned char *p = (const unsigned char *)raw; *p && at < DEVICE_LABEL_MAX; p++)
        if (*p >= 0x20 && *p < 0x7f && !strchr("\"\\<>&'", *p)) out[at++] = (char)*p;
    out[at] = 0;
}

/* Reconcile the PIN and generation before creating anything. The successful snapshot is the login's
 * linearization point; a later config write is revoked by the next watch. */
static int login_pin_current(control_state_t *s, const portal_opts_t *o, const char *given, long long now,
                             int remember, char *path, size_t cap, char out_pin[16], char out_sig[DEVICE_SIG_MAX]) {
    for (int attempt = 0; attempt < 3; attempt++) {
        if (remember && !store_ready(s, o, now, 1, path, cap)) return -1;
        if (remember && s->devices.store_state == DEVICE_STORE_INVALID) return -1;
        char current[16], sig[DEVICE_SIG_MAX];
        if (read_pin_snapshot(o, current, sig) < 0) return 0;
        if (!pin_equal(current, given, strlen(given))) continue;
        if (remember && s->devices.store_state == DEVICE_STORE_OK && strcmp(sig, s->devices.conf_sig)) continue;
        copy_to(out_pin, 16, current);
        copy_to(out_sig, DEVICE_SIG_MAX, sig);
        return 1;
    }
    return 0;
}

static void api_login(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    char fallback[16] = "";
    int want_token = form_value(req->body, req->body_len, "token", fallback, sizeof fallback) && !strcmp(fallback, "1");
    int remember = form_value(req->body, req->body_len, "remember", fallback, sizeof fallback) && !strcmp(fallback, "1");
    if (req->hosted && !want_token) {
        reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Token login required\"}");
        return;
    }
    control_attempt_t *a = attempt_slot(s, &req->peer, now, 1);
    if (a && a->until > now) {
        reply_json(out, "429 Too Many Requests", "{\"ok\":false,\"error\":\"Too many attempts\"}");
        return;
    }
    char given[64], stored[16], current_pin[16], sig[DEVICE_SIG_MAX];
    if (!form_value(req->body, req->body_len, "pin", given, sizeof given)) given[0] = 0;
    if (read_pin_snapshot(req->o, stored, sig) < 0) {
        reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Unavailable\"}");
        return;
    }
    if (!pin_equal(stored, given, strlen(given))) {
        if (a) {
            a->fails++;
            if (a->fails >= TG_NETWORK_CONTROL_FAILS_MAX) a->until = now + TG_NETWORK_CONTROL_LOCK_MS;
        }
        reply_json(out, "401 Unauthorized", "{\"ok\":false,\"error\":\"Not accepted\"}");
        return;
    }
    if (a) { a->fails = 0; a->until = 0; }
    login_race_hook(req->o);
    char token[DEVICE_TOKEN_LEN + 1] = "";
    int remembered = 0;
    char path[400];
    int ready = login_pin_current(s, req->o, given, now, remember, path, sizeof path, current_pin, sig);
    if (ready < 0 && remember) {
        remember = 0;
        ready = login_pin_current(s, req->o, given, now, 0, path, sizeof path, current_pin, sig);
    }
    if (ready <= 0) {
        reply_json(out, "401 Unauthorized", "{\"ok\":false,\"error\":\"Not accepted\"}");
        return;
    }
    if (remember) {
        char label[DEVICE_LABEL_MAX + 1];
        label_from(req, label);
        remembered = devices_add(&s->devices, path, req->hosted, label, scale_now(s, now), now, sig, token) == 0;
        if (remembered) {
            copy_to(s->last_pin, sizeof s->last_pin, current_pin);
            s->pin_known = 1;
        }
    }
    sessions_follow_pin(s, current_pin);
    if (!remembered) {
        control_session_t *x = session_new(s, req->o, &req->peer, now, req->hosted);
        if (!x) {
            reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Unavailable\"}");
            return;
        }
        copy_to(token, sizeof token, x->token);
    }
    if (want_token)
        reply_json(out, "200 OK", "{\"ok\":true,\"token\":\"%s\",\"remembered\":%s,\"days\":%d}", token,
                   remembered ? "true" : "false", remembered ? TG_NETWORK_CONTROL_DEVICE_DAYS : 0);
    else
        reply_json(out, "200 OK", "{\"ok\":true,\"remembered\":%s,\"days\":%d}", remembered ? "true" : "false",
                   remembered ? TG_NETWORK_CONTROL_DEVICE_DAYS : 0);
    set_cookie(req->o, out->extra, sizeof out->extra, token, remembered ? device_cookie_secs() : 0);
}

/* Logging out ends only the credential that proved this request. A remembered browser is forgotten,
 * and a failed revocation stays visible so the browser can retry instead of claiming success. */
static void api_logout(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    char path[400];
    if (s->devices.revoke_pending && devices_path(path, sizeof path, req->o->data)) devices_retry_revocation(&s->devices, path);
    int authenticated = request_auth(s, req, now, 1);
    if (!authenticated && s->auth_unavailable) {
        s->renew[0] = 0;
        reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Cannot check this browser\"}");
        return;
    }
    if (authenticated) {
        if (s->cur_kind == 1) {
            control_session_t *x = session_find(s, req->o, &req->peer, s->cur_token, now, req->hosted);
            if (x) x->token[0] = 0;
        } else if (s->cur_kind == 2) {
            int idx = devices_path(path, sizeof path, req->o->data) ? devices_find(&s->devices, s->cur_token, req->hosted) : -1;
            if (idx < 0 || devices_forget_index(&s->devices, path, idx) != 1) {
                s->renew[0] = 0;
                reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Cannot forget\"}");
                return;
            }
        }
    }
    s->renew[0] = 0;
    reply_json(out, "200 OK", "{\"ok\":true}");
    clear_cookie(req->o, out->extra, sizeof out->extra);
}

static void api_state(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    if (!api_auth(s, req, out, now)) return;
    app_entry_t apps[MAX_APPS];
    int n = read_apps(req->o, apps, MAX_APPS);
    out->status = "200 OK";
    out->type = "application/json";
    out->extra[0] = 0;
    size_t at = 0;
    if (!addf(out->body, sizeof out->body, &at, "{\"ok\":true,\"pin_digits\":%d,\"remembered\":%s,", TG_LIMIT_SETTINGS_PIN_DIGITS,
              s->cur_kind == 2 ? "true" : "false")) goto too_long;
    if (!gui_status_json(req->o, out->body, sizeof out->body, &at)) goto too_long;
    if (!addf(out->body, sizeof out->body, &at, ",\"apps\":[")) goto too_long;
    for (int i = 0; i < n; i++) {
        if (i && !addf(out->body, sizeof out->body, &at, ",")) goto too_long;
        if (!addf(out->body, sizeof out->body, &at, "{\"id\":") || !add_json_string(out->body, sizeof out->body, &at, apps[i].id) ||
            !addf(out->body, sizeof out->body, &at, ",\"label\":") || !add_json_string(out->body, sizeof out->body, &at, apps[i].label) ||
            !addf(out->body, sizeof out->body, &at, "}")) goto too_long;
    }
    if (!addf(out->body, sizeof out->body, &at, "]}")) goto too_long;
    out->len = at;
    return;
too_long:
    reply_json(out, "500 Internal Server Error", "{\"ok\":false,\"error\":\"Too big\"}");
}

static void api_config(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now, int post) {
    if (!api_auth(s, req, out, now)) return;
    if (!post) {
        out->status = "200 OK";
        out->type = "application/json";
        out->extra[0] = 0;
        size_t len = 0;
        if (!gui_config_json(req->o, out->body, sizeof out->body, &len, req->hosted)) {
            reply_json(out, "500 Internal Server Error", "{\"ok\":false,\"error\":\"Too big\"}");
            return;
        }
        out->len = len;
        return;
    }
    gui_cfg_result_t res;
    gui_config_set(req->o, req->body, req->body_len, req->hosted, &res);
    out->status = res.status == 200 ? "200 OK" : res.status == 400 ? "400 Bad Request" :
                  res.status == 403 ? "403 Forbidden" : res.status == 404 ? "404 Not Found" :
                  res.status == 503 ? "503 Service Unavailable" : "500 Internal Server Error";
    out->type = "application/json";
    out->extra[0] = 0;
    size_t at = 0;
    if (res.status != 200) {
        if (!addf(out->body, sizeof out->body, &at, "{\"ok\":false,\"error\":") ||
            !add_json_string(out->body, sizeof out->body, &at, res.error[0] ? res.error : "Not saved") ||
            !addf(out->body, sizeof out->body, &at, "}")) goto too_long;
        out->len = at;
        return;
    }
    if (!addf(out->body, sizeof out->body, &at, "{\"ok\":true,\"reload_needed\":%s,\"reloading\":%s,\"changed\":[",
              res.reload_needed ? "true" : "false", res.reloading ? "true" : "false")) goto too_long;
    for (int i = 0; i < res.changed && i < 32; i++) {
        if (i && !addf(out->body, sizeof out->body, &at, ",")) goto too_long;
        if (!add_json_string(out->body, sizeof out->body, &at, res.changed_keys[i])) goto too_long;
    }
    if (!addf(out->body, sizeof out->body, &at, "]}")) goto too_long;
    out->len = at;
    return;
too_long:
    reply_json(out, "500 Internal Server Error", "{\"ok\":false,\"error\":\"Too big\"}");
}

static int hash_equal(const char *a, const char *b) {
    unsigned char diff = 0;
    for (int i = 0; i < 64; i++) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}

static void set_revoke_retry(control_state_t *s, const control_request_t *req, long long now) {
    s->revoke_retry_valid = 0;
    if (s->cur_kind != 1 && s->cur_kind != 2) return;
    size_t len = s->cur_kind == 1 ? CONTROL_TOKEN_LEN : DEVICE_TOKEN_LEN;
    sha256_hex(s->cur_token, len, s->revoke_retry_hash);
    s->revoke_retry_kind = s->cur_kind;
    s->revoke_retry_peer = req->peer;
    s->revoke_retry_epoch = s->devices.epoch;
    s->revoke_retry_expires_ms = now + session_ms(req->o);
    s->revoke_retry_valid = 1;
}

static int revoke_retry_matches(control_state_t *s, const control_request_t *req, long long now) {
    if (!s->revoke_retry_valid) return 0;
    if (now >= s->revoke_retry_expires_ms) {
        s->revoke_retry_valid = 0;
        return 0;
    }
    if (req->hosted) return 0;
    if (s->revoke_retry_kind == 1) {
        if (!same_peer(&s->revoke_retry_peer, &req->peer)) return 0;
        /* A PIN session stays valid after Forget all. A later enrollment or generation is a new operation,
         * not a retry. A remembered credential was revoked, so its old receipt cannot be mistaken for one. */
        if (s->revoke_retry_epoch != s->devices.epoch) {
            s->revoke_retry_valid = 0;
            return 0;
        }
    }
    size_t len = s->revoke_retry_kind == 1 ? CONTROL_TOKEN_LEN : DEVICE_TOKEN_LEN;
    char name[24], cookies[4][DEVICE_TOKEN_LEN + 1], cands[5][DEVICE_TOKEN_LEN + 1], hash[65];
    cookie_name(req->o, name);
    int nc = cookie_tokens(req->cookie, name, cookies), n = 0;
    if (token_valid(req->token_header) && strlen(req->token_header) == len)
        copy_to(cands[n++], DEVICE_TOKEN_LEN + 1, req->token_header);
    for (int j = 0; j < nc; j++) copy_to(cands[n++], DEVICE_TOKEN_LEN + 1, cookies[j]);
    for (int i = 0; i < n; i++) {
        if (strlen(cands[i]) != len) continue;
        sha256_hex(cands[i], len, hash);
        if (hash_equal(hash, s->revoke_retry_hash)) return 1;
    }
    return 0;
}

static void api_devices(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now, int post) {
    if (post && !req->hosted) {
        char which[DEVICE_ID_LEN + 8];
        if (form_value(req->body, req->body_len, "revoke", which, sizeof which) && !strcmp(which, "all")) {
            if (s->devices.revoke_pending) {
                /* A pending operation may be finished by its original credential or another authenticated
                 * local session. An unrelated or absent credential gets no success response. */
                /* A helper may finish the operation without replacing the original caller's receipt. */
                if (!revoke_retry_matches(s, req, now) && !api_auth(s, req, out, now)) return;
                char path[400];
                if (!devices_path(path, sizeof path, req->o->data)) {
                    reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Not available\"}");
                    return;
                }
                devices_retry_revocation(&s->devices, path);
                if (s->devices.revoke_pending) {
                    reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Cannot forget\"}");
                    return;
                }
                reply_json(out, "200 OK", "{\"ok\":true,\"removed\":1}");
                clear_cookie(req->o, out->extra, sizeof out->extra);
                return;
            }
            if (revoke_retry_matches(s, req, now)) {
                reply_json(out, "200 OK", "{\"ok\":true,\"removed\":0}");
                clear_cookie(req->o, out->extra, sizeof out->extra);
                return;
            }
        }
    }
    if (!api_auth(s, req, out, now)) return;
    if (req->hosted) {
        reply_json(out, "403 Forbidden", "{\"ok\":false,\"error\":\"Forbidden\"}");
        return;
    }
    char path[400];
    if (!devices_path(path, sizeof path, req->o->data)) {
        reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Not available\"}");
        return;
    }
    if (!store_ready(s, req->o, now, 0, path, sizeof path) || !s->devices.floor_valid) {
        reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Not available\"}");
        return;
    }
    long long wall = scale_now(s, now);
    if (post) {
        char which[DEVICE_ID_LEN + 8];
        if (!form_value(req->body, req->body_len, "revoke", which, sizeof which)) {
            reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Bad request\"}");
            return;
        }
        if (s->devices.store_state == DEVICE_STORE_INVALID && strcmp(which, "all")) {
            reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Not available\"}");
            return;
        }
        if (!strcmp(which, "all")) s->revoke_retry_valid = 0;
        int rc = !strcmp(which, "all") ? devices_forget_all(&s->devices, path) : devices_forget_id(&s->devices, path, which);
        if (rc < 0) {
            /* Only a failed operation needs a receipt; an immediate success must not suppress a later Forget all. */
            if (!strcmp(which, "all") && s->devices.revoke_pending) set_revoke_retry(s, req, now);
            reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Cannot forget\"}");
            return;
        }
        reply_json(out, "200 OK", "{\"ok\":true,\"removed\":%d}", rc);
        if (!strcmp(which, "all") || (s->cur_kind == 2 && !strcmp(which, s->cur_id)))
            clear_cookie(req->o, out->extra, sizeof out->extra);
        return;
    }
    if (s->devices.store_state == DEVICE_STORE_INVALID) {
        reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Not available\"}");
        return;
    }
    out->status = "200 OK";
    out->type = "application/json";
    out->extra[0] = 0;
    size_t at = 0;
    if (!addf(out->body, sizeof out->body, &at, "{\"ok\":true,\"days\":%d,\"max\":%d,\"devices\":[", TG_NETWORK_CONTROL_DEVICE_DAYS,
              TG_NETWORK_CONTROL_DEVICES_MAX)) goto too_long;
    for (int i = 0; i < s->devices.n; i++) {
        const device_t *d = &s->devices.list[i];
        long long ago = wall >= 0 && d->last_used > 0 && wall >= d->last_used ? wall - d->last_used : -1;
        if (i && !addf(out->body, sizeof out->body, &at, ",")) goto too_long;
        if (!addf(out->body, sizeof out->body, &at, "{\"id\":\"%s\",\"label\":", d->id) ||
            !add_json_string(out->body, sizeof out->body, &at, d->label) ||
            !addf(out->body, sizeof out->body, &at, ",\"hosted\":%s,\"current\":%s,\"idle_s\":%lld}", d->hosted ? "true" : "false",
                  s->cur_kind == 2 && !strcmp(d->id, s->cur_id) ? "true" : "false", ago)) goto too_long;
    }
    if (!addf(out->body, sizeof out->body, &at, "]}")) goto too_long;
    out->len = at;
    return;
too_long:
    reply_json(out, "500 Internal Server Error", "{\"ok\":false,\"error\":\"Too big\"}");
}

static void api_action(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    if (!api_auth(s, req, out, now)) return;
    char action[24], key[16], entry[64], state[16], mode[16];
    if (!form_value(req->body, req->body_len, "action", action, sizeof action)) {
        reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Bad action\"}");
        return;
    }
    if (req->hosted && strcmp(action, "key") && strcmp(action, "launch") && strcmp(action, "screencast")) {
        reply_json(out, "403 Forbidden", "{\"ok\":false,\"error\":\"Forbidden\"}");
        return;
    }
    if (!strcmp(action, "key")) {
        if (!form_value(req->body, req->body_len, "key", key, sizeof key) ||
            (strcmp(key, "UP") && strcmp(key, "DOWN") && strcmp(key, "LEFT") && strcmp(key, "RIGHT") && strcmp(key, "OK") && strcmp(key, "BACK"))) {
            reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Bad key\"}");
            return;
        }
        if (control_press_key(req->o, key) < 0) {
            reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Keys are not available\"}");
            return;
        }
        reply_json(out, "200 OK", "{\"ok\":true}");
        return;
    }
    if (!strcmp(action, "launch")) {
        if (!form_value(req->body, req->body_len, "entry", entry, sizeof entry)) {
            reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"No app\"}");
            return;
        }
        if (launch_app(req->o, entry) < 0) {
            reply_json(out, "404 Not Found", "{\"ok\":false,\"error\":\"No such app\"}");
            return;
        }
        reply_json(out, "200 OK", "{\"ok\":true}");
        return;
    }
    if (!strcmp(action, "reload")) {
        if (write_flag(req->o, TG_FILE_RELOAD_REQ, "control\n") < 0) {
            reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Cannot reload\"}");
            return;
        }
        reply_json(out, "200 OK", "{\"ok\":true}");
        return;
    }
    if (!strcmp(action, "screencast")) {
        if (!form_value(req->body, req->body_len, "state", state, sizeof state) ||
            (strcmp(state, "on") && strcmp(state, "off"))) {
            reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Bad Screen Cast state\"}");
            return;
        }
        if (!gui_menu_has_mod(req->o, TG_NETWORK_GUI_SCREENCAST_MOD)) {
            reply_json(out, "404 Not Found", "{\"ok\":false,\"error\":\"Screen Cast is not installed\"}");
            return;
        }
        const char *line = !strcmp(state, "on") ? TG_NETWORK_GUI_SCREENCAST_MOD " --network\n" : TG_NETWORK_GUI_SCREENCAST_MOD " --stop\n";
        if (launch_line(req->o, line) < 0) {
            reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Cannot request Screen Cast\"}");
            return;
        }
        reply_json(out, "200 OK", "{\"ok\":true}");
        return;
    }
    if (!strcmp(action, "power")) {
        if (!form_value(req->body, req->body_len, "mode", mode, sizeof mode) || (strcmp(mode, "off") && strcmp(mode, "reboot"))) {
            reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Bad power mode\"}");
            return;
        }
        if (write_flag(req->o, TG_FILE_POWER_REQ, !strcmp(mode, "off") ? "off\n" : "reboot\n") < 0) {
            reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Cannot request power\"}");
            return;
        }
        reply_json(out, "200 OK", "{\"ok\":true}");
        return;
    }
    reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Unknown action\"}");
}

/* ---- the page ---------------------------------------------------------------------------- */

static int read_regular(const char *path, control_reply_t *out) {
    if (!path || !*path) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || (size_t)st.st_size >= sizeof out->body) {
        close(fd);
        return -1;
    }
    size_t used = 0;
    while (used < (size_t)st.st_size) {
        ssize_t r = read(fd, out->body + used, (size_t)st.st_size - used);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        used += (size_t)r;
    }
    close(fd);
    if (used != (size_t)st.st_size) return -1;
    out->len = used;
    return 0;
}

static int read_gui(const portal_opts_t *o, control_reply_t *out) {
    return read_regular(o->gui, out);
}

/* Icons and the manifest live next to gui.html in the same installed asset directory. */
static int read_gui_asset(const portal_opts_t *o, const char *name, control_reply_t *out) {
    if (!*o->gui) return -1;
    const char *slash = strrchr(o->gui, '/');
    size_t dlen = slash ? (size_t)(slash - o->gui + 1) : 0;
    size_t nlen = strlen(name);
    char path[512];
    if (dlen + nlen >= sizeof path) return -1;
    memcpy(path, o->gui, dlen);
    memcpy(path + dlen, name, nlen + 1);
    return read_regular(path, out);
}

static int serve_gui(const control_request_t *req, control_reply_t *out) {
    out->status = "200 OK";
    out->type = "text/html; charset=utf-8";
    if (read_gui(req->o, out) < 0) {
        reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"GUI is not installed\"}");
        return 0;
    }
    int port = gui_screencast_http_port(req->o);
    snprintf(out->extra, sizeof out->extra,
             "X-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
             "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
             "connect-src 'self'; img-src 'self'; frame-src http://%s:%d; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n",
             req->o->address, port);
    return 1;
}

static const char GUI_MANIFEST[] =
    "{\"name\":\"Tinkerglass\",\"short_name\":\"Tinkerglass\","
    "\"description\":\"Control DJI Goggles 3 from a phone or PC\","
    "\"start_url\":\"/gui\",\"scope\":\"/\",\"display\":\"standalone\","
    "\"background_color\":\"#0b1416\",\"theme_color\":\"#0b1416\","
    "\"icons\":["
    "{\"src\":\"/gui/icon-192.png\",\"sizes\":\"192x192\",\"type\":\"image/png\",\"purpose\":\"any\"},"
    "{\"src\":\"/gui/icon-512.png\",\"sizes\":\"512x512\",\"type\":\"image/png\",\"purpose\":\"any\"},"
    "{\"src\":\"/gui/maskable-512.png\",\"sizes\":\"512x512\",\"type\":\"image/png\",\"purpose\":\"maskable\"}"
    "]}";

static void serve_manifest(control_reply_t *out) {
    out->status = "200 OK";
    out->type = "application/manifest+json";
    memcpy(out->body, GUI_MANIFEST, sizeof GUI_MANIFEST - 1);
    out->len = sizeof GUI_MANIFEST - 1;
    snprintf(out->extra, sizeof out->extra,
             "X-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n");
}

static void serve_gui_asset(const control_request_t *req, control_reply_t *out, const char *name) {
    out->status = "200 OK";
    out->type = "image/png";
    if (read_gui_asset(req->o, name, out) < 0) {
        reply_json(out, "404 Not Found", "{\"ok\":false,\"error\":\"Not found\"}");
        return;
    }
    out->extra[0] = 0;
}

static void control_dispatch(control_state_t *s, const control_request_t *req, control_reply_t *out) {
    memset(out, 0, sizeof *out);
    char path[128];
    size_t plen = strcspn(req->target ? req->target : "", "?#");
    if (plen >= sizeof path) plen = sizeof path - 1;
    memcpy(path, req->target ? req->target : "", plen);
    path[plen] = 0;
    long long now = now_ms();
    if (!strcmp(path, "/control") || !strcmp(path, "/control/") || !strcmp(path, "/gui") || !strcmp(path, "/gui/")) {
        if (strcmp(req->method, "GET")) { reply_json(out, "405 Method Not Allowed", "{\"ok\":false,\"error\":\"Method\"}"); return; }
        serve_gui(req, out);
        return;
    }
    if (!strcmp(path, "/gui/manifest.webmanifest") || !strcmp(path, "/control/manifest.webmanifest")) {
        if (strcmp(req->method, "GET")) { reply_json(out, "405 Method Not Allowed", "{\"ok\":false,\"error\":\"Method\"}"); return; }
        serve_manifest(out);
        return;
    }
    static const char *const gui_icons[][2] = {
        { "/gui/icon-192.png", "icon-192.png" }, { "/control/icon-192.png", "icon-192.png" },
        { "/gui/icon-512.png", "icon-512.png" }, { "/control/icon-512.png", "icon-512.png" },
        { "/gui/maskable-512.png", "maskable-512.png" }, { "/control/maskable-512.png", "maskable-512.png" },
    };
    for (size_t i = 0; i < sizeof gui_icons / sizeof gui_icons[0]; i++) {
        if (!strcmp(path, gui_icons[i][0])) {
            if (strcmp(req->method, "GET")) { reply_json(out, "405 Method Not Allowed", "{\"ok\":false,\"error\":\"Method\"}"); return; }
            serve_gui_asset(req, out, gui_icons[i][1]);
            return;
        }
    }
    if (strncmp(path, "/control/api/", 13)) {
        reply_json(out, "404 Not Found", "{\"ok\":false,\"error\":\"Not found\"}");
        return;
    }
    int post = !strcmp(req->method, "POST");
    if (post && req->declared_length > TG_NETWORK_CONTROL_BODY_MAX) {
        reply_json(out, "413 Payload Too Large", "{\"ok\":false,\"error\":\"Too large\"}");
        return;
    }
    if (post && req->declared_length > 0 && req->body_len != (size_t)req->declared_length) {
        reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Short body\"}");
        return;
    }
    const char *sub = path + 13;
    if (!strcmp(sub, "state")) {
        if (post) { reply_json(out, "405 Method Not Allowed", "{\"ok\":false,\"error\":\"Method\"}"); return; }
        api_state(s, req, out, now);
        return;
    }
    if (!strcmp(sub, "config")) {
        if (!post) { api_config(s, req, out, now, 0); return; }
        int csrf_ok = 0;
        csrf_check(req, out, &csrf_ok);
        if (!csrf_ok) return;
        api_config(s, req, out, now, 1);
        return;
    }
    if (!strcmp(sub, "devices")) {
        if (!post) { api_devices(s, req, out, now, 0); return; }
        int csrf_ok = 0;
        csrf_check(req, out, &csrf_ok);
        if (!csrf_ok) return;
        api_devices(s, req, out, now, 1);
        return;
    }
    if (!strcmp(sub, "login") || !strcmp(sub, "logout") || !strcmp(sub, "action")) {
        if (!post) { reply_json(out, "405 Method Not Allowed", "{\"ok\":false,\"error\":\"Method\"}"); return; }
        int csrf_ok = 0;
        csrf_check(req, out, &csrf_ok);
        if (!csrf_ok) return;
        if (!strcmp(sub, "login")) api_login(s, req, out, now);
        else if (!strcmp(sub, "logout")) api_logout(s, req, out, now);
        else api_action(s, req, out, now);
        return;
    }
    reply_json(out, "404 Not Found", "{\"ok\":false,\"error\":\"Not found\"}");
}

void control_handle(control_state_t *s, const control_request_t *req, control_reply_t *out) {
    s->cur_kind = 0;
    s->cur_id[0] = 0;
    s->cur_token[0] = 0;
    s->renew[0] = 0;
    s->auth_unavailable = 0;
    control_dispatch(s, req, out);
    /* a remembered browser that was just renewed gets its cookie's lifetime renewed with it */
    if (s->renew[0] && !req->hosted && !out->extra[0]) set_cookie(req->o, out->extra, sizeof out->extra, s->renew, device_cookie_secs());
    s->renew[0] = 0;
}
