// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "devices.h"
#include "sha256.h"

/* format 3: a header line (version, generation, the config file's stat) and a line per browser:
 * id, token hash, generation, scope, created, last used, label */
#define HEADER_TAG "tinkerglass-devices"
#define STORE_MAX 8192

int devices_path(char *out, size_t cap, const char *dir) {
    if (!dir || !*dir) return 0;
    int n = snprintf(out, cap, "%s/%s", dir, TG_NETWORK_CONTROL_DEVICES_FILE);
    return n > 0 && (size_t)n < cap;
}

int device_token_valid(const char *t) {
    if (!t || strlen(t) != DEVICE_TOKEN_LEN) return 0;
    for (const char *p = t; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
    return 1;
}

static int is_hex(const char *s, size_t n) {
    if (strlen(s) != n) return 0;
    for (; *s; s++)
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f'))) return 0;
    return 1;
}

static int random_hex(char *out, size_t digits) {
    unsigned char b[DEVICE_TOKEN_LEN / 2];
    if (!digits || digits % 2 || digits > DEVICE_TOKEN_LEN) return -1;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t got = 0, want = digits / 2;
    while (got < want) {
        ssize_t r = read(fd, b + got, want - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { close(fd); return -1; }
        got += (size_t)r;
    }
    close(fd);
    static const char HEX[] = "0123456789abcdef";
    for (size_t i = 0; i < want; i++) {
        out[2 * i] = HEX[b[i] >> 4];
        out[2 * i + 1] = HEX[b[i] & 15];
    }
    out[digits] = 0;
    return 0;
}

static int sync_parent(const char *path) {
    char dir[400];
    const char *slash = strrchr(path, '/');
    if (!slash) {
        strcpy(dir, ".");
    } else if (slash == path) {
        strcpy(dir, "/");
    } else {
        size_t n = (size_t)(slash - path);
        if (n >= sizeof dir) return -1;
        memcpy(dir, path, n);
        dir[n] = 0;
    }
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
#ifdef TG_PORTAL_HOST_TEST
    const char *fail = getenv("TG_PORTAL_FSYNC_DIR_FAIL_FILE");
    if (fail && *fail && access(fail, F_OK) == 0) { close(fd); errno = EIO; return -1; }
#endif
    int rc = 0;
    while (fsync(fd) < 0) {
        if (errno == EINTR) continue;
        rc = -1;
        break;
    }
    if (close(fd) < 0 && rc == 0) rc = -1;
    return rc;
}

/* 0600 temporary file, written whole, fsynced, renamed over the store, then the folder synced. Returns 1 when the
 * rename is visible but the folder entry is not known to be durable, so a revocation can ask for a retry. */
static int save_text(const char *path, const char *text, size_t len) {
    char tmp[400];
    int k = snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    if (k < 0 || (size_t)k >= sizeof tmp) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    int rc = 0, e = 0;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) { rc = -1; e = errno ? errno : EINVAL; }
    if (rc == 0 && fchmod(fd, 0600) < 0) { rc = -1; e = errno; }
    size_t done = 0;
    while (rc == 0 && done < len) {
        ssize_t w = write(fd, text + done, len - done);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { rc = -1; e = errno; break; }
        done += (size_t)w;
    }
    if (rc == 0 && fsync(fd) < 0) { rc = -1; e = errno; }
    if (close(fd) < 0 && rc == 0) { rc = -1; e = errno; }
    if (rc == 0 && rename(tmp, path) < 0) { rc = -1; e = errno; }
    if (rc < 0) {
        unlink(tmp);
        errno = e;
        return -1;
    }
    return sync_parent(path) < 0 ? 1 : 0;
}

/* Hashes are no secret, but a store that someone else can write is a way to add a browser: only the
 * owner may write it. */
static int store_perm_ok(const struct stat *st) {
    return S_ISREG(st->st_mode) && st->st_uid == geteuid() && !(st->st_mode & 022);
}

static int floor_path(const char *path, char *out, size_t cap) {
    const char *slash = strrchr(path, '/');
    if (!slash) return 0;
    int n = snprintf(out, cap, "%.*s/%s", (int)(slash - path), path, TG_NETWORK_CONTROL_DEVICES_FLOOR_FILE);
    return n > 0 && (size_t)n < cap;
}

static int number(const char *s, long long *out);

static int load_floor(device_store_t *s, const char *path) {
    s->floor_valid = 0;
    char file[400];
    if (!floor_path(path, file, sizeof file)) return -1;
    int fd = open(file, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT) { s->floor_gen = 0; s->floor_valid = 1; return 0; }
        return -1;
    }
    struct stat st;
    char text[96];
    ssize_t n = -1;
    if (fstat(fd, &st) == 0 && store_perm_ok(&st) && st.st_size > 0 && st.st_size < (off_t)sizeof text)
        n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0) return -1;
    text[n] = 0;
    char *nl = strchr(text, '\n');
    if (!nl || nl[1]) return -1;
    *nl = 0;
    static const char prefix[] = "tinkerglass-generation\t";
    long long gen = 0;
    if (strncmp(text, prefix, sizeof prefix - 1) || !number(text + sizeof prefix - 1, &gen) || gen < 1) return -1;
    s->floor_gen = gen;
    s->floor_valid = 1;
    if (gen > s->gen) s->gen = gen;
    return 0;
}

