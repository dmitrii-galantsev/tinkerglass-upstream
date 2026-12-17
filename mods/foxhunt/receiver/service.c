// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "service.h"
#include "../radio/fh_coord.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "files_lock.h"
#include "tg_contract.h"
#include "tg_foxhunt_contract.h"
#include "../phaselog/options.h"
#include "../guard/snapshot.h"
#if defined(TG_HOST) && defined(FH_TEST_MANAGER)
static int tg_rm_available(void);
static int tg_rm_run(int fd, enum tg_rc_role role, uint64_t lease, const char *operation);
#else
#include "tg_radio_manager.h"
#endif

#define POLL_MS 40
#define QUIT_MS 800
#define LEASE_STALE_MS (TG_LIMIT_ANALOG_HOLD_STALE_S * 1000)

typedef struct {
    char cmd[340], status[340], hold[340], service[340], guard[340], owner[340], levels[340];
} paths_t;
static paths_t P;

static void init_paths(const char *dir) {
    snprintf(P.cmd, sizeof P.cmd, "%s/%s", dir, TG_FILE_ANALOG_CMD);
    snprintf(P.status, sizeof P.status, "%s/%s", dir, TG_FILE_ANALOG_STATUS);
    snprintf(P.hold, sizeof P.hold, "%s/%s", dir, TG_FILE_ANALOG_HOLD_LOCK);
    snprintf(P.service, sizeof P.service, "%s/%s", dir, TG_FILE_ANALOG_SERVICE_LOCK);
    snprintf(P.guard, sizeof P.guard, "%s/%s", dir, TG_FILE_ANALOG_FLYING);
    snprintf(P.owner, sizeof P.owner, "%s/%s", dir, TG_FILE_FOXHUNT_RADIO_OWNER);
    snprintf(P.levels, sizeof P.levels, "%s/%s", dir, TG_FILE_ANALOG_LEVELS);
}

static int64_t mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void say(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    fprintf(stderr, "foxhunt_radio: ");
    vfprintf(stderr, fmt, a);
    fputc('\n', stderr);
    va_end(a);
}

static int read_file(const char *path, char *out, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t k = read(fd, out, n - 1);
    close(fd);
    if (k < 0) return -1;
    out[k] = 0;
    return (int)k;
}

static int write_status(const char *text) {
    return files_replace(P.status, text, strlen(text));
}

static int write_failed(const char *reason) {
    char text[128];
    snprintf(text, sizeof text, "state=failed\nlink=0\nreason=%s\n", reason);
    return write_status(text);
}

static int just_locked(const char *path) {
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    int busy = flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    close(fd);
    return busy;
}

static int boot_id(char *out, size_t n) {
    if (read_file(TG_PATH_BOOT_ID, out, n) != 37 || out[36] != '\n') return -1;
    out[strcspn(out, "\r\n")] = 0;
    return 0;
}

typedef struct { struct timespec mtime; int64_t seen_ms; int have; } guard_watch;
static int guard_safe(guard_watch *w) {
    struct timespec mtime;
    if (!fh_guard_safe(P.guard, &mtime)) return 0;
    const int64_t now = mono_ms();
    if (!w->have || mtime.tv_sec != w->mtime.tv_sec || mtime.tv_nsec != w->mtime.tv_nsec) {
        w->mtime = mtime;
        w->seen_ms = now;
        w->have = 1;
    }
    return now - w->seen_ms <= TG_LIMIT_FOXHUNT_GUARD_MS;
}

typedef struct { struct timespec mtime; int64_t seen_ms; int have; } lease_watch;
static int lease_held(lease_watch *w) {
    if (!just_locked(P.hold)) return 0;
    struct stat st;
    if (stat(P.hold, &st) != 0) return 0;
    const int64_t now = mono_ms();
    if (!w->have || st.st_mtim.tv_sec != w->mtime.tv_sec || st.st_mtim.tv_nsec != w->mtime.tv_nsec) {
        w->mtime = st.st_mtim;
        w->seen_ms = now;
        w->have = 1;
    }
    return now - w->seen_ms <= LEASE_STALE_MS;
}

