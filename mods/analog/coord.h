#ifndef ANALOG_COORD_H
#define ANALOG_COORD_H

#include "gen/tg_analog_contract.h"
#include "files_lock.h"
#ifdef ANALOG_TEST_SESSION
#include "tg_radio_coord.h"
static inline int tg_rc_live(const tg_rc_state *s) { return s->boot == 1 && s->session != 0; }
#else
#include "tg_radio_session.h"
#endif

typedef struct {
    uint64_t grant, sampled, release_ticket;
    int quiet, leaving;
} analog_guard;

static inline int analog_data(const char *path) {
    return open(path, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
}

static inline int analog_ui_open(const char *dir) {
    char path[TG_LIMIT_MAX_PATH];
    if (snprintf(path, sizeof path, "%s/" TG_FILE_ANALOG_UI_LOCK, dir) >= (int)sizeof path) return -1;
    return open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
}

static inline int analog_ui_lock(const char *dir) {
    int fd = analog_ui_open(dir);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB)) return tg_rc_close(fd, -1);
    return fd;
}

static inline int analog_ui_reply(int fd, uint64_t grant, uint64_t sample, int allow) {
    char text[64];
    uint64_t wanted, after;
    ssize_t n = pread(fd, text, sizeof text - 1, 0);
    if (n <= 0) return 0;
    text[n] = 0;
    if (sscanf(text, "?%" SCNu64 " %" SCNu64, &wanted, &after) != 2 || wanted != grant || (allow && sample <= after)) return 0;
    return pwrite(fd, allow ? "+" : "-", 1, 0) == 1;
}

static inline int analog_selected(const tg_rc_state *s, uint64_t grant) {
    return s->front == TG_RC_ANALOG && s->grant == grant && !s->draining && !s->ticket && !s->recovering && tg_rc_live(s);
}

static inline int analog_fresh(uint64_t sampled) {
    uint64_t now;
    return sampled && !tg_rc_now(&now) && now >= sampled && now - sampled <= TG_LIMIT_ANALOG_GUARD_MS;
}

static inline int analog_worker(int dir, int fd, uint64_t lease) {
    tg_rc_state s;
    return tg_rc_worker(dir, fd, TG_RC_ANALOG, lease) == 0 && !tg_rc_read(dir, &s) &&
           s.lease == lease && analog_selected(&s, s.grant);
}

#endif
