// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "fox.h"
#include "control.h"
#include "tg_contract.h"

#define FOX_ACK_MS 1200
#define FOX_STATE_MAX 65536

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void copy_to(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static long long parse_ll(const char *s) {
    char *end = NULL;
    errno = 0;
    long long v = strtoll(s ? s : "", &end, 10);
    return end && end != s && !errno ? v : 0;
}

static int read_regular(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || (size_t)st.st_size >= cap) { close(fd); errno = EINVAL; return -1; }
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

static int make_path(const char *base, const char *sub, char *out, size_t n) {
    int k = snprintf(out, n, "%s/%s", base, sub);
    return k >= 0 && (size_t)k < n ? 0 : -1;
}

/* ---- the UI state request token ----------------------------------------------------------- */

void fox_init(fox_state_t *f) { memset(f, 0, sizeof *f); }

static int new_token(char out[FOX_TOKEN_MAX]) {
    unsigned char b[8];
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
    memcpy(out, "web-", 4);
    for (size_t i = 0; i < sizeof b; i++) {
        out[4 + 2 * i] = HEX[b[i] >> 4];
        out[4 + 2 * i + 1] = HEX[b[i] & 15];
    }
    out[4 + 2 * sizeof b] = 0;
    return 0;
}

int fox_touch(const portal_opts_t *o, fox_state_t *f, long long now) {
    if (!f->have_token) {
        if (new_token(f->token) < 0) return -1;
        f->have_token = 1;
    }
    char req[512], state[512], cur[128];
    if (make_path(o->run, TG_FILE_UI_STATE_REQ, req, sizeof req) < 0) return -1;
    if (make_path(o->run, TG_FILE_UI_STATE, state, sizeof state) < 0) return -1;
    (void)state;
    int same = 0;
    int n = read_regular(req, cur, sizeof cur);
    if (n > 0) {
        while (n > 0 && (cur[n - 1] == '\n' || cur[n - 1] == '\r' || cur[n - 1] == ' ')) cur[--n] = 0;
        same = !strcmp(cur, f->token);
    }
    if (!same) {
        char tmp[600];
        snprintf(tmp, sizeof tmp, "%s/.ui.state.req.web.%d", o->run, (int)getpid());
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (fd < 0) return -1;
        char line[FOX_TOKEN_MAX + 2];
        int ln = snprintf(line, sizeof line, "%s\n", f->token);
        ssize_t w = ln > 0 ? write(fd, line, (size_t)ln) : -1;
        int ok = w == ln && close(fd) == 0;
        if (!ok || rename(tmp, req) < 0) { unlink(tmp); return -1; }
    }
    if (utimensat(AT_FDCWD, req, NULL, 0) < 0) return -1;
    f->last_req_ms = now;
    return 0;
}

void fox_release(const portal_opts_t *o, fox_state_t *f) {
    if (!f->have_token) return;
    char req[512], state[512], cur[128];
    if (make_path(o->run, TG_FILE_UI_STATE_REQ, req, sizeof req) == 0 &&
        make_path(o->run, TG_FILE_UI_STATE, state, sizeof state) == 0) {
        int n = read_regular(req, cur, sizeof cur);
        if (n > 0) {
            while (n > 0 && (cur[n - 1] == '\n' || cur[n - 1] == '\r' || cur[n - 1] == ' ')) cur[--n] = 0;
            if (!strcmp(cur, f->token)) { unlink(req); unlink(state); }
        }
    }
    f->token[0] = 0;
    f->have_token = 0;
    f->last_req_ms = 0;
}

void fox_tick(const portal_opts_t *o, fox_state_t *f, long long now) {
    if (f->have_token && f->last_req_ms && now - f->last_req_ms > FOX_IDLE_MS) fox_release(o, f);
}

/* ---- /proc liveness ----------------------------------------------------------------------- */

static int proc_alive(const portal_opts_t *o, int pid) {
    if (pid <= 1) return 0;
    char p[360], b[512];
    snprintf(p, sizeof p, "%s/proc/%d/stat", o->root, pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t r = read(fd, b, sizeof b - 1);
    close(fd);
    if (r <= 0) return 0;
    b[r] = 0;
    char *s = strrchr(b, ')');
    return s && s[1] == ' ' && s[2] != 'Z' && s[2] != 'X' && s[2] != 'x';
}

static unsigned long long proc_start_at(const portal_opts_t *o, int pid) {
    if (pid <= 1) return 0;
    char p[360], b[1024];
    snprintf(p, sizeof p, "%s/proc/%d/stat", o->root, pid);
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

/* ---- ui.state parsing --------------------------------------------------------------------- */

static int split_tabs(char *line, char **f, int nfmax) {
    int nf = 0;
    char *p = line;
    while (nf < nfmax) {
        f[nf++] = p;
        char *tab = strchr(p, '\t');
        if (!tab) break;
        *tab = 0;
        p = tab + 1;
    }
    return nf;
}

static fox_row_t *row_by_index(fox_snapshot_t *s, int idx) {
    for (int i = 0; i < s->nrows; i++) if (s->rows[i].index == idx) return &s->rows[i];
    return NULL;
}

static void field_set(fox_snapshot_t *s, const char *key, const char *val) {
    if (!key || !*key) return;
    for (int i = 0; i < s->nfields; i++)
        if (!strcmp(s->fields[i].key, key)) { copy_to(s->fields[i].value, sizeof s->fields[i].value, val); return; }
    if (s->nfields >= FOX_FIELDS_MAX) return;
    fox_field_t *f = &s->fields[s->nfields++];
    copy_to(f->key, sizeof f->key, key);
    copy_to(f->value, sizeof f->value, val);
}

static int parse_state_text(const char *text, fox_snapshot_t *s) {
    memset(s, 0, sizeof *s);
    char *buf = strdup(text ? text : "");
    if (!buf) return -1;
    int seen = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t ll = strlen(line);
        while (ll > 0 && line[ll - 1] == '\r') line[--ll] = 0;
        char *f[9] = { 0 };
        int nf = split_tabs(line, f, 9);
        if (nf < 1) continue;
        const char *tag = f[0];
        if (!strcmp(tag, "tgui")) seen = 1;
        else if (!strcmp(tag, "req") && nf >= 2) copy_to(s->req, sizeof s->req, f[1]);
        else if (!strcmp(tag, "seq") && nf >= 2) s->seq = (int)parse_ll(f[1]);
        else if (!strcmp(tag, "pid") && nf >= 2) s->pid = (int)parse_ll(f[1]);
        else if (!strcmp(tag, "app") && nf >= 2) copy_to(s->app, sizeof s->app, f[1]);
        else if (!strcmp(tag, "open") && nf >= 2) s->open = (int)parse_ll(f[1]) != 0;
        else if (!strcmp(tag, "keys") && nf >= 2) s->keys = (int)parse_ll(f[1]);
        else if (!strcmp(tag, "dropped") && nf >= 2) s->dropped = (int)parse_ll(f[1]);
        else if (!strcmp(tag, "screen") && nf >= 2) copy_to(s->screen, sizeof s->screen, f[1]);
        else if (!strcmp(tag, "title") && nf >= 2) copy_to(s->title, sizeof s->title, f[1]);
        else if (!strcmp(tag, "note") && nf >= 2) {
            copy_to(s->note, sizeof s->note, f[1]);
            s->note_failed = nf >= 3 && parse_ll(f[2]) != 0;
        } else if (!strcmp(tag, "text") && nf >= 2) copy_to(s->text, sizeof s->text, f[1]);
        else if (!strcmp(tag, "sel") && nf >= 2) s->sel = (int)parse_ll(f[1]);
        else if (!strcmp(tag, "field") && nf >= 3) field_set(s, f[1], f[2]);
        else if (!strcmp(tag, "modal") && nf >= 2) copy_to(s->modal_kind, sizeof s->modal_kind, f[1]);
        else if (!strcmp(tag, "mtitle") && nf >= 2) copy_to(s->modal_title, sizeof s->modal_title, f[1]);
        else if (!strcmp(tag, "mtext") && nf >= 2) copy_to(s->modal_text, sizeof s->modal_text, f[1]);
        else if (!strcmp(tag, "msel") && nf >= 2) s->modal_sel = (int)parse_ll(f[1]);
        else if (!strcmp(tag, "item") && nf >= 6 && s->nrows < FOX_ROWS_MAX) {
            fox_row_t *r = &s->rows[s->nrows++];
            r->index = (int)parse_ll(f[1]);
            copy_to(r->kind, sizeof r->kind, f[2]);
            const char *flags = f[3];
            r->selectable = strchr(flags, 's') != NULL;
            r->danger = strchr(flags, 'd') != NULL;
            copy_to(r->label, sizeof r->label, f[4]);
            copy_to(r->value, sizeof r->value, f[5]);
            if (nf >= 7) copy_to(r->detail, sizeof r->detail, f[6]);
            if (nf >= 8) copy_to(r->tag, sizeof r->tag, f[7]);
        } else if (!strcmp(tag, "opt") && nf >= 4) {
            int ri = (int)parse_ll(f[1]), oi = (int)parse_ll(f[2]);
            fox_row_t *r = row_by_index(s, ri);
            if (r && oi >= 0 && oi < FOX_ROW_OPTS_MAX) {
                copy_to(r->options[oi], sizeof r->options[oi], f[3]);
                if (r->nopts <= oi) r->nopts = oi + 1;
            }
        }
    }
    free(buf);
    s->valid = seen;
    for (int i = 0; i < s->nrows; i++) s->rows[i].selected = s->rows[i].index == s->sel;
    s->app_alive = 0;
    return s->valid ? 0 : -1;
}

static int read_state_file(const portal_opts_t *o, fox_snapshot_t *s) {
    char path[512], text[FOX_STATE_MAX];
    if (make_path(o->run, TG_FILE_UI_STATE, path, sizeof path) < 0) return -1;
    if (read_regular(path, text, sizeof text) < 0) return -1;
    if (parse_state_text(text, s) < 0) return -1;
    s->app_alive = s->open && proc_alive(o, s->pid);
    return 0;
}

static int read_state_wait(const portal_opts_t *o, const char *token, fox_snapshot_t *s) {
    int tries = 0;
    for (;;) {
        int r = read_state_file(o, s);
        if (r == 0 && !strcmp(s->req, token)) return 0;
        tries++;
        if (r < 0) {
            if (tries >= 5) { memset(s, 0, sizeof *s); return -1; }
        } else {
            int live = s->open && proc_alive(o, s->pid);
            if (!live && tries >= 4) return 0;
            if (tries >= 50) return 0;
        }
        usleep(20000);
    }
}

int fox_read(const portal_opts_t *o, fox_state_t *f, fox_snapshot_t *snap) {
    if (fox_touch(o, f, now_ms()) < 0) { memset(snap, 0, sizeof *snap); return -1; }
    int r = read_state_wait(o, f->token, snap);
    if (r < 0) memset(snap, 0, sizeof *snap);
    snap->req_match = snap->valid && !strcmp(snap->req, f->token);
    return 0;
}

int fox_press(const portal_opts_t *o, fox_state_t *f, const char *const keys[FOX_KEYS_MAX], int n,
              int exp_pid, int exp_keys, int exp_dropped, fox_snapshot_t *out, int *done, const char **stop) {
    *done = 0;
    *stop = "";
    if (n < 1 || n > FOX_KEYS_MAX) { *stop = "input"; return -1; }
    if (fox_touch(o, f, now_ms()) < 0) { *stop = "input"; memset(out, 0, sizeof *out); return -1; }
    fox_snapshot_t cur;
    if (read_state_wait(o, f->token, &cur) < 0) { memset(out, 0, sizeof *out); *stop = "closed"; return -1; }
    cur.req_match = cur.valid && !strcmp(cur.req, f->token);
    *out = cur;
    if (!cur.valid || !cur.req_match) { *stop = "lost"; return -1; }
    if (!cur.open || strcmp(cur.app, "foxhunt") || !proc_alive(o, cur.pid)) { *stop = "closed"; return -1; }
    if (cur.pid != exp_pid || cur.keys != exp_keys || cur.dropped != exp_dropped) { *stop = "moved"; return -1; }
    int expk = cur.keys, expd = cur.dropped;
    for (int i = 0; i < n; i++) {
        if (cur.pid != exp_pid || !cur.open || strcmp(cur.app, "foxhunt") || !proc_alive(o, exp_pid)) { *stop = "closed"; break; }
        if (cur.keys != expk) { *stop = cur.keys > expk ? "moved" : "closed"; break; }
        if (control_press_key(o, keys[i]) < 0) { *stop = "input"; break; }
        int retried = 0, acked = 0;
        long long deadline = now_ms() + FOX_ACK_MS;
        for (;;) {
            usleep(20000);
            fox_snapshot_t s;
            if (read_state_file(o, &s) < 0) { *stop = "closed"; cur = s; break; }
            s.req_match = !strcmp(s.req, f->token);
            if (!s.req_match) { cur = s; *stop = "lost"; break; }
            if (s.keys >= expk + 1) {
                cur = s;
                if (s.keys == expk + 1) {
                    acked = 1;
                    expk = s.keys;
                    expd = s.dropped;
                    (*done)++;
                    if (!s.open || s.pid != exp_pid || !proc_alive(o, exp_pid)) *stop = "closed";
                } else *stop = "moved";
                break;
            }
            if (s.pid != exp_pid || !s.open || strcmp(s.app, "foxhunt") || !proc_alive(o, exp_pid)) { cur = s; *stop = "closed"; break; }
            if (s.dropped > expd) {
                if (!retried) {
                    retried = 1;
                    expd = s.dropped;
                    if (control_press_key(o, keys[i]) < 0) { *stop = "input"; break; }
                    deadline = now_ms() + FOX_ACK_MS;
                } else { cur = s; *stop = "dropped"; break; }
                continue;
            }
            if (now_ms() >= deadline) { cur = s; *stop = "timeout"; break; }
            cur = s;
        }
        if (!acked || (*stop)[0]) break;
    }
    if ((*stop)[0] && strcmp(*stop, "closed")) {
        *out = cur;
        out->req_match = out->valid && !strcmp(out->req, f->token);
        return -1;
    }
    if (!strcmp(*stop, "closed") && *done == n) {
        *out = cur;
        out->req_match = out->valid && !strcmp(out->req, f->token);
        return 0;
    }
    if (*done == n) {
        usleep(25000);
        fox_snapshot_t s;
        if (read_state_file(o, &s) == 0) cur = s;
        cur.req_match = cur.valid && !strcmp(cur.req, f->token);
        *out = cur;
        return 0;
    }
    *out = cur;
    out->req_match = out->valid && !strcmp(out->req, f->token);
    return -1;
}

/* ---- Fox Hunt status, saved calibrations and setup config --------------------------------- */

void fox_status_read(const portal_opts_t *o, fox_status_t *st) {
    memset(st, 0, sizeof *st);
    char path[512], text[2048];
    if (make_path(o->run, "foxhunt/status", path, sizeof path) < 0) return;
    if (read_regular(path, text, sizeof text) <= 0) return;
    long pid = 0;
    unsigned long long start = 0;
    for (char *line = text; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = 0;
            const char *v = eq + 1;
            if (!strcmp(line, "tone")) copy_to(st->tone, sizeof st->tone, v);
            else if (!strcmp(line, "value")) copy_to(st->value, sizeof st->value, v);
            else if (!strcmp(line, "detail")) copy_to(st->detail, sizeof st->detail, v);
            else if (!strcmp(line, "short")) copy_to(st->shortv, sizeof st->shortv, v);
            else if (!strcmp(line, "pid")) pid = parse_ll(v);
            else if (!strcmp(line, "start")) start = strtoull(v, NULL, 10);
        }
        line = nl ? nl + 1 : NULL;
    }
    st->alive = pid > 1 && start && proc_start_at(o, (int)pid) == start;
}

static unsigned long crc32(const unsigned char *data, size_t n) {
    unsigned long c = 0xffffffffu;
    while (n--) {
        c ^= *data++;
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1;
    }
    return ~c & 0xffffffffu;
}

static int parse_cal_file(const char *path, fox_cal_t *out) {
    char text[65536];
    int n = read_regular(path, text, sizeof text);
    if (n <= 0) { copy_to(out->error, sizeof out->error, "not readable"); return -1; }
    out->exists = 1;
    int have_v = 0, have_order = 0, have_freq = 0, have_mode = 0, have_grade = 0, have_xerr = 0, have_resid = 0,
        have_split = 0, have_discr = 0, have_fb = 0, have_cover = 0, crc_ok = -1;
    size_t crc_at = (size_t)n;
    char line[640];
    for (int p = 0; p < n;) {
        int e = p;
        while (e < n && text[e] != '\n') e++;
        int ll = e - p;
        if (ll >= (int)sizeof line) { copy_to(out->error, sizeof out->error, "line too long"); return -1; }
        memcpy(line, text + p, (size_t)ll);
        line[ll] = 0;
        int start = p;
        p = e + 1;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "crc")) {
            char *end = NULL;
            unsigned long want = strtoul(v, &end, 16);
            crc_ok = end && end != v && !*end && want == crc32((const unsigned char *)text, (size_t)start);
            crc_at = (size_t)start;
            break;
        }
        if (!strcmp(k, "v")) { have_v = (int)parse_ll(v); }
        else if (!strcmp(k, "order")) { have_order = (int)parse_ll(v); }
        else if (!strcmp(k, "freq")) { out->freq_mhz = parse_ll(v); have_freq = 1; }
        else if (!strcmp(k, "looks")) { out->looks = parse_ll(v); }
        else if (!strcmp(k, "made")) { out->made = parse_ll(v); }
        else if (!strcmp(k, "mode")) { out->mode = (int)parse_ll(v); have_mode = 1; }
        else if (!strcmp(k, "grade")) { out->grade = (int)parse_ll(v); have_grade = 1; }
        else if (!strcmp(k, "cover")) { out->cover = (double)parse_ll(v); have_cover = 1; }
        else if (!strcmp(k, "xerr")) { out->xerr = parse_ll(v) / 100.0; have_xerr = 1; }
        else if (!strcmp(k, "resid")) { out->resid = parse_ll(v) / 100.0; have_resid = 1; }
        else if (!strcmp(k, "split")) { out->split = parse_ll(v) / 100.0; have_split = 1; }
        else if (!strcmp(k, "discr")) { out->discr = parse_ll(v) / 100.0; have_discr = 1; }
        else if (!strcmp(k, "fb")) { out->fb = parse_ll(v) / 100.0; have_fb = 1; }
    }
    (void)crc_at;
    if (crc_ok != 1) { copy_to(out->error, sizeof out->error, crc_ok < 0 ? "no checksum" : "checksum mismatch"); return -1; }
    if (have_v != 3) { copy_to(out->error, sizeof out->error, "unsupported version"); return -1; }
    if (have_order != 5) { copy_to(out->error, sizeof out->error, "unsupported order"); return -1; }
    if (!have_freq || !have_mode || !have_grade || !have_xerr || !have_resid || !have_split || !have_discr || !have_fb || !have_cover) {
        copy_to(out->error, sizeof out->error, "incomplete header");
        return -1;
    }
    if (out->mode < 0 || out->mode > 1 || out->grade < 0 || out->grade > 3) {
        copy_to(out->error, sizeof out->error, "bad mode or grade");
        return -1;
    }
    out->ok = 1;
    return 0;
}