static long long steady_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The portal's loop calls devices_sync on every wake-up, which on a busy link is every packet: a write that keeps
 * failing (a full or read-only data folder) is tried again after 250 ms, then 500, 1000, 2000 and every 4 s. */
static void retry_failed(device_store_t *s) {
    s->retry_after_ms = steady_ms() + (250LL << (s->retry_fail < 4 ? s->retry_fail : 4));
    s->retry_fail++;
}

static void retry_clear(device_store_t *s) {
    s->retry_fail = 0;
    s->retry_after_ms = 0;
}

static int save_floor(device_store_t *s, const char *path) {
    /* Never replace a floor whose current generation could not be verified. */
    if (!s->floor_valid) return -1;
    if (s->gen <= s->floor_gen) return 0;
#ifdef TG_PORTAL_HOST_TEST
    const char *log = getenv("TG_PORTAL_FLOOR_WRITE_LOG");
    if (log && *log) {
        FILE *f = fopen(log, "a");
        if (f) { fputc('x', f); fclose(f); }
    }
#endif
    char file[400], text[96];
    if (!floor_path(path, file, sizeof file)) return -1;
    int n = snprintf(text, sizeof text, "tinkerglass-generation\t%lld\n", s->gen);
    if (n <= 0 || (size_t)n >= sizeof text) return -1;
    int rc = save_text(file, text, (size_t)n);
    if (rc != 0) return rc; /* 1: visible but not known durable, so the generation write is retried */
    s->floor_gen = s->gen;
    s->floor_valid = 1;
    return 0;
}

static int signature(const char *path, off_t *size, long long *mtime_ns, long long *ino) {
    struct stat st;
    if (stat(path, &st) < 0) return -1;
    if (!store_perm_ok(&st)) { errno = EINVAL; return -1; }
    *size = st.st_size;
    *mtime_ns = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
    *ino = (long long)st.st_ino;
    return 0;
}

static void clean_text(char *dst, size_t cap, const char *src) {
    size_t at = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p && at + 1 < cap; p++) {
        if (*p < 0x20 || *p >= 0x7f || *p == '"' || *p == '\\' || *p == '<' || *p == '>' || *p == '&' || *p == '\'' || *p == '\t') continue;
        dst[at++] = (char)*p;
    }
    dst[at] = 0;
}

static int number(const char *s, long long *out) {
    char *end = NULL;
    errno = 0;
    long long v = strtoll(s, &end, 10);
    if (errno || !end || end == s || *end || v < 0) return 0;
    *out = v;
    return 1;
}