typedef struct {
    int mhz, bw, hb, phase, fallback;
    char holder[32], raw[48];
    struct timespec mtime;
    int64_t deadline;
} hold_req;
static int parse_hold(const char *line, hold_req *r) {
    int mhz, bw, hb = 0, used = 0;
    char holder[32], mode[8] = {0};
    if (sscanf(line, "hold freq %d bw %d holder %31[a-z0-9._-]%n", &mhz, &bw, holder, &used) < 3) return 0;
    const char *p = line + used;
    while (*p == ' ' || *p == '\t') p++;
    int step = 0;
    if (sscanf(p, "hb %d%n", &hb, &step) == 1) {
        if (hb < 0 || hb > 4) return 0;
        p += step;
        while (*p == ' ' || *p == '\t') p++;
    } else hb = 0;
    if (sscanf(p, "%7s", mode) != 1) mode[0] = 0;
    if (mhz < 5470 || mhz > 5969 || (bw != 10 && bw != 20) || !holder[0]) return 0;
    *r = (hold_req){ .mhz = mhz, .bw = bw, .hb = hb, .phase = !strcmp(mode, "phase") };
    snprintf(r->holder, sizeof r->holder, "%s", holder);
    return 1;
}

typedef struct {
    char name[32], options[128], dir[400], live[400], status[440];
    int64_t deadline, stopping;
} phase_job;

static int phase_paths(phase_job *j) {
    const char *root = "";
#ifdef TG_HOST
    if (getenv("TG_ROOT")) root = getenv("TG_ROOT");
#endif
    if (strlen(j->name) < 15 || j->name[8] != '-' || strspn(j->name, "0123456789-") != strlen(j->name)) return -1;
    if (snprintf(j->dir, sizeof j->dir, "%s%s/%s/%s", root, TG_PATH_SD_ROOT, TG_FILE_FOXHUNT_PHASE, j->name) >= (int)sizeof j->dir ||
        snprintf(j->live, sizeof j->live, "%s%s/foxhunt/%s", root, TG_PATH_RUN, TG_FILE_FOXHUNT_PHASE_LIVE) >= (int)sizeof j->live) return -1;
    snprintf(j->status, sizeof j->status, "%s/STATUS", j->dir);
    struct stat st;
    return lstat(j->dir, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}

static int take_cmd(hold_req *out, phase_job *job) {
    int lock = files_lock(P.cmd);
    if (lock < 0) return 0;
    char b[1024];
    int got = read_file(P.cmd, b, sizeof b);
    if (got >= 0 && unlink(P.cmd)) got = -1;
    close(lock);

    if (got <= 0) return 0;
    int have = 0;
    for (char *save = NULL, *l = strtok_r(b, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
        hold_req r;
        if (parse_hold(l, &r)) { *out = r; have = 1; }
        else if (job) {
            char extra;
            phase_options o;
            phase_job pending = { 0 };
            if (sscanf(l, "phase %31[0-9-] %127[0-9,-]%c", pending.name, pending.options, &extra) == 2 &&
                !phase_decode(&o, pending.options) && !phase_paths(&pending)) {
                *job = pending;
                job->deadline = mono_ms() + (o.v[PH_SECONDS] + TG_LIMIT_FOXHUNT_PHASE_GRACE_S) * 1000;
                have = 2;
            } else if (sscanf(l, "stop %31[0-9-]%c", pending.name, &extra) == 1) { *job = pending; have = 3; }
        }
    }
    return have;
}

static int write_owner(void) {
    char boot[64], text[128];
    if (boot_id(boot, sizeof boot) < 0) return -1;
    snprintf(text, sizeof text, "%s\n", boot);
    return files_replace(P.owner, text, strlen(text));
}

static int clear_owner(void) { return unlink(P.owner) == 0 || errno == ENOENT ? 0 : -1; }

typedef struct {
    int dir, fd;
    uint64_t grant, lease;
    guard_watch guard;
    int restored;
} radio_session;

static int admitted(const radio_session *rc) {
    tg_rc_state s;
    return fh_selected(rc->dir, rc->grant, rc->lease, &s);
}

static pid_t spawn_worker(const char *self, const hold_req *r, int lock, phase_job *job, const radio_session *rc) {
    if (!admitted(rc) || rc->fd < 0) return -1;
    char mhz[16], bw[8], hb[8], token[32];
    snprintf(token, sizeof token, "%" PRIu64, rc->lease);
    snprintf(mhz, sizeof mhz, "%d", r->mhz);
    snprintf(bw, sizeof bw, "%d", r->bw);
    snprintf(hb, sizeof hb, "%d", r->hb);
    char *mode = r->fallback ? (char *)"-c" : r->phase ? (char *)"-p" : NULL;
    char *argv[] = { (char *)self, (char *)"hold", (char *)"-f", mhz, (char *)"-b", bw, (char *)"-m", (char *)r->holder, (char *)"-s", P.status,
                     (char *)"-a", hb, (char *)"-r", (char *)r->raw, mode ? mode : token, mode ? token : NULL, NULL };
    pid_t us = getpid(), p = fork();
    if (p == 0) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != us) _exit(127);
        int copy = fcntl(rc->fd, F_DUPFD_CLOEXEC, 5);
        if (copy < 0 || dup2(lock, 3) < 0 || fcntl(3, F_SETFD, 0) < 0 || dup2(copy, 4) < 0) _exit(127);
        for (int fd = 5; fd < 256; fd++) close(fd);
        if (unsetenv("LD_PRELOAD")) _exit(127);
        if (job) {
            execl(self, self, "phase", mhz, bw, job->dir, job->live, job->options, token, (char *)NULL);
            _exit(127);
        }
        execv(self, argv);
        _exit(127);
    }
    return p;
}

