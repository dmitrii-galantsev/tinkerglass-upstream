#ifndef ANALOG_UI_COORD_H
#define ANALOG_UI_COORD_H

#include "coord.h"
#include "tgc.h"

static int data_fd = -1;
static int ui_fd = -1;
static uint64_t ui_grant;
static char leave_path[TGC_PATH_MAX];

static int ui_current(void) {
    tg_rc_state s;
    return files_missing(leave_path) && !tg_rc_read(data_fd, &s) && analog_selected(&s, ui_grant);
}

static int ui_command(const char *path, const char *line) {
    return ui_current() ? cmd_append(path, line) : -1;
}

static int ui_admitted(void) {
    char req[64];
    uint64_t now;
    if (tg_rc_now(&now)) return 0;
    int n = snprintf(req, sizeof req, "?%" PRIu64 " %" PRIu64 "\n", ui_grant, now);
    if (ftruncate(ui_fd, 0) || pwrite(ui_fd, req, n, 0) != n) return 0;
#ifdef ANALOG_TEST_SESSION
    analog_ui_reply(ui_fd, ui_grant, now + 1, 1);
#endif
    for (int waited = 0; waited < TG_LIMIT_ANALOG_GUARD_MS && ui_current(); waited += 25) {
        char reply;
        if (pread(ui_fd, &reply, 1, 0) != 1 || reply == '-') break;
        if (reply == '+') return 1;
        tgc_sleep_ms(25);
    }
    return 0;
}

static int ui_select(const char *dir, int explicit, uint64_t expected, uint64_t revision, int *switched) {
    char path[TGC_PATH_MAX];
    tgc_path(path, sizeof path, TG_PATH_DATA);
    data_fd = analog_data(path);
    tgc_join(leave_path, sizeof leave_path, dir, TG_FILE_ANALOG_LEAVE);
    tg_rc_state s;
    ui_fd = analog_ui_lock(dir);
    if (data_fd < 0 || ui_fd < 0 || !files_missing(leave_path) ||
        tg_rc_read(data_fd, &s) || s.draining || !tg_rc_live(&s) || (revision && s.revision != revision)) return 0;
    if (s.front == TG_RC_ANALOG) {
        ui_grant = s.grant;
        return (!expected || expected == ui_grant) && ui_admitted();
    }
    if (!explicit || expected) return 0;
    *switched = s.front != TG_RC_NONE;
    tgc_join(path, sizeof path, dir, TG_FILE_ANALOG_CMD);
    int lock = files_lock(path);
    if (lock < 0) return 0;
    int cleared = !unlink(path) || errno == ENOENT;
    close(lock);
    if (!cleared || tg_rc_update(data_fd, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0)) return 0;
    const uint64_t ticket = s.ticket, session = s.session;
    for (;;) {
        uint64_t now;
        if (tg_rc_read(data_fd, &s) || s.session != session || s.ticket != ticket) return 0;
        if (tg_rc_now(&now) || now >= s.expires_ms || !files_missing(leave_path) || !tg_rc_live(&s)) break;
        if (!s.front) {
            if (!tg_rc_update(data_fd, &s, TG_RC_ACCEPT, TG_RC_ANALOG, ticket)) {
                ui_grant = ticket;
                if (ui_admitted()) return 1;
                tg_rc_update(data_fd, &s, TG_RC_YIELD, TG_RC_ANALOG, ticket);
                return 0;
            }
            if (errno != ESTALE && errno != EWOULDBLOCK && errno != EBUSY) break;
        }
        tgc_sleep_ms(50);
    }
    tg_rc_update(data_fd, &s, TG_RC_CANCEL, TG_RC_ANALOG, ticket);
    return 0;
}

#endif
