#include "tg_radio_session.h"
#include "tg_radiomanager_contract.h"
#include "view/manager.h"
#include <stdlib.h>

enum { LEASE_FD = 4 };
static int data = -1, restoring;
static tg_rc_state saved;

static int read_guard(const char *path, char *buf, size_t size, struct stat *st) {
    int fd = tg_rc_session_open(path, 0);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, size);
    int ok = n > 0 && (size_t)n < size && !memchr(buf, 0, n) && !fstat(fd, st) &&
             S_ISREG(st->st_mode) && st->st_nlink == 1 && n == st->st_size;
    close(fd);
    if (ok) buf[n] = 0;
    return ok;
}

static int analog_safe(void) {
    struct stat st;
    uint64_t now, grant, sample;
    char text[96], expected[96];
    if (!read_guard(TG_PATH_RM_ANALOG_GUARD, text, sizeof text, &st) ||
        sscanf(text, "%" SCNu64 " %" SCNu64, &grant, &sample) != 2 || grant != saved.grant || !sample ||
        tg_rc_now(&now) || sample > now || now - sample > TG_LIMIT_RM_ANALOG_GUARD_MS) return 0;
    snprintf(expected, sizeof expected, "%" PRIu64 " %" PRIu64 " 1\n", grant, sample);
    if (strcmp(text, expected)) return 0;
    int fd = tg_rc_session_open(TG_PATH_RM_ANALOG_FLYING, 0);
    if (fd < 0) return errno == ENOENT;
    close(fd);
    return 0;
}