/* 1 read, 0 an older prototype format (to be removed), -1 damaged or unknown */
static int load(device_store_t *s, const char *path) {
    s->n = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || !store_perm_ok(&st) || st.st_size <= 0 || st.st_size >= STORE_MAX) { close(fd); return -1; }
    char text[STORE_MAX];
    size_t want = (size_t)st.st_size, done = 0;
    while (done < want) {
        ssize_t r = read(fd, text + done, want - done);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { close(fd); return -1; }
        done += (size_t)r;
    }
    close(fd);
    text[done] = 0;
    char *save = NULL;
    char *line = strtok_r(text, "\n", &save);
    if (!line) return -1;
    if (!strcmp(line, HEADER_TAG "\t1") || !strcmp(line, HEADER_TAG "\t2")) return 0;
    char *h[4] = { 0 };
    int nh = 0;
    for (char *p = line; nh < 4;) {
        h[nh++] = p;
        char *tab = strchr(p, '\t');
        if (!tab) break;
        *tab = 0;
        p = tab + 1;
    }
    long long gen;
    if (nh < 3 || strcmp(h[0], HEADER_TAG) || strcmp(h[1], "3") || !number(h[2], &gen) || gen < 1) return -1;
    s->gen = gen;
    s->conf_sig[0] = 0;
    if (nh == 4) clean_text(s->conf_sig, sizeof s->conf_sig, h[3]);
    int valid = 1;
    while ((line = strtok_r(NULL, "\n", &save)) && s->n < TG_NETWORK_CONTROL_DEVICES_MAX) {
        char *f[7] = { 0 };
        char *p = line;
        int nf = 0;
        while (nf < 7) {
            f[nf++] = p;
            char *tab = strchr(p, '\t');
            if (!tab) break;
            *tab = 0;
            p = tab + 1;
        }
        device_t d;
        memset(&d, 0, sizeof d);
        long long rec_gen;
        if (nf < 6 || !is_hex(f[0], DEVICE_ID_LEN) || !is_hex(f[1], 64) || !number(f[2], &rec_gen) ||
            (strcmp(f[3], "0") && strcmp(f[3], "1")) || !number(f[4], &d.created) || !number(f[5], &d.last_used)) {
            valid = 0;
            continue;
        }
        if (rec_gen != gen) continue;       /* made under another PIN */
        memcpy(d.id, f[0], DEVICE_ID_LEN + 1);
        memcpy(d.hash, f[1], 65);
        d.hosted = f[3][0] == '1';
        if (nf == 7) clean_text(d.label, sizeof d.label, f[6]);
        s->list[s->n++] = d;
    }
    return valid ? 1 : -1;
}

static int save(device_store_t *s, const char *path) {
    char text[STORE_MAX];
    int n = snprintf(text, sizeof text, HEADER_TAG "\t3\t%lld\t%s\n", s->gen, s->conf_sig);
    if (n < 0 || (size_t)n >= sizeof text) return -1;
    size_t at = (size_t)n;
    for (int i = 0; i < s->n; i++) {
        const device_t *d = &s->list[i];
        n = snprintf(text + at, sizeof text - at, "%s\t%s\t%lld\t%d\t%lld\t%lld\t%s\n", d->id, d->hash, s->gen, d->hosted ? 1 : 0,
                     d->created, d->last_used, d->label);
        if (n < 0 || (size_t)n >= sizeof text - at) return -1;
        at += (size_t)n;
    }
    int rc = save_text(path, text, at);
    if (rc < 0) return -1;
    s->loaded = signature(path, &s->size, &s->mtime_ns, &s->ino) == 0;
    return rc;
}

static void remove_at(device_store_t *s, int i) {
    memmove(&s->list[i], &s->list[i + 1], (size_t)(s->n - i - 1) * sizeof s->list[0]);
    s->n--;
}

/* A revocation that failed to be written must not leave the old records valid once the problem goes away. */
static void finish_revocation(device_store_t *s, const char *path) {
    if (!s->revoke_pending) return;
    if (unlink(path) < 0 && errno != ENOENT) return;
    if (sync_parent(path) < 0) return;
    s->revoke_pending = 0;
    s->n = 0;
    s->loaded = 0;
    s->store_state = DEVICE_STORE_MISSING;
}

