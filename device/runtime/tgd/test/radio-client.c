#include "tg_radio_session.h"

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    int dir = open(".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    tg_rc_state s;
    if (dir < 0 || tg_rc_read(dir, &s)) return 2;
    if (!strcmp(argv[1], "stale")) {
        if (!s.draining) return 2;
        s.draining = 0;
        s.revision--;
        return tg_rc_update(dir, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0) < 0 && errno == ESTALE ? 1 : 0;
    }
    if (!strcmp(argv[1], "live")) {
        if (!tg_rc_live(&s)) return 1;
        s.session++;
        if (tg_rc_live(&s)) return 2;
        s.session--;
        s.boot++;
        return tg_rc_live(&s) ? 2 : 0;
    }
    if (!strcmp(argv[1], "drained")) return tg_rc_update(dir, &s, TG_RC_DRAINED, TG_RC_NONE, 0) != 0;
    if (!strcmp(argv[1], "prior-front") || !strcmp(argv[1], "prior-owner")) {
        if (tg_rc_update(dir, &s, TG_RC_START, TG_RC_NONE, tg_rc_boot() ^ 1) ||
            tg_rc_update(dir, &s, TG_RC_REQUEST, TG_RC_FOXHUNT, 0) ||
            tg_rc_update(dir, &s, TG_RC_ACCEPT, TG_RC_FOXHUNT, s.ticket)) return 2;
        if (!strcmp(argv[1], "prior-front")) return 0;
        return tg_rc_update(dir, &s, TG_RC_TAKE, TG_RC_FOXHUNT, 1) < 0;
    }
    if (!strcmp(argv[1], "prior-dirty"))
        return !(s.boot != tg_rc_boot() && s.owner == TG_RC_FOXHUNT && s.obligations == 1 && s.draining);
    if (!strcmp(argv[1], "take")) {
        if (!tg_rc_live(&s) || tg_rc_update(dir, &s, TG_RC_REQUEST, TG_RC_FOXHUNT, 0) ||
            tg_rc_update(dir, &s, TG_RC_ACCEPT, TG_RC_FOXHUNT, s.ticket)) return 2;
        int fd = tg_rc_update(dir, &s, TG_RC_TAKE, TG_RC_FOXHUNT, 1);
        return fd < 0;
    }
    if (!strcmp(argv[1], "recover")) {
        if (!s.draining || !s.owner) return 2;
        int fd = tg_rc_update(dir, &s, TG_RC_RECOVER, TG_RC_FOXHUNT, s.lease);
        if (fd < 0 || close(fd) || tg_rc_update(dir, &s, TG_RC_CONFIRM, TG_RC_FOXHUNT, s.lease)) return 2;
        return tg_rc_update(dir, &s, TG_RC_YIELD, TG_RC_FOXHUNT, s.grant) != 0;
    }
    return 2;
}
