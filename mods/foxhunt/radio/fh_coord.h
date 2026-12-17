#ifndef FH_COORD_H
#define FH_COORD_H

#include <stdlib.h>
#include "tg_foxhunt_contract.h"
#if defined(TG_HOST) && !defined(FH_REAL_SESSION)
#include "tg_radio_coord.h"
static inline int tg_rc_live(const tg_rc_state *s) {
    return s->boot == 1 && s->session == 2 && !getenv("FH_TEST_DEAD");
}
#else
#include "tg_radio_session.h"
#endif

static inline int fh_data(void) {
#ifdef TG_HOST
    char path[512];
    const char *root = getenv("TG_ROOT");
    if (!root || snprintf(path, sizeof path, "%s%s", root, TG_PATH_DATA) >= (int)sizeof path) return -1;
#else
    const char *path = TG_PATH_DATA;
#endif
    return open(path, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
}

static inline int fh_owner_current(const char *path) {
    char boot[38], marker[38];
    int fd = open(TG_PATH_BOOT_ID, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    ssize_t n = read(fd, boot, sizeof boot);
    close(fd);
    if (n != 37 || boot[36] != '\n') return 0;
    fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    int ok = read(fd, marker, sizeof marker) == n && !memcmp(marker, boot, n);
    close(fd);
    return ok;
}

static inline int fh_selected(int dir, uint64_t grant, uint64_t lease, tg_rc_state *s) {
    return !tg_rc_read(dir, s) && s->front == TG_RC_FOXHUNT && s->grant == grant &&
           s->lease == lease && !s->recovering && !s->ticket && !s->draining && tg_rc_live(s);
}

static inline int fh_select_from(int dir, uint64_t *grant, tg_rc_state s) {
    if (!tg_rc_live(&s) || tg_rc_update(dir, &s, TG_RC_REQUEST, TG_RC_FOXHUNT, 0)) return -1;
    uint64_t session = s.session, ticket = s.ticket, now;
    for (;;) {
        if (tg_rc_read(dir, &s) || s.session != session || s.ticket != ticket || s.target != TG_RC_FOXHUNT) return -1;
        if (!tg_rc_live(&s) || tg_rc_now(&now) || now >= s.expires_ms) {
            tg_rc_update(dir, &s, TG_RC_CANCEL, TG_RC_FOXHUNT, ticket);
            return -1;
        }
        if (!s.front) {
            if (!tg_rc_update(dir, &s, TG_RC_ACCEPT, TG_RC_FOXHUNT, ticket)) {
                *grant = ticket;
                return 0;
            }
            if (errno != EWOULDBLOCK && errno != ESTALE) return -1;
        }
        usleep(40000);
    }
}

static inline int fh_select(int dir, uint64_t *grant) {
    tg_rc_state s;
    return tg_rc_read(dir, &s) ? -1 : fh_select_from(dir, grant, s);
}

static inline int fh_yield(int dir, uint64_t grant) {
    for (int i = 0; i < 25; i++) {
        tg_rc_state s;
        if (tg_rc_read(dir, &s) || s.front != TG_RC_FOXHUNT || s.grant != grant) return -1;
        if (s.owner) return -1;
        if (!tg_rc_update(dir, &s, TG_RC_YIELD, TG_RC_FOXHUNT, grant)) return 0;
        if (errno != EWOULDBLOCK && errno != ESTALE) return -1;
        usleep(10000);
    }
    return -1;
}

static inline void fh_yield_orphan(int dir, uint64_t grant) {
    int ui = openat(dir, "foxhunt", O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (ui < 0) return;
    if (!flock(ui, LOCK_EX | LOCK_NB)) fh_yield(dir, grant);
    close(ui);
}

static inline int fh_worker_admit(const char *token) {
    uint64_t lease;
    char extra;
    if (sscanf(token, "%" SCNu64 "%c", &lease, &extra) != 1 || !lease) return -1;
    int dir = fh_data();
    if (dir < 0) return -1;
    tg_rc_state s;
    int ok = !tg_rc_worker(dir, 4, TG_RC_FOXHUNT, lease) && !tg_rc_read(dir, &s) &&
             s.lease == lease && !s.ticket && !s.draining && tg_rc_live(&s);
    close(dir);
    return ok ? 0 : -1;
}
#endif
