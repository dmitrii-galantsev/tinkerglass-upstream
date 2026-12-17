#include "tg_radio_coord.h"

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    int data = open(argv[1], O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    tg_rc_state s;
    if (!strcmp(argv[2], "start")) return tg_rc_provision(data) || tg_rc_read(data, &s) || tg_rc_update(data, &s, TG_RC_START, TG_RC_NONE, 1);
    if (tg_rc_read(data, &s)) return 1;
    if (!strcmp(argv[2], "revision")) { printf("%" PRIu64, s.revision); return 0; }
    if (!strcmp(argv[2], "analog")) {
        if (tg_rc_update(data, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0) || tg_rc_update(data, &s, TG_RC_ACCEPT, TG_RC_ANALOG, s.ticket)) return 1;
        printf("%" PRIu64, s.grant);
        return 0;
    }
    if (!strcmp(argv[2], "peer")) return tg_rc_update(data, &s, TG_RC_REQUEST, TG_RC_FOXHUNT, 0);
    if (!strcmp(argv[2], "drain")) return tg_rc_update(data, &s, TG_RC_DRAIN, TG_RC_NONE, 0);
    if (!strcmp(argv[2], "selected")) return s.front != TG_RC_ANALOG || s.owner != TG_RC_NONE;
    return 2;
}
