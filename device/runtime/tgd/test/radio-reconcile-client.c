#include <stdlib.h>
#include "../radio_reconcile.h"

#define OLD_BOOT "00000000-0000-4000-8000-000000000001"

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    int dir = open(".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    tg_rc_state s;
    if (dir >= 0 && !strcmp(argv[1], "provision")) return tg_rc_provision(dir) ? 2 : 0;
    if (dir < 0 || tg_rc_read(dir, &s)) return 2;
    if (!strcmp(argv[1], "prior") && (argc == 4 || argc == 5)) {
        enum tg_rc_role role = !strcmp(argv[2], "analog") ? TG_RC_ANALOG : TG_RC_FOXHUNT;
        uint64_t boot = !strcmp(argv[3], "current") ? tg_rc_boot() : rr_boot_hash(OLD_BOOT, 36);
        if (!s.draining || tg_rc_update(dir, &s, TG_RC_START, TG_RC_NONE, boot) ||
            tg_rc_update(dir, &s, TG_RC_REQUEST, role, 0) || tg_rc_update(dir, &s, TG_RC_ACCEPT, role, s.ticket)) return 2;
        if (argc == 5 && !strcmp(argv[4], "front-only")) { printf("0\n"); return 0; }
        uint64_t obligations = role == TG_RC_ANALOG;
        if (!strcmp(argv[3], "wrong")) obligations ^= 1;
        int fd = tg_rc_update(dir, &s, TG_RC_TAKE, role, obligations);
        if (fd < 0) return 2;
        close(fd);
        if (argc == 5 && tg_rc_update(dir, &s, TG_RC_REQUEST, role == TG_RC_ANALOG ? TG_RC_FOXHUNT : TG_RC_ANALOG, 0)) return 2;
        printf("%" PRIu64 "\n", s.lease);
        return 0;
    }
    if (!strcmp(argv[1], "hold")) {
        int fd = openat(dir, TG_FILE_RADIO_LOCK, O_RDWR | O_CLOEXEC);
        if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB)) return 2;
        printf("held\n");
        fflush(stdout);
        pause();
        return 0;
    }
    if (!strcmp(argv[1], "state")) {
        printf("owner=%" PRIu64 " front=%" PRIu64 " lease=%" PRIu64 " draining=%" PRIu64 " ticket=%" PRIu64 "\n", s.owner, s.front, s.lease, s.draining, s.ticket);
        return 0;
    }
    return 2;
}