void devices_retry_revocation(device_store_t *s, const char *path) {
    if (!s->revoke_pending) return;
    s->n = 0;
    /* A later tick can revalidate a floor whose permissions or contents have been fixed. */
    if (!s->floor_valid && load_floor(s, path) < 0) {
        s->store_state = DEVICE_STORE_INVALID;
        return;
    }
    /* The advanced floor must be durable before the old store is removed or forgotten. */
    if (save_floor(s, path) != 0) {
        s->store_state = DEVICE_STORE_INVALID;
        return;
    }
    finish_revocation(s, path);
    if (!s->revoke_pending) retry_clear(s);
}

void devices_sync(device_store_t *s, const char *path) {
    long long previous_gen = s->gen;
    if (s->retry_after_ms && steady_ms() < s->retry_after_ms) {
        s->n = 0;
        s->store_state = DEVICE_STORE_INVALID;
        return;
    }
    if (s->revoke_pending) {
        devices_retry_revocation(s, path);
        if (s->revoke_pending) { retry_failed(s); s->store_state = DEVICE_STORE_INVALID; return; }
    }
    if (load_floor(s, path) < 0) {
        s->n = 0;
        s->loaded = 0;
        s->store_state = DEVICE_STORE_INVALID;
        return;
    }
    if (previous_gen > 0 && s->gen > previous_gen) {
        /* A newer floor is a new generation, not a new label for records already in memory. */
        s->epoch++;
        s->n = 0;
        s->loaded = 0;
        s->revoke_pending = 1;
        s->store_state = DEVICE_STORE_INVALID;
        devices_retry_revocation(s, path);
        if (s->revoke_pending) retry_failed(s);
        return;
    }
    if (!previous_gen) previous_gen = s->gen; /* first load: the floor is the baseline for rollback checks */
    off_t size;
    long long mtime, ino;
    if (signature(path, &size, &mtime, &ino) < 0) {
        s->n = 0;
        s->loaded = 0;
        s->store_state = errno == ENOENT ? DEVICE_STORE_MISSING : DEVICE_STORE_INVALID;
        return;
    }
    if (s->gen == previous_gen && s->loaded && size == s->size && mtime == s->mtime_ns && ino == s->ino) {
        s->store_state = DEVICE_STORE_OK;
        return;
    }
    device_store_t next = *s;
    int rc = load(&next, path);
    if (rc == 0) {                  /* a prototype's format: its records cannot be trusted or migrated */
        (void)unlink(path);
        char legacy[400];
        const char *slash = strrchr(path, '/');
        if (slash && snprintf(legacy, sizeof legacy, "%.*s/control_devices_key", (int)(slash - path), path) < (int)sizeof legacy) (void)unlink(legacy);
        s->n = 0;
        s->loaded = 0;
        s->store_state = DEVICE_STORE_MISSING;
        return;
    }
    if (rc == 1 && previous_gen > next.gen) {
        /* A restored older file must not move the generation backwards. Revoke it even when the
         * current PIN happens to equal the PIN in that backup. Nothing from the rejected load is published. */
        s->n = 0;
        s->loaded = 0;
        s->revoke_pending = 1;
        s->store_state = DEVICE_STORE_INVALID;
        devices_retry_revocation(s, path);
        if (s->revoke_pending) retry_failed(s);
        return;
    }
    if (rc == 1) {
        if (next.gen > next.floor_gen && save_floor(&next, path) != 0) {
            s->n = 0;
            s->loaded = 0;
            s->store_state = DEVICE_STORE_INVALID;
            retry_failed(s);
            return;
        }
        retry_clear(&next);
        next.loaded = 1;
        next.size = size;
        next.mtime_ns = mtime;
        next.ino = ino;
        next.store_state = DEVICE_STORE_OK;
        if (next.gen != previous_gen) next.epoch++;
        *s = next;
    } else {
        s->n = 0;
        s->loaded = 0;
        s->store_state = DEVICE_STORE_INVALID;
    }
}

