#include <assert.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static time_t seconds = 1;
static int clock_read(clockid_t clock, struct timespec *ts) {
    assert(clock == CLOCK_BOOTTIME);
    *ts = (struct timespec){ .tv_sec = seconds };
    return 0;
}

static int fail_sync;
static int sync_file(int fd) {
    if (fail_sync && !--fail_sync) return -1;
    return fsync(fd);
}

#define clock_gettime clock_read
#define fsync sync_file
#include "tg_radio_coord.h"
#undef fsync
#undef clock_gettime

static int dir;
static tg_rc_state s;
#define STEP(op, actor, arg) tg_rc_update(dir, &s, TG_RC_##op, TG_RC_##actor, arg)

static void handoff(void) {
    assert(tg_rc_read(dir, &s) < 0);
    assert(tg_rc_provision(dir) == 0);
    assert(tg_rc_provision(dir) < 0);
    assert(tg_rc_read(dir, &s) == 0);
    assert(STEP(REQUEST, ANALOG, 0) < 0);
    assert(STEP(START, NONE, 42) == 0);
    tg_rc_state old = s;
    assert(STEP(REQUEST, ANALOG, 0) == 0);
    assert(tg_rc_update(dir, &old, TG_RC_REQUEST, TG_RC_FOXHUNT, 0) < 0 && errno == ESTALE);
    assert(STEP(REQUEST, FOXHUNT, 0) < 0);
    uint64_t expired = s.ticket;
    seconds += TG_LIMIT_RADIO_HANDOFF_MS / 1000 + 1;
    assert(STEP(ACCEPT, ANALOG, expired) < 0 && errno == ETIMEDOUT);
    assert(STEP(REQUEST, ANALOG, 0) == 0);
    assert(STEP(ACCEPT, ANALOG, expired) < 0);
    assert(STEP(CANCEL, FOXHUNT, s.ticket) < 0);
    assert(STEP(CANCEL, ANALOG, s.ticket) == 0);
    assert(STEP(REQUEST, ANALOG, 0) == 0);
    assert(STEP(ACCEPT, ANALOG, s.ticket) == 0);
    assert(STEP(TAKE, FOXHUNT, 0) < 0);
    fail_sync = 1;
    assert(STEP(TAKE, ANALOG, 7) < 0);
    fail_sync = 0;
    assert(tg_rc_read(dir, &s) == 0 && !s.owner);
    int fd = STEP(TAKE, ANALOG, 7);
    assert(fd >= 0 && (fcntl(fd, F_GETFD) & FD_CLOEXEC));
    assert(STEP(TAKE, ANALOG, 0) < 0);
    assert(STEP(REQUEST, FOXHUNT, 0) == 0);
    assert(STEP(ACCEPT, FOXHUNT, s.ticket) < 0);
    assert(STEP(YIELD, ANALOG, s.grant) < 0);
    assert(STEP(CONFIRM, ANALOG, s.lease) < 0);
    assert(close(fd) == 0);
    int impostor = openat(dir, TG_FILE_RADIO_LOCK, O_RDWR | O_CLOEXEC);
    assert(impostor >= 0);
    assert(STEP(CANCEL, FOXHUNT, s.ticket) == 0);
    assert(tg_rc_worker(dir, impostor, TG_RC_ANALOG, s.lease) < 0);
    close(impostor);
    assert(STEP(REQUEST, FOXHUNT, 0) == 0);
    assert(STEP(CONFIRM, ANALOG, s.lease) == 0);
    assert(STEP(TAKE, ANALOG, 0) < 0);
    assert(STEP(ACCEPT, FOXHUNT, s.ticket) < 0);
    assert(STEP(YIELD, ANALOG, s.grant + 1) < 0);
    assert(STEP(YIELD, ANALOG, s.grant) == 0);
    assert(STEP(ACCEPT, FOXHUNT, s.ticket) == 0);
}

static void worker(char **argv) {
    int fd = atoi(argv[1]), input = atoi(argv[2]), output = atoi(argv[3]);
    assert(tg_rc_read(dir, &s) == 0);
    assert(tg_rc_worker(dir, fd, TG_RC_FOXHUNT, s.lease) == 0);
    assert(fcntl(fd, F_GETFD) & FD_CLOEXEC);
    assert(tg_rc_worker(dir, fd, TG_RC_ANALOG, s.lease) < 0);
    assert(tg_rc_worker(dir, fd, TG_RC_FOXHUNT, s.lease - 1) < 0);
    assert(tg_rc_worker(dir, input, TG_RC_FOXHUNT, s.lease) < 0);
    char b;
    assert(write(output, "!", 1) == 1);
    assert(read(input, &b, 1) == 1);
}

