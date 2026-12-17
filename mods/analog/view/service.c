// SPDX-License-Identifier: AGPL-3.0-or-later
#include "service.h"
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
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../capture.h"
#include "../files_lock.h"
#include "../coord.h"
#include "../gen/tg_analog_contract.h"
#ifdef TG_HOST
#include "../test/handoff.h"
#elif !defined(ANALOG_TEST_SESSION)
#include "tg_radio_manager.h"
#endif
#include "scan.h"
#include "settings.h"
#include "trim.h"
#include "tg_contract.h"

#ifndef SERVICE_MS                      /* the host test runs on a faster clock */
#define SERVICE_MS(x) (x)
#endif
#ifndef SERVICE_UP_MS
#define SERVICE_UP_MS() mono_ms()
#endif
#ifndef SERVICE_SETTINGS
#define SERVICE_SETTINGS TG_PATH_CONFIG "/" SETTINGS_FILE
#endif
#define POLL_MS     SERVICE_MS(100)
#define QUIT_MS     SERVICE_MS(900)     /* for a child to stop by itself; tgd gives us 3 s in all */
#define STALE_MS    SERVICE_MS(6000)    /* the picture writes its status every 3 s at least */
#define STEADY_MS   SERVICE_MS(30000)   /* ran this long: earlier failures don't count */
#define MAX_FAILS   4
#define HOLD_STALE_MS SERVICE_MS(TG_LIMIT_ANALOG_HOLD_STALE_S * 1000)

typedef enum { W_NOTHING, W_DIGITAL, W_VIEW, W_SCAN, W_HOLD } what_t;
typedef struct { what_t what; int mhz, bw, common, live; uint64_t req_id; char name[8], holder[32]; } want_t;

static struct { char cmd[300], status[300], scan[300], conf[300], radio[300], flying[300], lock[300], list[300], hold[300]; } F;

static int64_t mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void say(const char *f, ...) {
    va_list a;
    va_start(a, f);
    fprintf(stderr, "service: ");
    vfprintf(stderr, f, a);
    fputc('\n', stderr);
    va_end(a);
}

static int put(const char *path, const char *text) {
    return files_replace(path, text, strlen(text));
}

static ssize_t get(const char *path, char *b, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t k = fd >= 0 ? read(fd, b, n - 1) : -1;
    if (fd >= 0) close(fd);
    b[k > 0 ? k : 0] = 0;
    return k;
}

static void state(const char *s) {
    char t[64];
    snprintf(t, sizeof t, "state=%s\nlink=0\n", s);
    put(F.status, t);
}

/* ---- commands ---- */
static want_t parse(const char *line) {
    want_t w = { .what = W_NOTHING };
    char band;
    int ch, mhz, bw;
    if (!strncmp(line, "set-mode digital", 16)) w.what = W_DIGITAL;
    else if (!strncmp(line, "search live ", 12)) {
        char scope[16];
        unsigned long long id = 0;
        const int n = sscanf(line + 12, "%15s %llx", scope, &id);
        if (n >= 1 && (!strcmp(scope, "common") || !strcmp(scope, "all"))) {
            w.what = W_SCAN;
            w.live = 1;
            w.common = !strcmp(scope, "common");
            w.req_id = n >= 2 ? (uint64_t)id : 0;
        }
    }
    else if (!strncmp(line, "search ", 7)) { w.what = W_SCAN; w.common = !strncmp(line + 7, "common", 6); }
    else if (sscanf(line, "set-mode analog band %c ch %d freq %d", &band, &ch, &mhz) == 3 && mhz >= 5470 && mhz <= 5969 && ch >= 1 && ch <= 8) {
        w.what = W_VIEW;
        w.mhz = mhz;
        snprintf(w.name, sizeof w.name, "%c%d", band, ch);
    } else if (sscanf(line, "hold freq %d bw %d holder %31[a-z0-9._-]", &mhz, &bw, w.holder) == 3 && mhz >= 5470 && mhz <= 5969 &&
               (bw == 10 || bw == 20)) {
        w.what = W_HOLD;
        w.mhz = mhz;
        w.bw = bw;
    }
    return w;
}

