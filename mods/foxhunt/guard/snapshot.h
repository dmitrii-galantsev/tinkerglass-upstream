#ifndef FH_GUARD_SNAPSHOT_H
#define FH_GUARD_SNAPSHOT_H

#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "tg_contract.h"
#include "tg_foxhunt_contract.h"

static inline int fh_guard_safe(const char *path, struct timespec *mtime) {
    static const char prefix[] = "safe=1\nstate=safe\nconnected=0\nmotors=0\nboot=";
    char text[sizeof prefix + 37], boot[38];
    struct stat st;
    struct timespec wall;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return 0;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size == (off_t)sizeof text - 1 &&
             read(fd, text, sizeof text) == (ssize_t)sizeof text - 1 && !memcmp(text, prefix, sizeof prefix - 1);
    close(fd);
    if (!ok || clock_gettime(CLOCK_REALTIME, &wall)) return 0;
    int64_t age = (wall.tv_sec - st.st_mtim.tv_sec) * INT64_C(1000000000) + wall.tv_nsec - st.st_mtim.tv_nsec;
    if (age < 0 || age > TG_LIMIT_FOXHUNT_GUARD_MS * INT64_C(1000000)) return 0;
    fd = open(TG_PATH_BOOT_ID, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    ok = read(fd, boot, sizeof boot) == 37 && boot[36] == '\n' && !memcmp(text + sizeof prefix - 1, boot, 37);
    close(fd);
    if (mtime) *mtime = st.st_mtim;
    return ok;
}

#endif