int fox_cal_files(const portal_opts_t *o, fox_cal_t *out, int max) {
    int n = 0;
    for (int profile = 1; profile <= 3 && n < max; profile++) {
        fox_cal_t *c = &out[n++];
        memset(c, 0, sizeof *c);
        c->profile = profile;
        snprintf(c->name, sizeof c->name, "cal-%d.txt", profile);
        char path[512];
        snprintf(path, sizeof path, "%s/foxhunt/%s", o->data, c->name);
        parse_cal_file(path, c);
    }
    return n;
}

void fox_setup(const portal_opts_t *o, char *profile, size_t pn, int *width, int *freq) {
    copy_to(profile, pn, "Default");
    *width = 10;
    *freq = 0;
    char path[512], text[8192];
    if (!*o->config) return;
    copy_to(path, sizeof path, o->config);
    char *slash = strrchr(path, '/');
    if (slash) { if (slash == path) slash[1] = 0; else *slash = 0; }
    else copy_to(path, sizeof path, TG_PATH_CONFIG);
    size_t dl = strlen(path);
    if (snprintf(path + dl, sizeof path - dl, "/foxhunt.conf") >= (int)(sizeof path - dl)) return;
    if (read_regular(path, text, sizeof text) <= 0) return;
    for (char *line = text; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = 0;
            const char *v = eq + 1;
            if (!strcmp(line, "profile") && (!strcmp(v, "Default") || !strcmp(v, "2") || !strcmp(v, "3"))) copy_to(profile, pn, v);
            else if (!strcmp(line, "width") && (!strcmp(v, "10") || !strcmp(v, "20"))) *width = (int)parse_ll(v);
            else if (!strcmp(line, "freq_mhz")) {
                long long f = parse_ll(v);
                if (f >= 5470 && f <= 5969) *freq = (int)f;
            }
        }
        line = nl ? nl + 1 : NULL;
    }
}