static const char *what_name(what_t w) {
    return w == W_VIEW ? "picture" : w == W_SCAN ? "search" : w == W_HOLD ? "hold" : "digital";
}

static int locked(const char *path) {
    const int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    const int busy = flock(fd, LOCK_SH | LOCK_NB) != 0;
    close(fd);
    return busy;
}

/* The lease: hold.lock held, and touched within HOLD_STALE_MS. The mtime is only compared with itself, on our own clock:
 * the goggles' wall clock jumps. back: what the radio goes to when it ends, the picture or digital. */
typedef struct { int on; want_t back; struct timespec mtime; int64_t touched; } lease_t;

static void lease_seen(lease_t *l) {
    struct stat st;
    if (stat(F.hold, &st) != 0) return;
    if (st.st_mtim.tv_sec != l->mtime.tv_sec || st.st_mtim.tv_nsec != l->mtime.tv_nsec) { l->mtime = st.st_mtim; l->touched = mono_ms(); }
}

static int lease_lost(lease_t *l) {
    if (!locked(F.hold)) return 1;
    lease_seen(l);
    return mono_ms() - l->touched > HOLD_STALE_MS;
}

/* Seen by the holder until the hold's next status: nothing of analog's own runs while another mod holds the radio */
static void refuse(const char *line) {
    char b[1024];
    say("refused while the radio is held: %.60s", line);
    const ssize_t n = get(F.status, b, sizeof b - 100);
    snprintf(b + (n > 0 ? n : 0), 100, "refused=%.60s\n", line);
    put(F.status, b);
}

/* One command, in the order written; 1 when the radio has to do something else. While leased a picture is only kept for
 * afterwards, a search is refused, and set-mode digital (an aircraft chosen) ends the lease. */
static int consider(const want_t *n, const char *line, want_t *w, lease_t *lease) {
    if (n->what == W_HOLD) {
        if (!locked(F.hold)) { say("a hold without its lease: %.60s", line); return 0; }
        if (!lease->on) {
            *lease = (lease_t){ .on = 1, .back = w->what == W_VIEW ? *w : (want_t){ .what = W_DIGITAL } };
            lease_seen(lease);
            lease->touched = mono_ms();
        }
    } else if (lease->on && n->what == W_VIEW) {
        say("%s is kept for after the hold", n->name);
        lease->back = *n;
        return 0;
    } else if (lease->on && n->what == W_SCAN) {
        refuse(line);
        return 0;
    } else lease->on = 0;
    *w = *n;
    return 1;
}

static int take(want_t *w, lease_t *lease) {
    static char b[65536];
    struct stat st;
    int got = 0;
    if (stat(F.cmd, &st) != 0) return 0;
    const int lock = files_lock(F.cmd);
    if (lock < 0) return 0;                     /* in the next round */
    if (st.st_size >= (off_t)sizeof b) say("a long command file, only its beginning is read");
    get(F.cmd, b, sizeof b);
    unlink(F.cmd);
    close(lock);
    for (char *save = NULL, *l = strtok_r(b, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
        want_t n = parse(l);
        if (n.what == W_NOTHING) say("not understood: %.60s", l);
        else got |= consider(&n, l, w, lease);
    }
    return got;
}

/* ---- the child ---- */
/* What we and our children print goes to one file, opened by the UI; DJI's display library adds a line a second. All
 * share the file's offset. */
static void log_cap(int fd, off_t max) {
    struct stat s;
    if (fstat(fd, &s) == 0 && S_ISREG(s.st_mode) && s.st_size > max && ftruncate(fd, 0) == 0) lseek(fd, 0, SEEK_SET);
}

static pid_t spawn(const char *self, const want_t *w, int fd, uint64_t lease) {
    char mhz[16], bw[8], req[24], exe[300];
    const ssize_t k = readlink(self, exe, sizeof exe - 1);      /* by its real name, for ps */
    if (k > 0) { exe[k] = 0; self = exe; }
    snprintf(mhz, sizeof mhz, "%d", w->mhz);
    snprintf(bw, sizeof bw, "%d", w->bw);
    snprintf(req, sizeof req, "%llx", (unsigned long long)w->req_id);
    char desc[16], token[24];
    snprintf(desc, sizeof desc, "%d", fd);
    snprintf(token, sizeof token, "%" PRIu64, lease);
    const char *view[] = { self, "worker", desc, token, "-f", mhz, "-s", F.status, "-n", w->name, NULL };
    const char *scan[] = { self, "worker", desc, token, "scan", w->live ? F.status : F.scan, w->common ? "common" : "all",
                           w->live ? "live" : NULL, w->live && w->req_id ? req : NULL, NULL };
    const char *hold[] = { self, "worker", desc, token, "hold", "-f", mhz, "-b", bw, "-m", w->holder, "-s", F.status, NULL };
    const pid_t us = getpid(), p = fork();
    if (p == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);       /* a killed service takes the picture with it */
        if (getppid() != us) _exit(127);        /* it was killed before that */
        if (fcntl(fd, F_SETFD, 0)) _exit(127);
        unsetenv("LD_PRELOAD");
        execv(self, (char *const *)(w->what == W_VIEW ? view : w->what == W_HOLD ? hold : scan));
        _exit(127);
    }
    return p;
}