long long devices_newest(const device_store_t *s) {
    long long newest = 0;
    for (int i = 0; i < s->n; i++) {
        if (s->list[i].last_used > newest) newest = s->list[i].last_used;
        if (s->list[i].created > newest) newest = s->list[i].created;
    }
    return newest;
}

void devices_anchor(device_store_t *s, const char *path, long long now, long long mono_ms) {
    if (s->store_state != DEVICE_STORE_OK) return;
    int changed = 0;
    for (int i = 0; i < s->n; i++) {
        device_t *d = &s->list[i];
        long long was = d->used_mono_ms ? now - (mono_ms - d->used_mono_ms) / 1000 : now;
        if (was > now) was = now;
        if (!d->last_used) { d->last_used = was; changed = 1; }
        if (!d->created) { d->created = d->last_used; changed = 1; }
        if (d->last_used > now) { d->last_used = now; changed = 1; }
        if (d->created > now) { d->created = now; changed = 1; }
        d->used_mono_ms = 0;
    }
    if (changed && save(s, path) < 0) s->store_state = DEVICE_STORE_INVALID;
}

void devices_gc(device_store_t *s, const char *path, long long now, int idle_days) {
    if (s->store_state != DEVICE_STORE_OK || now < 0) return;
    int dropped = 0;
    for (int i = 0; i < s->n;) {
        const device_t *d = &s->list[i];
        if (!(d->last_used > 0 && now > d->last_used && now - d->last_used > (long long)idle_days * 86400)) { i++; continue; }
        remove_at(s, i);
        dropped = 1;
    }
    if (dropped && save(s, path) < 0) s->store_state = DEVICE_STORE_INVALID;
}

void devices_set_sig(device_store_t *s, const char *path, const char *conf_sig) {
    if (s->store_state == DEVICE_STORE_INVALID) return;
    char old[DEVICE_SIG_MAX];
    memcpy(old, s->conf_sig, sizeof old);
    clean_text(s->conf_sig, sizeof s->conf_sig, conf_sig);
    if (save(s, path) < 0) {
        memcpy(s->conf_sig, old, sizeof old);   /* the next check tries again */
    }
}

void devices_new_generation(device_store_t *s, const char *path, const char *conf_sig) {
    if (!s->revoke_pending) {
        s->epoch++;
        if (s->gen < 1) s->gen = 1;
        else s->gen++;
        clean_text(s->conf_sig, sizeof s->conf_sig, conf_sig);
    }
    s->n = 0;
    s->loaded = 0;
    s->revoke_pending = 1;
    s->store_state = DEVICE_STORE_INVALID;
    devices_retry_revocation(s, path);
    if (s->revoke_pending) retry_failed(s);
    if (!s->revoke_pending && s->store_state == DEVICE_STORE_MISSING) {
        /* Keep an empty advanced store so the next restart has both the generation and config stat. */
        if (save(s, path) < 0) {
            s->revoke_pending = 1;
            s->store_state = DEVICE_STORE_INVALID;
            retry_failed(s);
        } else {
            s->store_state = DEVICE_STORE_OK;
        }
    }
}