static void inherited(const char *exe) {
    int fd = STEP(TAKE, FOXHUNT, 9);
    assert(fd >= 0);
    uint64_t original = s.lease;
    int ready[2], done[2];
    assert(pipe(ready) == 0 && pipe(done) == 0);
    pid_t p = fork();
    assert(p >= 0);
    if (!p) {
        close(ready[0]); close(done[1]);
        char a[16], b[16], c[16];
        snprintf(a, sizeof a, "%d", fd);
        snprintf(b, sizeof b, "%d", done[0]);
        snprintf(c, sizeof c, "%d", ready[1]);
        assert(fcntl(fd, F_SETFD, 0) == 0);
        execl(exe, exe, a, b, c, (char *)NULL);
        _exit(127);
    }
    close(ready[1]); close(done[0]); close(fd);
    char b;
    assert(read(ready[0], &b, 1) == 1);
    assert(STEP(RECOVER, FOXHUNT, original) < 0 && errno == EWOULDBLOCK);
    assert(STEP(CONFIRM, FOXHUNT, original) < 0);
    assert(STEP(REQUEST, ANALOG, 0) == 0);
    uint64_t pending = s.ticket;
    assert(STEP(DRAIN, NONE, 0) == 0);
    assert(STEP(ACCEPT, ANALOG, pending) < 0);
    assert(STEP(DRAINED, NONE, 0) < 0);
    assert(STEP(START, NONE, 43) < 0);
    assert(write(done[1], "!", 1) == 1);
    int status;
    assert(waitpid(p, &status, 0) == p && WIFEXITED(status) && !WEXITSTATUS(status));
    close(done[1]); close(ready[0]);
    assert(tg_rc_read(dir, &s) == 0 && s.obligations == 9 && s.boot == 42);
    assert(STEP(RECOVER, ANALOG, original) < 0);
    int recovery = STEP(RECOVER, FOXHUNT, original);
    assert(recovery >= 0 && s.lease != original);
    close(recovery);
    assert(STEP(CONFIRM, FOXHUNT, original) < 0);
    fail_sync = 1;
    assert(STEP(CONFIRM, FOXHUNT, s.lease) < 0);
    fail_sync = 0;
    assert(tg_rc_read(dir, &s) == 0 && s.owner == TG_RC_FOXHUNT);
    assert(STEP(CONFIRM, FOXHUNT, s.lease) == 0);
    assert(STEP(TAKE, FOXHUNT, 0) < 0);
    assert(STEP(DRAINED, NONE, 0) < 0);
    assert(STEP(YIELD, FOXHUNT, s.grant) == 0);
    assert(STEP(DRAINED, NONE, 0) == 0);
    tg_rc_state old = s;
    assert(STEP(START, NONE, 43) == 0 && s.session != old.session);
    assert(tg_rc_update(dir, &old, TG_RC_DRAIN, TG_RC_NONE, 0) < 0);
    assert(STEP(ACCEPT, ANALOG, pending) < 0);
}

static void race(void) {
    assert(STEP(REQUEST, ANALOG, 0) == 0);
    assert(STEP(ACCEPT, ANALOG, s.ticket) == 0);
    pid_t contenders[8];
    int start[2];
    assert(pipe(start) == 0);
    for (int i = 0; i < 8; i++) {
        contenders[i] = fork();
        assert(contenders[i] >= 0);
        if (!contenders[i]) {
            close(start[1]);
            char b;
            assert(read(start[0], &b, 1) == 0);
            int fd = STEP(TAKE, ANALOG, 1);
            if (fd >= 0) _exit(1);
            assert(errno == EWOULDBLOCK || errno == ESTALE);
            _exit(0);
        }
    }
    close(start[0]); close(start[1]);
    int wins = 0;
    for (int i = 0; i < 8; i++) {
        int status;
        assert(waitpid(contenders[i], &status, 0) == contenders[i] && WIFEXITED(status));
        wins += WEXITSTATUS(status);
    }
    assert(wins == 1);
    assert(tg_rc_read(dir, &s) == 0 && s.owner == TG_RC_ANALOG);
    assert(STEP(TAKE, ANALOG, 0) < 0);
    int recovery = STEP(RECOVER, ANALOG, s.lease);
    assert(recovery >= 0 && s.recovering);
    assert(tg_rc_worker(dir, recovery, TG_RC_ANALOG, s.lease) < 0);
    close(recovery);
    assert(STEP(CONFIRM, ANALOG, s.lease) == 0);
    assert(STEP(YIELD, ANALOG, s.grant) == 0);
}

static void corrupt(void) {
    assert(STEP(REQUEST, ANALOG, 0) == 0);
    assert(STEP(ACCEPT, ANALOG, s.ticket) == 0);
    fail_sync = 2;
    assert(STEP(TAKE, ANALOG, 2) < 0);
    assert(tg_rc_read(dir, &s) == 0 && s.owner == TG_RC_ANALOG);
    assert(STEP(TAKE, ANALOG, 2) < 0);
    int restore = STEP(RECOVER, ANALOG, s.lease);
    assert(restore >= 0);
    close(restore);
    assert(STEP(CONFIRM, ANALOG, s.lease) == 0);
    assert(renameat(dir, TG_FILE_RADIO_LOCK, dir, "displaced") == 0);
    int fd = openat(dir, TG_FILE_RADIO_LOCK, O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0);
    close(fd);
    assert(STEP(TAKE, ANALOG, 0) < 0 && errno == ESTALE);
    fd = openat(dir, TG_FILE_RADIO_JOURNAL, O_WRONLY);
    assert(fd >= 0 && pwrite(fd, "a", 1, 4) == 1);
    close(fd);
    assert(tg_rc_read(dir, &s) < 0 && errno == EBADMSG);
    assert(STEP(DRAINED, NONE, 0) < 0);
    assert(unlinkat(dir, TG_FILE_RADIO_JOURNAL, 0) == 0);
    assert(tg_rc_read(dir, &s) < 0 && tg_rc_provision(dir) < 0);
}

int main(int argc, char **argv) {
    dir = open(".", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    assert(dir >= 0);
    if (argc == 4) worker(argv);
    else {
        handoff();
        inherited(argv[0]);
        race();
        corrupt();
    }
    close(dir);
    return 0;
}
