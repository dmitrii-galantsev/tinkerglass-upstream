#ifndef TG_RADIO_COORD_H
#define TG_RADIO_COORD_H

#include "tg_contract.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TG_RADIO_COORD_VERSION 1

enum tg_rc_role { TG_RC_NONE, TG_RC_ANALOG, TG_RC_FOXHUNT };
enum tg_rc_op {
    TG_RC_START, TG_RC_REQUEST, TG_RC_YIELD, TG_RC_ACCEPT, TG_RC_CANCEL,
    TG_RC_TAKE, TG_RC_RECOVER, TG_RC_CONFIRM, TG_RC_DRAIN, TG_RC_DRAINED
};

typedef struct {
    uint64_t gate_ino, lock_ino, revision, boot, session, draining;
    uint64_t front, grant, target, ticket, expires_ms;
    uint64_t owner, lease, obligations, recovering;
} tg_rc_state;

static inline int tg_rc_error(int e) { errno = e; return -1; }

static inline int tg_rc_close(int fd, int result) {
    int e = errno;
    close(fd);
    errno = e;
    return result;
}

static inline int tg_rc_lock(int dir, const char *name, int create, uint64_t *ino) {
    int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int fd = openat(dir, name, flags | (create ? O_CREAT | O_EXCL : 0), 0600);
    if (fd < 0) return -1;
    struct stat st;
    if (flock(fd, LOCK_EX | LOCK_NB) || fstat(fd, &st)) return tg_rc_close(fd, -1);
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || (!create && *ino != st.st_ino))
        return tg_rc_close(fd, tg_rc_error(ESTALE));
    *ino = st.st_ino;
    return fd;
}

#define TG_RC_FIELDS(X) X(gate_ino) X(lock_ino) X(revision) X(boot) X(session) X(draining) \
    X(front) X(grant) X(target) X(ticket) X(expires_ms) X(owner) X(lease) X(obligations) X(recovering)

static inline int tg_rc_encode(const tg_rc_state *s, char *buf, size_t size) {
#define TG_RC_FMT(f) " %016" PRIx64
#define TG_RC_ARG(f) , s->f
    int n = snprintf(buf, size, "RC1" TG_RC_FIELDS(TG_RC_FMT) TG_RC_FIELDS(TG_RC_ARG));
#undef TG_RC_FMT
#undef TG_RC_ARG
    if (n < 0 || (size_t)n + 10 >= size) return tg_rc_error(EOVERFLOW);
    uint32_t sum = 2166136261u;
    for (int i = 0; i < n; ++i) sum = (sum ^ (unsigned char)buf[i]) * 16777619u;
    if (snprintf(buf + n, size - n, " %08" PRIx32 "\n", sum) != 10) return tg_rc_error(EIO);
    return n + 10;
}

