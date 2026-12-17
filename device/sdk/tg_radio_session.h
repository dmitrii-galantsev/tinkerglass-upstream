#ifndef TG_RADIO_SESSION_H
#define TG_RADIO_SESSION_H

#include "tg_radio_coord.h"
#ifdef TG_HOST
#include <stdlib.h>
#endif

static inline uint64_t tg_rc_boot(void) {
    char id[38];
    int fd = open(TG_PATH_BOOT_ID, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    ssize_t n = read(fd, id, sizeof id);
    close(fd);
    if (n != 37 || id[36] != '\n') return 0;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (int i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') return 0;
        } else if (!id[i] || !strchr("0123456789abcdef", id[i])) return 0;
        hash = (hash ^ (unsigned char)id[i]) * UINT64_C(1099511628211);
    }
    return hash;
}

static inline int tg_rc_authority_line(char *buf, size_t size, const tg_rc_state *s, pid_t pid) {
    return snprintf(buf, size, "RC%d %016" PRIx64 " %016" PRIx64 " %ld\n",
                    TG_RADIO_COORD_VERSION, s->boot, s->session, (long)pid);
}

static inline int tg_rc_session_open(const char *path, int flags) {
#ifdef TG_HOST
    char rooted[4096];
    const char *root = getenv("TG_ROOT");
    if (!root || !*root || snprintf(rooted, sizeof rooted, "%s%s", root, path) >= (int)sizeof rooted) return -1;
    path = rooted;
#endif
    return open(path, flags | O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
}

static inline int tg_rc_live(const tg_rc_state *s) {
    if (!s || !s->session || !s->boot || s->boot != tg_rc_boot()) return 0;
    int dir = tg_rc_session_open(TG_PATH_DATA, O_DIRECTORY);
    if (dir < 0) return 0;
    tg_rc_state current;
    int ok = !tg_rc_read(dir, &current) && current.session == s->session && current.boot == s->boot;
    close(dir);
    if (!ok) return 0;
    int fd = tg_rc_session_open(TG_PATH_RUN "/" TG_FILE_RADIO_AUTHORITY, 0);
    if (fd < 0) return 0;
    struct flock beat = { .l_type = F_RDLCK, .l_whence = SEEK_SET, .l_len = 1 };
    struct stat st;
    char text[96], want[96];
    uint64_t now;
    int live = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
               !fcntl(fd, F_GETLK, &beat) && beat.l_type == F_WRLCK && beat.l_start == 0 &&
               beat.l_len > 0 && beat.l_pid > 0 && !tg_rc_now(&now) &&
               now >= (uint64_t)beat.l_len && now - (uint64_t)beat.l_len < TG_LIMIT_RADIO_AUTHORITY_MS;
    if (live) {
        int n = tg_rc_authority_line(want, sizeof want, s, beat.l_pid);
        live = n > 0 && n < (int)sizeof want && read(fd, text, sizeof text) == n && !memcmp(text, want, n);
    }
    close(fd);
    return live;
}
#endif