int devices_add(device_store_t *s, const char *path, int hosted, const char *label, long long now, long long mono_ms,
                const char *conf_sig, char out[DEVICE_TOKEN_LEN + 1]) {
    if (s->store_state == DEVICE_STORE_INVALID || random_hex(out, DEVICE_TOKEN_LEN) < 0) return -1;
    device_store_t next = *s;
    if (next.store_state == DEVICE_STORE_MISSING) {
        next.n = 0;
        if (next.gen < 1) next.gen = 1;
        clean_text(next.conf_sig, sizeof next.conf_sig, conf_sig);
    }
    if (next.n >= TG_NETWORK_CONTROL_DEVICES_MAX) {
        /* the oldest dated record; with none dated, the first, which is the least recently used */
        int oldest = -1;
        for (int i = 0; i < next.n; i++)
            if (next.list[i].last_used > 0 && (oldest < 0 || next.list[i].last_used < next.list[oldest].last_used)) oldest = i;
        remove_at(&next, oldest < 0 ? 0 : oldest);
    }
    device_t d;
    memset(&d, 0, sizeof d);
    sha256_hex(out, DEVICE_TOKEN_LEN, d.hash);
    memcpy(d.id, d.hash, DEVICE_ID_LEN);
    d.hosted = hosted ? 1 : 0;
    d.created = d.last_used = now >= 0 ? now : 0;
    d.used_mono_ms = now >= 0 ? 0 : mono_ms;
    clean_text(d.label, sizeof d.label, label ? label : "");
    next.list[next.n++] = d;
    if (save_floor(&next, path) != 0 || save(&next, path) < 0) {
        memset(out, 0, DEVICE_TOKEN_LEN + 1);
        return -1;
    }
    next.store_state = DEVICE_STORE_OK;
    next.epoch++;
    *s = next;
    return 0;
}

int devices_find(const device_store_t *s, const char *token, int hosted) {
    if (s->store_state != DEVICE_STORE_OK || !device_token_valid(token)) return -1;
    char hash[65];
    sha256_hex(token, DEVICE_TOKEN_LEN, hash);
    int found = -1;
    for (int i = 0; i < s->n; i++) {
        unsigned char diff = 0;
        for (int k = 0; k < 64; k++) diff |= (unsigned char)(hash[k] ^ s->list[i].hash[k]);
        if (!diff && (s->list[i].hosted != 0) == (hosted != 0)) found = i;
    }
    return found;
}

int devices_touch(device_store_t *s, const char *path, int idx, long long now, long long mono_ms, long long min_gap_s) {
    if (idx < 0 || idx >= s->n) return 0;
    device_store_t next = *s;
    device_t d = next.list[idx];
    int moved = 0;
    if (now >= 0) {
        if (!d.last_used || d.last_used > now) {
            if (!d.created || d.created > now) d.created = now;
            d.last_used = now;
            d.used_mono_ms = 0;
            moved = 1;
        } else if (now - d.last_used >= min_gap_s) {
            d.last_used = now;
            moved = 1;
        }
    } else {
        /* The clock is not trusted yet. Whatever time the record had, the use is newer and its own time is
         * unknown: keep when it happened and date it once the clock is trusted. One write per record. */
        d.used_mono_ms = mono_ms;
        if (d.last_used) {
            d.last_used = 0;
            moved = 1;
        }
    }
    remove_at(&next, idx);
    next.list[next.n++] = d;
    if (moved && save(&next, path) < 0) return -1;
    *s = next;
    return moved;
}

int devices_forget_index(device_store_t *s, const char *path, int idx) {
    if (idx < 0 || idx >= s->n) return 0;
    device_store_t next = *s;
    remove_at(&next, idx);
    int rc = save(&next, path);
    if (rc < 0) return -1;
    *s = next;
    /* The removal is visible but its directory entry is not known to be durable. Let the caller
     * retry; the next lookup proves it absent and finishes idempotently. */
    return rc > 0 ? -1 : 1;
}

int devices_forget_id(device_store_t *s, const char *path, const char *id) {
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->list[i].id, id)) return devices_forget_index(s, path, i);
    return 0;
}

int devices_forget_all(device_store_t *s, const char *path) {
    if (!s->floor_valid) return -1;
    int had = s->n > 0 || s->loaded;
    /* Forget all is a generation change too: the exact pre-forget backup must stay below the floor. */
    if (!s->revoke_pending) {
        s->epoch++;
        if (s->gen < 1) s->gen = 1;
        else s->gen++;
    }
    s->n = 0;
    s->loaded = 0;
    s->revoke_pending = 1;
    s->store_state = DEVICE_STORE_INVALID;
    devices_retry_revocation(s, path);
    return s->revoke_pending ? -1 : had;
}