static inline int tg_rc_read(int dir, tg_rc_state *out) {
    int fd = openat(dir, TG_FILE_RADIO_JOURNAL, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    char b[320], check[sizeof b];
    if (fstat(fd, &st)) return tg_rc_close(fd, -1);
    if (!S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size >= (off_t)sizeof b)
        return tg_rc_close(fd, tg_rc_error(EBADMSG));
    ssize_t n = read(fd, b, sizeof b - 1);
    tg_rc_close(fd, 0);
    if (n < 0) return -1;
    if (n != st.st_size) return tg_rc_error(EIO);
    b[n] = 0;
    tg_rc_state s;
#define TG_RC_SCAN(f) " %16" SCNx64
#define TG_RC_ADDR(f) , &s.f
    int count = sscanf(b, "RC1" TG_RC_FIELDS(TG_RC_SCAN) TG_RC_FIELDS(TG_RC_ADDR));
#undef TG_RC_SCAN
#undef TG_RC_ADDR
#undef TG_RC_FIELDS
    if (count != 15 || tg_rc_encode(&s, check, sizeof check) != n || memcmp(check, b, n) ||
        !s.revision || !s.gate_ino || !s.lock_ino || s.draining > 1 ||
        (!s.draining && (!s.boot || !s.session)) || s.front > TG_RC_FOXHUNT ||
        s.target > TG_RC_FOXHUNT || s.owner > TG_RC_FOXHUNT ||
        (!!s.front != !!s.grant) || (!!s.target != !!s.ticket) || (!!s.ticket != !!s.expires_ms) ||
        (s.draining && s.target) || (!!s.owner != !!s.lease) || (!s.owner && s.obligations) ||
        (s.owner && s.owner != s.front) || s.recovering > 1 || (!s.owner && s.recovering)) return tg_rc_error(EBADMSG);
    *out = s;
    return 0;
}

static inline int tg_rc_write(int dir, const tg_rc_state *s) {
    char buf[320];
    int n = tg_rc_encode(s, buf, sizeof buf);
    if (n < 0) return -1;
    if (unlinkat(dir, TG_FILE_RADIO_PENDING, 0) && errno != ENOENT) return -1;
    int fd = openat(dir, TG_FILE_RADIO_PENDING, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    ssize_t written = write(fd, buf, n);
    if (written != n) return tg_rc_close(fd, written < 0 ? -1 : tg_rc_error(EIO));
    if (fsync(fd)) return tg_rc_close(fd, -1);
    if (close(fd) || renameat(dir, TG_FILE_RADIO_PENDING, dir, TG_FILE_RADIO_JOURNAL)) return -1;
    return fsync(dir);
}

static inline int tg_rc_provision(int dir) {
    tg_rc_state s = { .revision = 1, .draining = 1 };
    struct stat st;
    if (!fstatat(dir, TG_FILE_RADIO_JOURNAL, &st, AT_SYMLINK_NOFOLLOW)) return tg_rc_error(EEXIST);
    if (errno != ENOENT) return -1;
    int gate = tg_rc_lock(dir, TG_FILE_RADIO_GATE, 1, &s.gate_ino);
    if (gate < 0) return -1;
    int lock = tg_rc_lock(dir, TG_FILE_RADIO_LOCK, 1, &s.lock_ino);
    int result = lock < 0 ? -1 : tg_rc_write(dir, &s);
    if (lock >= 0) tg_rc_close(lock, 0);
    return tg_rc_close(gate, result);
}

static inline int tg_rc_now(uint64_t *ms) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts)) return -1;
    *ms = (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    return 0;
}

static inline int tg_rc_change(tg_rc_state *s, enum tg_rc_op op, uint64_t actor, uint64_t arg) {
    if (actor > TG_RC_FOXHUNT || s->revision == UINT64_MAX) return tg_rc_error(EINVAL);
    uint64_t now;
    if (tg_rc_now(&now)) return -1;
    ++s->revision;
    switch (op) {
    case TG_RC_START:
        if (actor || !arg || !s->draining || s->owner || s->front) return tg_rc_error(EBUSY);
        s->boot = arg;
        s->session = s->revision;
        s->draining = 0;
        break;
    case TG_RC_REQUEST:
        if (!actor || s->draining || s->front == actor) return tg_rc_error(EBUSY);
        if (s->ticket && now < s->expires_ms) return tg_rc_error(EBUSY);
        s->target = actor;
        s->ticket = s->revision;
        s->expires_ms = now + TG_LIMIT_RADIO_HANDOFF_MS;
        break;
    case TG_RC_YIELD:
        if (!actor || s->front != actor || arg != s->grant) return tg_rc_error(ESTALE);
        if (s->owner) return tg_rc_error(EBUSY);
        s->front = s->grant = 0;
        break;
    case TG_RC_ACCEPT:
    case TG_RC_CANCEL:
        if (!actor || actor != s->target || arg != s->ticket) return tg_rc_error(ESTALE);
        if (op == TG_RC_ACCEPT) {
            if (now >= s->expires_ms) return tg_rc_error(ETIMEDOUT);
            if (s->front || s->owner || s->draining) return tg_rc_error(EBUSY);
            s->front = actor;
            s->grant = s->ticket;
        }
        s->target = s->ticket = s->expires_ms = 0;
        break;
    case TG_RC_TAKE:
        if (!actor || actor != s->front || s->ticket || s->owner || s->draining) return tg_rc_error(EBUSY);
        s->owner = actor;
        s->lease = s->revision;
        s->obligations = arg;
        break;
    case TG_RC_RECOVER:
    case TG_RC_CONFIRM:
        if (!actor || actor != s->owner || arg != s->lease) return tg_rc_error(ESTALE);
        if (op == TG_RC_RECOVER) {
            s->lease = s->revision;
            s->recovering = 1;
        } else s->owner = s->lease = s->obligations = s->recovering = 0;
        break;
    case TG_RC_DRAIN:
        if (actor) return tg_rc_error(EINVAL);
        s->draining = 1;
        s->target = s->ticket = s->expires_ms = 0;
        break;
    case TG_RC_DRAINED:
        if (actor || !s->draining || s->front || s->owner) return tg_rc_error(EBUSY);
        --s->revision;
        break;
    default: return tg_rc_error(EINVAL);
    }
    return 0;
}