/* The panel's clock to its own rate, for a picture that could not do it. Where that fails it stays within the range
 * it is moved in until the next picture starts or the goggles do: no reason to keep the radio, so it is only said. */
static void clock_back(void) {
    if (trim_back() == -2) say("the panel's clock could not be put back: it stays as the picture left it");
}

/* A picture that ends like this has put the panel's clock back itself */
static int ended_well(int st) { return WIFEXITED(st) && (WEXITSTATUS(st) == 0 || WEXITSTATUS(st) == VIEW_RESTART); }

static int finish(pid_t p, int gentle) {
    if (p <= 0) return 0;
    kill(p, SIGTERM);
    int st;
    if (!gentle) {
        for (int64_t end = mono_ms() + QUIT_MS; mono_ms() < end; usleep(10000)) {
            const pid_t r = waitpid(p, &st, WNOHANG);
            if (r == p) { if (!ended_well(st)) clock_back(); return 0; }
            if (r < 0 && errno != EINTR) return -1;
        }
        say("pid %d does not stop; killing it", (int)p);
        kill(p, SIGKILL);
        while (waitpid(p, &st, 0) < 0) if (errno != EINTR) return -1;
        clock_back();                       /* a picture that was killed left the panel's clock as it had it */
        return 0;
    }
    while (waitpid(p, &st, 0) < 0) if (errno != EINTR) return -1;
    if (!ended_well(st)) clock_back();
    return 0;
}

static int64_t status_age(int64_t since) {      /* ms since the child wrote it, or since it started */
    struct stat st;
    struct timespec now;
    if (stat(F.status, &st) != 0) return mono_ms() - since;
    clock_gettime(CLOCK_REALTIME, &now);
    const int64_t a = (int64_t)(now.tv_sec - st.st_mtim.tv_sec) * 1000 + (now.tv_nsec - st.st_mtim.tv_nsec) / 1000000;
    const int64_t b = mono_ms() - since;
    return a < 0 || a > b ? b : a;              /* the goggles' clock jumps when they learn the time */
}

/* Gave up: the next start of the goggles should not try again by itself */
static void forget_mode(void) {
    const int lock = files_lock(F.conf);
    if (lock < 0) return;
    if (files_missing(F.cmd)) files_mode_locked(F.conf, 0, 0);
    close(lock);
}

static int same_boot(void) {
    char a[64], b[64];
    return get("/proc/sys/kernel/random/boot_id", a, sizeof a) > 0 && get(F.radio, b, sizeof b) > 0 && !strcmp(a, b);
}

static int ours(void) {                 /* before the radio is touched */
    char a[64];
    if (get("/proc/sys/kernel/random/boot_id", a, sizeof a) <= 0) return -1;
    return put(F.radio, a);
}