static pid_t start_meter(const char *self, hold_req *r, int lock, radio_session *rc, lease_watch *lw, volatile int *stop) {
    while (!*stop && guard_safe(&rc->guard) && lease_held(lw) && admitted(rc)) {
        if (r->fallback) say("raw meter failed; using CP levels for this hold");
        write_status("state=starting\nlink=0\n");
        r->deadline = mono_ms() + TG_PHASE_HUNT_WATCH_MS;
        pid_t p = spawn_worker(self, r, lock, NULL, rc);
        if (p > 0 || !r->phase || r->fallback) return p;
        r->fallback = 1;
    }
    return -1;
}

static int meter_stalled(hold_req *r) {
    struct stat st;
    int64_t now = mono_ms();
    if (!stat(P.status, &st) && (r->mtime.tv_sec != st.st_mtim.tv_sec || r->mtime.tv_nsec != st.st_mtim.tv_nsec)) {
        r->mtime = st.st_mtim;
        r->deadline = now + TG_PHASE_HUNT_WATCH_MS;
    }
    return now >= r->deadline;
}

static void finish(pid_t p) {
    if (p <= 0) return;
    kill(p, SIGTERM);
    for (int64_t end = mono_ms() + QUIT_MS; mono_ms() < end; usleep(10000)) if (waitpid(p, NULL, WNOHANG) == p) return;
    say("hold worker %d does not stop; killing it", (int)p);
    kill(p, SIGKILL);
    while (waitpid(p, NULL, 0) < 0 && errno == EINTR) {}
}

static void finalize(pid_t p, phase_job *job, const char *cut, const char *fail) {
    if (!job->deadline) { finish(p); return; }
    int st = 0;
    pid_t done = 0;
    kill(p, SIGTERM);
    for (int64_t end = mono_ms() + TG_LIMIT_FOXHUNT_PHASE_QUIT_MS; done != p && mono_ms() < end; usleep(10000))
        done = waitpid(p, &st, WNOHANG);
    if (done != p) {
        say("phase worker %d does not stop; killing it", (int)p);
        kill(p, SIGKILL);
        while (waitpid(p, NULL, 0) < 0 && errno == EINTR) {}
    }
    char result[48];
    if (done == p && WIFEXITED(st) && !WEXITSTATUS(st) && cut)
        snprintf(result, sizeof result, "interrupted %s\n", cut);
    else
        snprintf(result, sizeof result, "failed %s\n", fail);
    files_replace(job->status, result, strlen(result));
    say("phase %s: %.*s", job->name, (int)strcspn(result, "\n"), result);
    *job = (phase_job){ 0 };
}