static inline int tg_rc_update(int dir, tg_rc_state *snapshot, enum tg_rc_op op, enum tg_rc_role actor, uint64_t arg) {
    uint64_t ino = snapshot->gate_ino;
    int gate = tg_rc_lock(dir, TG_FILE_RADIO_GATE, 0, &ino);
    if (gate < 0) return -1;
    tg_rc_state s;
    if (tg_rc_read(dir, &s)) return tg_rc_close(gate, -1);
    if (s.gate_ino != ino || snapshot->revision != s.revision || snapshot->session != s.session)
        return tg_rc_close(gate, tg_rc_error(ESTALE));
    if (tg_rc_change(&s, op, actor, arg)) return tg_rc_close(gate, -1);
    int lease = op == TG_RC_TAKE || op == TG_RC_RECOVER;
    int fd = -1;
    if (lease || op == TG_RC_CONFIRM || op == TG_RC_ACCEPT || op == TG_RC_START || op == TG_RC_DRAINED) {
        fd = tg_rc_lock(dir, TG_FILE_RADIO_LOCK, 0, &s.lock_ino);
        if (fd < 0) return tg_rc_close(gate, -1);
    }
    int rc = op == TG_RC_DRAINED ? fsync(dir) : tg_rc_write(dir, &s);
    if (!rc) *snapshot = s;
    if (fd >= 0 && (rc || !lease)) tg_rc_close(fd, 0);
    return tg_rc_close(gate, !rc && lease ? fd : rc);
}

static inline int tg_rc_worker(int dir, int fd, enum tg_rc_role actor, uint64_t lease) {
    tg_rc_state s;
    struct stat held, named;
    if (tg_rc_read(dir, &s)) return -1;
    uint64_t ino = s.gate_ino;
    int gate = tg_rc_lock(dir, TG_FILE_RADIO_GATE, 0, &ino);
    if (gate < 0) return -1;
    if (tg_rc_read(dir, &s) || fstat(fd, &held) || fstatat(dir, TG_FILE_RADIO_LOCK, &named, AT_SYMLINK_NOFOLLOW))
        return tg_rc_close(gate, -1);
    if (s.gate_ino != ino || !lease || s.lease != lease || s.owner != (uint64_t)actor || s.draining || s.ticket || s.recovering ||
        held.st_dev != named.st_dev || held.st_ino != named.st_ino || held.st_ino != s.lock_ino ||
        held.st_nlink != 1 || !S_ISREG(held.st_mode)) return tg_rc_close(gate, tg_rc_error(ESTALE));
    int probe = tg_rc_lock(dir, TG_FILE_RADIO_LOCK, 0, &s.lock_ino);
    if (probe >= 0) {
        close(probe);
        return tg_rc_close(gate, tg_rc_error(ESTALE));
    }
    if (errno != EWOULDBLOCK) return tg_rc_close(gate, -1);
    if (flock(fd, LOCK_EX | LOCK_NB)) return tg_rc_close(gate, -1);
    return tg_rc_close(gate, fcntl(fd, F_SETFD, FD_CLOEXEC));
}

#endif