#define ANALOG_RESTORE_GFSK UINT64_C(1)

static int guard_read(int control, analog_guard *g, uint64_t grant) {
    analog_guard next;
    for (;;) {
        ssize_t n = recv(control, &next, sizeof next, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        if (n != sizeof next || next.grant != grant) return 0;
        *g = next;
    }
    return g->grant == grant;
}

static int current(int data, int control, analog_guard *g, const tg_rc_state *saved, tg_rc_state *s) {
    return !tg_rc_read(data, s) && s->boot == saved->boot && s->session == saved->session && s->grant == saved->grant &&
           s->lease == saved->lease && s->front == TG_RC_ANALOG && (tg_rc_live(s) || (s->draining && s->owner && same_boot())) &&
           guard_read(control, g, s->grant);
}

static int allowed(int data, int control, analog_guard *g, const tg_rc_state *saved, tg_rc_state *s) {
    return current(data, control, g, saved, s) && analog_fresh(g->sampled);
}

int analog_service(const char *dir, const char *self, volatile int *stop, int control, const char *data_dir) {
    want_t want = { .what = W_NOTHING }, now = want;
    lease_t lease = { 0 };
    pid_t child = 0;
    int fails = 0, rc = 0, paused = 0, taken = 0, unavailable = 0;
    int hushed = 0;                     /* DJI's 2.4 GHz module was asked to be quiet, once */
    int live_had_list = 0, live_lost = 0;
    /* spent: since its load the radio streamed 20 MHz, or gave a search nothing. A 10 MHz stream then gets no samples
     * until the radio is loaded again. */
    int spent;
    int64_t since = 0;
    struct { char *p; const char *n; } names[] = { { F.cmd, "analog.cmd" }, { F.status, "analog.status" },
        { F.scan, "scan-results.txt" }, { F.conf, "analog.conf" }, { F.radio, SERVICE_RADIO }, { F.flying, FILES_FLYING }, { F.lock, SERVICE_LOCK }, { F.list, SERVICE_LIST },
        { F.hold, TG_FILE_ANALOG_HOLD_LOCK } };
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) snprintf(names[i].p, sizeof F.cmd, "%s/%s", dir, names[i].n);

    const int lock = open(F.lock, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    int held = -1;                      /* who only looks whether a service runs holds it for a moment too */
    for (int i = 0; lock >= 0 && i < 20 && (held = flock(lock, LOCK_EX | LOCK_NB)) < 0; i++) usleep(10000);
    if (held < 0) {
        if (lock >= 0) close(lock);
        return 0;
    }
    int data = analog_data(data_dir), fd = -1, graceful = 0;
    tg_rc_state saved, s;
    analog_guard guard = { 0 };
    if (data < 0 || fcntl(control, F_SETFD, FD_CLOEXEC) || tg_rc_read(data, &saved) ||
        !allowed(data, control, &guard, &saved, &s) || !guard.quiet) goto denied;
    taken = saved.owner == TG_RC_ANALOG;
    spent = 0;
    if (taken) {
        if (!same_boot() || saved.recovering || saved.obligations != ANALOG_RESTORE_GFSK ||
            !files_missing(F.flying) || !tg_rm_available()) goto denied;
        fd = tg_rc_update(data, &s, TG_RC_RECOVER, TG_RC_ANALOG, saved.lease);
        if (fd < 0) goto denied;
        saved = s;
        goto restore;
    }
    if (!files_missing(F.radio)) goto denied;

    int64_t paused_at = 0;
    while (!*stop) {
        log_cap(STDERR_FILENO, TG_LIMIT_LOG_BYTES);
        if (!current(data, control, &guard, &saved, &s)) {
            say("lost session, lease or control connection");
            graceful = 1;
            break;
        }
        if (paused_at && mono_ms() - paused_at >= TG_LIMIT_ANALOG_PICTURE_RESUME_MS) {
            say("picture resume expired");
            break;
        }
        if (!analog_fresh(guard.sampled)) {
            uint64_t t;
            if (!guard.sampled || tg_rc_now(&t) || t < guard.sampled || !guard.quiet || guard.leaving || s.ticket || s.draining ||
                want.what != W_VIEW || (!paused_at && !child) || !files_missing(F.flying)) {
                say("aircraft guard unavailable or unsafe");
                graceful = 1;
                break;
            }
            if (!paused_at) {
                say("late aircraft sample: pausing picture");
                paused_at = mono_ms();
                if (finish(child, 1)) goto denied;
                child = 0;
                now.what = W_NOTHING;
                state("paused");
            }
            usleep(POLL_MS * 1000);
            continue;
        }
        paused_at = 0;
        if (s.ticket || s.draining || guard.leaving) {
            if (guard.quiet && (guard.leaving || (s.ticket && guard.release_ticket == s.ticket))) {
                graceful = 1;
                break;
            }
            usleep(POLL_MS * 1000);
            continue;
        }
        if (!guard.quiet) {
            if (child > 0 && waitpid(child, NULL, WNOHANG) == child) { child = 0; rc = 1; break; }
            usleep(POLL_MS * 1000);
            continue;
        }
        if (take(&want, &lease)) {
            fails = 0;
            if (want.what == W_HOLD) say("asked for a hold by %s", want.holder);
            else if (want.what == W_SCAN && want.live) say("asked for live spectrum");
            else say("asked for %s", want.what == W_VIEW ? want.name : what_name(want.what));
            now.what = W_NOTHING;
        }
        /* before a load too: no owner, no load */
        if (lease.on && lease_lost(&lease)) {
            say("the hold ended: back to %s", lease.back.what == W_VIEW ? lease.back.name : "digital");
            want = lease.back;
            lease.on = 0;
            fails = 0;
            now.what = W_NOTHING;
        }
        if (want.what == W_DIGITAL || want.what == W_NOTHING) break;

        if (want.what == W_VIEW && locked(F.list)) {
            if (child || !paused) {
                if (finish(child, 0)) goto denied;
                child = 0; now.what = W_NOTHING; state("paused");
            }
            paused = 1;
            usleep(POLL_MS * 1000);
            continue;
        }
        paused = 0;
        if (now.what == W_NOTHING) {
            if (finish(child, 0)) goto denied;
            child = 0;
            state("starting");
            const int stock = !taken;
            if (!files_missing(F.flying)) {
                say("an O4 aircraft is armed: the radio stays with it");
                forget_mode();
                break;
            }
            if (!allowed(data, control, &guard, &saved, &s) || !guard.quiet || guard.leaving || !analog_selected(&s, saved.grant)) break;
            if (stock) {
                if (!tg_rm_available()) {
                    unavailable = 1;
                    say("radio manager unavailable");
                    goto denied;
                }
                fd = tg_rc_update(data, &s, TG_RC_TAKE, TG_RC_ANALOG, ANALOG_RESTORE_GFSK);
                if (fd < 0) goto denied;
                saved = s;
                if (ours() < 0) { say("%s: %s", F.radio, strerror(errno)); goto denied; }
            }
            taken = 1;
            analog_settings_t set;
            settings_read(SERVICE_SETTINGS, &set);
            /* a search is always 10 MHz (radio.h) */
            const int wide = (want.what == W_VIEW && set.wide) || (want.what == W_HOLD && want.bw == 20);
            if (stock || fails >= 2 || (spent && !wide)) {
                say(spent && !wide ? "loading the radio again for 10 MHz" : "loading the radio");
                if (tg_rm_run(fd, TG_RC_ANALOG, saved.lease, "load")) { rc = 1; break; }
                spent = 0;
            }
            if (*stop || !allowed(data, control, &guard, &saved, &s) || !guard.quiet || guard.leaving ||
                !analog_selected(&s, saved.grant) || !files_missing(F.flying)) break;
            if (!hushed && SERVICE_UP_MS() >= TG_GFSK_UP_MS) {
                if (tg_rm_run(fd, TG_RC_ANALOG, saved.lease, "quiet")) { rc = 1; break; }
                hushed = 1;
                if (*stop || !allowed(data, control, &guard, &saved, &s) || !guard.quiet || guard.leaving ||
                    !analog_selected(&s, saved.grant) || !files_missing(F.flying)) break;
            }
            if (want.what == W_SCAN) state("searching");
            child = spawn(self, &want, fd, saved.lease);
            if (child < 0) {
                child = 0;
                rc = 1;
                break;
            }
            spent |= wide;
            now = want;
            live_had_list = want.what == W_SCAN && want.live && locked(F.list);
            live_lost = 0;
            since = mono_ms();
        }
        int st;
        if (child && waitpid(child, &st, WNOHANG) == child) {
            child = 0;
            if (now.what == W_VIEW && !ended_well(st)) clock_back();    /* it died */
            if (now.what == W_SCAN && WIFEXITED(st) && WEXITSTATUS(st) == 0) state("searched");     /* and wait for the choice */
            else if (now.what == W_SCAN && now.live && WIFEXITED(st) && WEXITSTATUS(st) == SCAN_NO_IPC) {
                /* Spectrum snapshot IPC failure is not a radio fault; keep saved analog mode intact. */
                say("live spectrum output unavailable");
                put(F.status, "state=searched\nlive_error=1\nlink=0\n");
            } else if (now.what == W_VIEW && WIFEXITED(st) && WEXITSTATUS(st) == VIEW_RESTART) {
                say("a setting changed: the picture starts again");
                now.what = W_NOTHING;
            } else {
                if (mono_ms() - since > STEADY_MS) fails = 0;
                fails++;
                if (now.what == W_SCAN && WIFEXITED(st) && WEXITSTATUS(st) == SCAN_DEAF) spent = 1;
                if (WIFSIGNALED(st)) say("the %s died of signal %d (%d)", what_name(now.what), WTERMSIG(st), fails);
                else say("the %s ended with %d (%d)", what_name(now.what), WEXITSTATUS(st), fails);
                if (fails >= MAX_FAILS) { rc = 1; break; }
                now.what = W_NOTHING;
            }
        } else if (child && now.what == W_SCAN && now.live && (now.req_id != 0 || live_had_list)) {
            if (!locked(F.list)) {
                if (++live_lost >= 2) {
                    say("live spectrum requester gone: stopping sweep");
                    if (finish(child, 0)) goto denied;
                    child = 0;
                    state("searched");
                }
            } else {
                live_lost = 0;
            }
        } else if (child && (now.what == W_VIEW || now.what == W_HOLD) && status_age(since) > STALE_MS) {
            say("the %s hangs", what_name(now.what));
            kill(child, SIGKILL);       /* seen as died in the next round */
        }
        usleep(POLL_MS * 1000);
    }
    if (capture_full(0) == CAPTURE_CHANGED) say("DJI's screen capture is as it was");      /* the UI ended while recording */
    if (finish(child, graceful || !guard.quiet || guard.leaving || s.draining || s.ticket)) goto denied;
restore:
    if (taken) {
        if (!allowed(data, control, &guard, &saved, &s) || !same_boot() || !files_missing(F.flying) || !guard.quiet) goto denied;
        if (put(F.radio, "unverified\n")) goto denied;
        if (tg_rm_run(fd, TG_RC_ANALOG, saved.lease, "restore")) {
            say("stock radio unverified; recovery required");
            goto denied;
        }
        if (unlink(F.radio)) goto denied;
    }
    if (fd >= 0) {
        close(fd);
        fd = -1;
        if (tg_rc_read(data, &s) || s.session != saved.session || tg_rc_update(data, &s, TG_RC_CONFIRM, TG_RC_ANALOG, saved.lease)) goto denied;
    }
    goto done;
denied:
    rc = 1;
done:
    if (taken) clock_back();            /* digital gets the panel's clock as it was, whatever became of the picture */
    capture_full(0);                    /* again: until here the UI could start another, and the first may have failed */
    if (fd >= 0) close(fd);
    if (data >= 0) close(data);
    if (rc) forget_mode();
    state(unavailable ? "unavailable" : rc ? "failed" : "digital");
    close(lock);
    return rc;
}