static int manager_restore(radio_session *rc) {
    tg_rc_state s;
    if (tg_rc_read(rc->dir, &s) || s.owner != TG_RC_FOXHUNT || s.grant != rc->grant ||
        s.lease != rc->lease || s.obligations || !tg_rc_live(&s) || !guard_safe(&rc->guard)) return -1;
    static const char pending[] = "restoring\n";
    if (files_replace(P.owner, pending, sizeof pending - 1) ||
        tg_rm_run(rc->fd, TG_RC_FOXHUNT, rc->lease, "restore")) return -1;
    rc->restored = 1;
    return 0;
}

static int manager_load(radio_session *rc) {
    if (write_owner() || !admitted(rc) || !guard_safe(&rc->guard)) return -1;
    rc->restored = 0;
    return tg_rm_run(rc->fd, TG_RC_FOXHUNT, rc->lease, "load");
}

static int restore_radio(radio_session *rc, const char *why) {
    if (rc->fd < 0) return -1;
    say("restoring stock radio: %s", why);
    int ok = (rc->restored || !manager_restore(rc)) && clear_owner() == 0;
    close(rc->fd);
    rc->fd = -1;
    for (int i = 0; ok && i < 25; ++i) {
        tg_rc_state s;
        if (tg_rc_read(rc->dir, &s) || s.lease != rc->lease || s.grant != rc->grant) break;
        if (!tg_rc_update(rc->dir, &s, TG_RC_CONFIRM, TG_RC_FOXHUNT, rc->lease)) {
            rc->lease = 0;
            return 0;
        }
        if (errno != ESTALE && errno != EWOULDBLOCK) break;
        usleep(10000);
    }
    write_failed("restore-unconfirmed");
    return -1;
}

int foxhunt_receiver_recover_at(const char *dir) {
    init_paths(dir);
    int fd = open(P.service, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return 1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) { close(fd); return 0; }
    radio_session rc = { .dir = fh_data(), .fd = -1 };
    tg_rc_state s;
    int result = 1;
    if (rc.dir < 0 || tg_rc_read(rc.dir, &s)) goto out;
    if (!s.owner) {
        if (!files_missing(P.owner)) goto out;
        if (s.front == TG_RC_FOXHUNT) fh_yield_orphan(rc.dir, s.grant);
        result = 0;
        goto out;
    }
    if (s.owner != TG_RC_FOXHUNT || s.obligations || s.recovering || !tg_rc_live(&s) ||
        !guard_safe(&rc.guard) || !tg_rm_available() || !fh_owner_current(P.owner)) goto out;
    rc.fd = tg_rc_update(rc.dir, &s, TG_RC_RECOVER, TG_RC_FOXHUNT, s.lease);
    if (rc.fd < 0) goto out;
    rc.grant = s.grant;
    rc.lease = s.lease;
    if (restore_radio(&rc, "orphan")) goto out;
    write_status("state=digital\nlink=0\n");
    fh_yield_orphan(rc.dir, rc.grant);
    result = 0;
out:
    if (rc.dir >= 0) close(rc.dir);
    close(fd);
    return result;
}

int foxhunt_receiver_recover(void) {
    return foxhunt_receiver_recover_at(TG_PATH_ANALOG_DIR);
}

