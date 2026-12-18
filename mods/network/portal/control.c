// SPDX-License-Identifier: AGPL-3.0-or-later
/* The portal's goggle GUI and control API, on the link's address only: a 4-digit PIN from
 * config/network.conf opens a session cookie (or a session token for webviews that drop cookies);
 * then bounded actions press the goggles' buttons through the input devices (the same events tg dev
 * key writes), start an installed menu app through core.menu's launch request, start or stop Screen
 * Cast, reload the UI or power off, and installed mod settings are read and saved through the
 * shared schema. State is RAM only; nothing is logged with the PIN, and API answers carry no CORS. */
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

static int token_eq(const char *a, const char *b) {
    unsigned char d = 0;
    for (size_t i = 0; i < CONTROL_TOKEN_LEN; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

static int token_valid(const char *t) {
    if (!t || strlen(t) != CONTROL_TOKEN_LEN) return 0;
    for (const char *p = t; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
    return 1;
}

static int cookie_token(const char *header, char out[CONTROL_TOKEN_LEN + 1]) {
    if (!header) return 0;
    const char *p = header;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';') p++;
        if (!*p) break;
        const char *end = strchr(p, ';');
        if (!end) end = p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        if (eq && eq - p == 5 && !strncmp(p, "tgctl", 5)) {
            const char *v = eq + 1;
            while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
            size_t n = (size_t)(end - v);
            if (n == CONTROL_TOKEN_LEN) {
                memcpy(out, v, n);
                out[n] = 0;
                return token_valid(out);
            }
            return 0;
        }
        p = *end ? end + 1 : end;
    }
    return 0;
}

static control_session_t *session_find(control_state_t *s, const struct in_addr *peer, const char *token, long long now) {
    if (!token_valid(token)) return NULL;
    for (int i = 0; i < s->nsessions; i++) {
        control_session_t *x = &s->sessions[i];
        if (!x->token[0]) continue;
        if (x->expires <= now) { x->token[0] = 0; continue; }
        if (same_peer(&x->peer, peer) && token_eq(x->token, token)) return x;
    }
    return NULL;
}

/* The session named by the cookie or, when the webview drops cookies, by the token header. */
static control_session_t *request_session(control_state_t *s, const control_request_t *req, long long now, char token_out[CONTROL_TOKEN_LEN + 1]) {
    char token[CONTROL_TOKEN_LEN + 1];
    if (cookie_token(req->cookie, token)) {
        control_session_t *x = session_find(s, &req->peer, token, now);
        if (x) { if (token_out) memcpy(token_out, x->token, CONTROL_TOKEN_LEN + 1); return x; }
    }
    if (token_valid(req->token_header)) {
        control_session_t *x = session_find(s, &req->peer, req->token_header, now);
        if (x) { if (token_out) memcpy(token_out, x->token, CONTROL_TOKEN_LEN + 1); return x; }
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

static control_session_t *session_new(control_state_t *s, const struct in_addr *peer, long long now) {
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
    x->expires = now + TG_NETWORK_CONTROL_SESSION_MS;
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

static void read_pin(const portal_opts_t *o, char out[16]) {
    copy_to(out, 16, TG_NETWORK_CONTROL_PIN_DEFAULT);
    if (!*o->config) return;
    int fd = open(o->config, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return;
    struct stat st;
    char text[8192];
    ssize_t n = -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0) return;
    text[n] = 0;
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
    int ok = (int)strlen(val) == TG_LIMIT_SETTINGS_PIN_DIGITS;
    for (const char *p = val; ok && *p; p++) ok = *p >= '0' && *p <= '9';
    if (ok) copy_to(out, 16, val);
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

static int api_auth(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now,
                    char token_out[CONTROL_TOKEN_LEN + 1]) {
    if (request_session(s, req, now, token_out)) return 1;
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

static void api_login(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    char fallback[16] = "";
    int want_token = form_value(req->body, req->body_len, "token", fallback, sizeof fallback) && !strcmp(fallback, "1");
    if (req->hosted && !want_token) {
        reply_json(out, "400 Bad Request", "{\"ok\":false,\"error\":\"Token login required\"}");
        return;
    }
    control_attempt_t *a = attempt_slot(s, &req->peer, now, 1);
    if (a && a->until > now) {
        reply_json(out, "429 Too Many Requests", "{\"ok\":false,\"error\":\"Too many attempts\"}");
        return;
    }
    char given[64], stored[16];
    if (!form_value(req->body, req->body_len, "pin", given, sizeof given)) given[0] = 0;
    read_pin(req->o, stored);
    if (!pin_equal(stored, given, strlen(given))) {
        if (a) {
            a->fails++;
            if (a->fails >= TG_NETWORK_CONTROL_FAILS_MAX) a->until = now + TG_NETWORK_CONTROL_LOCK_MS;
        }
        reply_json(out, "401 Unauthorized", "{\"ok\":false,\"error\":\"Not accepted\"}");
        return;
    }
    if (a) { a->fails = 0; a->until = 0; }
    control_session_t *x = session_new(s, &req->peer, now);
    if (!x) {
        reply_json(out, "503 Service Unavailable", "{\"ok\":false,\"error\":\"Unavailable\"}");
        return;
    }
    long long secs = TG_NETWORK_CONTROL_SESSION_MS / 1000;
    if (want_token)
        reply_json(out, "200 OK", "{\"ok\":true,\"token\":\"%s\"}", x->token);
    else
        reply_json(out, "200 OK", "{\"ok\":true}");
    snprintf(out->extra, sizeof out->extra,
             "Set-Cookie: tgctl=%s; HttpOnly; SameSite=Strict; Path=/control; Max-Age=%lld\r\n", x->token, secs);
}

static void api_logout(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    char token[CONTROL_TOKEN_LEN + 1];
    if (request_session(s, req, now, token)) {
        control_session_t *x = session_find(s, &req->peer, token, now);
        if (x) x->token[0] = 0;
    }
    reply_json(out, "200 OK", "{\"ok\":true}");
    snprintf(out->extra, sizeof out->extra,
             "Set-Cookie: tgctl=; HttpOnly; SameSite=Strict; Path=/control; Max-Age=0\r\n");
}

static void api_state(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    if (!api_auth(s, req, out, now, NULL)) return;
    app_entry_t apps[MAX_APPS];
    int n = read_apps(req->o, apps, MAX_APPS);
    out->status = "200 OK";
    out->type = "application/json";
    out->extra[0] = 0;
    size_t at = 0;
    if (!addf(out->body, sizeof out->body, &at, "{\"ok\":true,\"pin_digits\":%d,", TG_LIMIT_SETTINGS_PIN_DIGITS)) goto too_long;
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
    if (!api_auth(s, req, out, now, NULL)) return;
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

static void api_action(control_state_t *s, const control_request_t *req, control_reply_t *out, long long now) {
    if (!api_auth(s, req, out, now, NULL)) return;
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
             "connect-src 'self'; frame-src http://%s:%d; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n",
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

void control_handle(control_state_t *s, const control_request_t *req, control_reply_t *out) {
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