static int fox_safe(void) {
    struct stat st;
    struct timespec now;
    char text[192], boot[38], expected[192];
    if (!read_guard(TG_PATH_RM_FOXHUNT_GUARD, text, sizeof text, &st) || clock_gettime(CLOCK_REALTIME, &now)) return 0;
    int64_t age = (now.tv_sec - st.st_mtim.tv_sec) * INT64_C(1000000000) + now.tv_nsec - st.st_mtim.tv_nsec;
    if (age < 0 || age > TG_LIMIT_RM_FOXHUNT_GUARD_MS * INT64_C(1000000)) return 0;
    int fd = open(TG_PATH_BOOT_ID, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    ssize_t n = read(fd, boot, sizeof boot);
    close(fd);
    if (n != 37 || boot[36] != '\n') return 0;
    boot[37] = 0;
    snprintf(expected, sizeof expected, "safe=1\nstate=safe\nconnected=0\nmotors=0\nboot=%s", boot);
    return !strcmp(text, expected);
}

int manager_safe(void) {
    tg_rc_state s;
    if (tg_rc_read(data, &s) || s.session != saved.session || s.boot != saved.boot || s.grant != saved.grant ||
        s.lease != saved.lease || s.owner != saved.owner || s.obligations != saved.obligations ||
        s.lock_ino != saved.lock_ino || s.gate_ino != saved.gate_ino) {
        fprintf(stderr, "radio: journal unreadable or lease changed\n");
        return 0;
    }
    if (!tg_rc_live(&s)) {
        fprintf(stderr, "radio: session authority no longer live\n");
        return 0;
    }
    if (!restoring && (s.draining || s.ticket || s.recovering)) {
        fprintf(stderr, "radio: admission closed for drain, handoff or recovery\n");
        return 0;
    }
    int safe = s.owner == TG_RC_ANALOG ? analog_safe() : fox_safe();
    if (!safe) fprintf(stderr, "radio: %s guard unavailable, expired or unsafe\n", s.owner == TG_RC_ANALOG ? "Analog" : "Fox Hunt");
    return safe;
}

static int inactive(void) {
    struct stat st;
    if (!fstatat(data, TG_FILE_RADIO_PENDING, &st, AT_SYMLINK_NOFOLLOW) || errno != ENOENT) return 0;
    int fd = tg_rc_session_open(TG_PATH_RUN "/" TG_FILE_RADIO_AUTHORITY, 0);
    if (fd < 0) return errno == ENOENT;
    struct flock beat = { .l_type = F_RDLCK, .l_whence = SEEK_SET, .l_len = 1 };
    int idle = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
               !fcntl(fd, F_GETLK, &beat) && beat.l_type == F_UNLCK;
    close(fd);
    return idle;
}

static int restore_fd(uint64_t next_boot) {
    struct stat held, named;
    uint64_t ino = saved.gate_ino;
    int gate = tg_rc_lock(data, TG_FILE_RADIO_GATE, 0, &ino);
    if (gate < 0) return -1;
    if (next_boot) {
        tg_rc_state current;
        if (tg_rc_boot() != next_boot || !inactive() || tg_rc_read(data, &current) ||
            memcmp(&current, &saved, sizeof saved)) return tg_rc_close(gate, -1);
    }
    if (fstat(LEASE_FD, &held) || fstatat(data, TG_FILE_RADIO_LOCK, &named, AT_SYMLINK_NOFOLLOW) ||
        !S_ISREG(held.st_mode) || held.st_nlink != 1 || held.st_dev != named.st_dev ||
        held.st_ino != named.st_ino || held.st_ino != saved.lock_ino) return tg_rc_close(gate, -1);
    ino = saved.lock_ino;
    int probe = tg_rc_lock(data, TG_FILE_RADIO_LOCK, 0, &ino);
    if (probe >= 0) { close(probe); return tg_rc_close(gate, -1); }
    if (errno != EWOULDBLOCK || flock(LEASE_FD, LOCK_EX | LOCK_NB)) return tg_rc_close(gate, -1);
    return tg_rc_close(gate, fcntl(LEASE_FD, F_SETFD, FD_CLOEXEC));
}

static int reconcile(void) {
    uint64_t boot = tg_rc_boot();
    if (!boot || !saved.boot || boot == saved.boot || !saved.session || !saved.draining ||
        restore_fd(boot) || radio_stable(saved.owner == TG_RC_ANALOG, NULL) || restore_fd(boot)) return 1;
    fprintf(stderr, "radio: local runtime observed on new boot; aircraft and remote links not checked\n");
    return 0;
}

static int load(void) {
    char path[512];
    ssize_t n = readlink("/proc/self/exe", path, sizeof path);
    if (n <= 0 || n >= (ssize_t)sizeof path) return -1;
    path[n] = 0;
    char *slash = strrchr(path, '/');
    if (!slash || (size_t)(slash + 1 - path) + sizeof TG_FILE_RM_HOOK > sizeof path) return -1;
    strcpy(slash + 1, TG_FILE_RM_HOOK);
    return radio_load(path, NULL);
}

int main(int argc, char **argv) {
    if (argc != 4 || fcntl(LEASE_FD, F_GETFD) < 0) return 2;
    enum tg_rc_role role = !strcmp(argv[2], "1") ? TG_RC_ANALOG : !strcmp(argv[2], "2") ? TG_RC_FOXHUNT : TG_RC_NONE;
    int quiet = !strcmp(argv[1], "quiet");
    int passive = !strcmp(argv[1], "reconcile");
    restoring = !strcmp(argv[1], "restore");
    if (!role || (quiet && role != TG_RC_ANALOG) || (!quiet && !restoring && !passive && strcmp(argv[1], "load"))) return 2;
    data = tg_rc_session_open(TG_PATH_DATA, O_DIRECTORY);
    if (data < 0 || tg_rc_read(data, &saved) || saved.owner != role || saved.obligations != (role == TG_RC_ANALOG)) return 1;
    char lease[32];
    snprintf(lease, sizeof lease, "%" PRIu64, saved.lease);
    if (strcmp(argv[3], lease)) return 1;
    if (passive) return reconcile();
    if ((restoring ? restore_fd(0) : tg_rc_worker(data, LEASE_FD, role, saved.lease)) || !manager_safe()) {
        fprintf(stderr, "radio: %s refused: lease, authority or safety guard unconfirmed\n", argv[1]);
        return 1;
    }
    int rc = restoring ? radio_restore(role == TG_RC_ANALOG) : quiet ? gfsk_quiet() : load();
    if (rc || !manager_safe()) {
        fprintf(stderr, "radio: %s unconfirmed\n", argv[1]);
        return 1;
    }
    if (restoring) fprintf(stderr, "radio: local restart confirmed; aircraft and remote links not checked\n");
    return 0;
}