int foxhunt_receiver_serve_at(const char *dir, volatile int *stop, uint64_t grant) {
    init_paths(dir);
    mkdir(dir, 0755);

    int lock = open(P.service, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock < 0) { say("cannot open service lock: %s", strerror(errno)); return 1; }
    int held = -1;
    for (int i = 0; i < 20; i++) {
        held = flock(lock, LOCK_EX | LOCK_NB);
        if (held == 0) break;
        if (errno != EWOULDBLOCK && errno != EINTR) break;
        usleep(100000);
    }
    if (held != 0) { close(lock); return 0; }

    char self[512];
    ssize_t self_n = readlink("/proc/self/exe", self, sizeof self);
    if (self_n <= 0 || (size_t)self_n >= sizeof self) { close(lock); return 1; }
    self[self_n] = 0;

    radio_session rc = { .dir = fh_data(), .fd = -1, .grant = grant };
    if (rc.dir < 0) { close(lock); return 1; }

    lease_watch lw = { 0 };
    pid_t child = 0;
    int active = 0, failed = 0;
    hold_req cur_req = { 0 };
    phase_job phase = { 0 };

    while (!*stop && admitted(&rc)) {
        int ui = open(dir, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (ui < 0) break;
        int present = flock(ui, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK;
        close(ui);
        if (!present) break;
        if (!active) {
            if (failed && !lease_held(&lw)) failed = 0;
            if (rc.lease || !files_missing(P.owner)) { write_failed("restore-unconfirmed"); break; }
            if (failed || !lease_held(&lw)) { usleep(POLL_MS * 1000); continue; }
            hold_req req;
            if (!take_cmd(&req, NULL)) { usleep(POLL_MS * 1000); continue; }
            if (!guard_safe(&rc.guard)) {
                say("refusing hold: guard state is not safe");
                write_failed("guard");
                failed = 1;
                usleep(POLL_MS * 1000);
                continue;
            }
            tg_rc_state s;
            int available = tg_rm_available();
            if (!available || !fh_selected(rc.dir, grant, 0, &s) ||
                (rc.fd = tg_rc_update(rc.dir, &s, TG_RC_TAKE, TG_RC_FOXHUNT, 0)) < 0) {
                write_failed(available ? "coordination" : "no-manager");
                failed = 1;
                continue;
            }
            rc.lease = s.lease;
            rc.restored = 0;
            write_status("state=starting\nlink=0\n");
            if (*stop || !lease_held(&lw) || manager_load(&rc)) {
                if (restore_radio(&rc, "radio load failed")) break;
                if (!*stop) { write_failed("load"); failed = 1; }
                continue;
            }
            cur_req = req;
            child = start_meter(self, &cur_req, lock, &rc, &lw, stop);
            if (child <= 0) {
                if (restore_radio(&rc, "hold worker did not start")) break;
                write_failed("spawn");
                failed = 1;
                continue;
            }
            active = 1;
            say("holding %d MHz, %d MHz wide for %s", req.mhz, req.bw, req.holder);
            continue;
        }

        const int guard_ok = guard_safe(&rc.guard);
        const int lease_ok = lease_held(&lw);
        if (!guard_ok || !lease_ok) {
            const char *why = !guard_ok ? "guard is no longer safe" : "radio lease ended";
            finalize(child, &phase, !guard_ok ? "guard" : "lease", "worker");
            child = 0;
            if (!guard_ok && !*stop) write_failed("guard");
            if (restore_radio(&rc, why)) break;
            active = 0; cur_req.mhz = 0;
            if (*stop) break;
            if (!guard_ok) failed = 1;
            else write_status("state=digital\nlink=0\n");
            continue;
        }

        if (child > 0) {
            int st = 0;
            int stalled = !phase.deadline && meter_stalled(&cur_req);
            if (stalled) finish(child);
            if (stalled || waitpid(child, &st, WNOHANG) == child) {
                child = 0;
                if (!phase.deadline && cur_req.phase && !cur_req.fallback) {
                    char status[512];
                    if (read_file(P.status, status, sizeof status) > 0) {
                        const char *raw = strstr(status, "\nraw=");
                        if (raw) sscanf(raw + 5, "%47[0-9 ]", cur_req.raw);
                    }
                    cur_req.fallback = 1;
                    child = start_meter(self, &cur_req, lock, &rc, &lw, stop);
                    if (child > 0) continue;
                } else if (phase.deadline && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
                    const char *result = *stop ? "interrupted service\n" : !admitted(&rc) ? "interrupted handoff\n" :
                        !guard_safe(&rc.guard) ? "interrupted guard\n" : !lease_held(&lw) ? "interrupted lease\n" : "done ok\n";
                    files_replace(phase.status, result, strlen(result));
                    phase = (phase_job){ 0 };
                    if (strcmp(result, "done ok\n")) break;
                    child = start_meter(self, &cur_req, lock, &rc, &lw, stop);
                    if (child > 0) continue;
                }
                if (phase.deadline) files_replace(phase.status, "failed worker\n", 14);
                phase = (phase_job){ 0 };
                write_failed("worker");
                if (restore_radio(&rc, "hold worker ended")) break;
                active = 0; cur_req.mhz = 0;
                failed = 1;
                continue;
            }
        }

        hold_req nr;
        phase_job next = { 0 };
        const int cmd = take_cmd(&nr, &next);
        if (phase.deadline) {
            if (cmd == 1) say("retune refused during Phase capture");
            if (cmd == 2 && strcmp(next.name, phase.name)) files_replace(next.status, "failed busy\n", 12);
            const int64_t now = mono_ms();
            if (now > phase.deadline || (phase.stopping && now - phase.stopping > TG_LIMIT_FOXHUNT_PHASE_GRACE_S * 1000)) {
                finalize(child, &phase, NULL, "timeout");
                child = 0;
                if (restore_radio(&rc, "phase timeout")) break;
                write_failed("phase timeout");
                active = 0; failed = 1;
                phase = (phase_job){ 0 };
                continue;
            }
            if (!phase.stopping && cmd == 3 && !strcmp(next.name, phase.name)) {
                phase.stopping = now;
                kill(child, SIGTERM);
            }
        } else if (cmd == 2 && !strcmp(cur_req.holder, "foxhunt")) {
            if (files_replace(next.status, "starting\n", 9) != 0) continue;
            finish(child); child = 0;
            if (!*stop && guard_safe(&rc.guard) && lease_held(&lw)) child = spawn_worker(self, &cur_req, lock, &next, &rc);
            if (child <= 0) {
                files_replace(next.status, "failed start\n", 13);
                if (restore_radio(&rc, "phase refused")) break;
                write_failed("phase");
                active = 0; failed = 1;
                continue;
            }
            phase = next;
            char status[128];
            snprintf(status, sizeof status, "state=phase\nlink=0\nholder=foxhunt\nfreq_mhz=%d\nbw_mhz=%d\n", cur_req.mhz, cur_req.bw);
            write_status(status);
            say("phase %s on %d MHz, width %d", phase.name, cur_req.mhz, cur_req.bw);
        } else if (cmd == 1) {
            if (!cur_req.mhz || nr.mhz != cur_req.mhz || nr.bw != cur_req.bw || nr.hb != cur_req.hb ||
                nr.phase != cur_req.phase || strcmp(nr.holder, cur_req.holder)) {
                say("retune: %d MHz, %d MHz wide", nr.mhz, nr.bw);
                finish(child); child = 0;
                if (cur_req.bw == 20 && nr.bw == 10) {
                    if (manager_restore(&rc)) {
                        write_failed("restore-unconfirmed");
                        close(rc.fd);
                        rc.fd = -1;
                        break;
                    }
                    if (*stop || !guard_safe(&rc.guard) || !lease_held(&lw) || !admitted(&rc)) break;
                    write_status("state=starting\nlink=0\n");
                    if (manager_load(&rc)) {
                        if (restore_radio(&rc, "radio load failed after retune")) break;
                        if (!*stop) { write_failed("load"); failed = 1; }
                        active = 0; cur_req.mhz = 0;
                        continue;
                    }
                }
                if (*stop) break;
                cur_req = nr;
                child = start_meter(self, &cur_req, lock, &rc, &lw, stop);
                if (child <= 0) {
                    if (restore_radio(&rc, "hold worker did not start")) break;
                    active = 0; cur_req.mhz = 0;
                    write_failed("spawn");
                    failed = 1;
                    continue;
                }
            }
        }
        usleep(POLL_MS * 1000);
    }

    if (child > 0) finalize(child, &phase, *stop ? "service" : admitted(&rc) ? "app" : "handoff", "worker");
    if (rc.fd >= 0 && !restore_radio(&rc, "service stopping")) write_status("state=digital\nlink=0\n");
    fh_yield_orphan(rc.dir, grant);
    close(rc.dir);
    close(lock);
    return rc.lease != 0;
}
