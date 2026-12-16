// The service without a radio: its children are this program again, its radio three counters.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#define SERVICE_MS(x) ((x) / 20 + 1)
static char g_settings[128];
#define SERVICE_SETTINGS g_settings
static _Atomic int g_up = 1000000;      /* ms since the goggles' start */
#define SERVICE_UP_MS() g_up
#define ANALOG_TEST_SESSION 1
static int verified = 1;
#include "../coord.h"
static int tg_rm_available(void) { return verified >= 0; }
static int tg_rm_run(int fd, enum tg_rc_role role, uint64_t lease, const char *op);
#include "../view/service.c"
#include "../view/settings.c"
#include <pthread.h>
#include <sys/resource.h>

static _Atomic int g_arms;      /* an O4 aircraft is armed while a load fails */
static void file(const char *name, const char *text);
static _Atomic int g_loads, g_stocks, g_load_fails, g_load_ms = 5;
static volatile int g_quit;
static char g_dir[64];
static _Atomic int g_quiet, g_quiets, g_quiet_fails, g_late;      /* late: still quiet when the radio was put back */
static int g_full, g_full_late;         /* a recording's change in DJI's capture; late: made while the radio is put back */
int capture_full(int on) { const int was = g_full; g_full = on; return was == on ? CAPTURE_OK : CAPTURE_CHANGED; }
/* The panel's clock */
static _Atomic int g_backs, g_back_fails;
int trim_back(void) { g_backs++; return g_back_fails ? -2 : 0; }

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s (loads %d stocks %d)\n", __func__, __LINE__, #c, g_loads, g_stocks); fails++; } } while (0)

static void file(const char *name, const char *text) { char p[128]; snprintf(p, sizeof p, "%s/%s", g_dir, name); FILE *f = fopen(p, "w"); fputs(text, f); fclose(f); }
static int has(const char *name, const char *text) { char p[128], b[512]; snprintf(p, sizeof p, "%s/%s", g_dir, name); return get(p, b, sizeof b) >= 0 && strstr(b, text) != NULL; }
static void gone(const char *name) { char p[128]; snprintf(p, sizeof p, "%s/%s", g_dir, name); unlink(p); }

static pthread_t T; static int g_rc;
static const char *g_conf = "locked=1\nband=R\nmode=1\n";
static int data, sv[2] = { -1, -1 };
static int tg_rm_run(int fd, enum tg_rc_role role, uint64_t lease, const char *op) {
    tg_rc_state s;
    struct stat st;
    CHECK(role == TG_RC_ANALOG && !tg_rc_read(data, &s) && s.owner == role && lease && s.lease == lease &&
          !fstat(fd, &st) && st.st_ino == s.lock_ino && !flock(fd, LOCK_EX | LOCK_NB));
    CHECK(waitpid(-1, NULL, WNOHANG | __WNOTHREAD) == -1 && errno == ECHILD);
    if (!strcmp(op, "restore")) {
        g_quiet = 0;
        g_stocks++;
        return verified == 1 ? 0 : -1;
    }
    CHECK(!tg_rc_worker(data, fd, role, lease));
    if (!strcmp(op, "quiet")) {
        g_quiets++;
        if (g_quiet_fails) return -1;
        g_quiet = 1;
        return 0;
    }
    CHECK(!strcmp(op, "load"));
    g_loads++;
    for (int i = 0; i < g_load_ms; i++) { usleep(1000); if (g_quit) return -1; }
    if (g_load_fails) { g_load_fails--; if (g_arms) file("flying", ""); return -1; }
    return 0;
}
static void *run(void *a) { (void)a; g_rc = analog_service(g_dir, "/proc/self/exe", &g_quit, sv[1], "."); return NULL; }
static void pulse(int quiet, int release) {
    tg_rc_state s;
    CHECK(!tg_rc_read(data, &s));
    analog_guard g = { .grant = s.grant, .quiet = quiet, .leaving = release, .release_ticket = release ? s.ticket : 0 };
    CHECK(!tg_rc_now(&g.sampled));
    CHECK(send(sv[0], &g, sizeof g, MSG_NOSIGNAL) == sizeof g);
}
static void orphan(void) {
    tg_rc_state s;
    CHECK(!tg_rc_read(data, &s));
    int fd = tg_rc_update(data, &s, TG_RC_TAKE, TG_RC_ANALOG, ANALOG_RESTORE_GFSK);
    CHECK(fd >= 0);
    if (fd >= 0) close(fd);
}
static void start(const char *cmd, const char *child) {
    if (sv[0] >= 0) { close(sv[0]); close(sv[1]); }
    CHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv));
    pulse(1, 0);
    g_loads = 0; g_stocks = 0; g_quiets = 0; g_quit = 0; g_load_ms = 5; g_backs = 0;
    gone("analog.status"); gone("scan-results.txt");
    setenv("CHILD", child, 1);
    file("analog.conf", g_conf);
    if (cmd) file("analog.cmd", cmd);
    pthread_create(&T, NULL, run, NULL);
}
/* as in the program: a signal, in the service's own thread */
static void on_quit(int s) { (void)s; g_quit = 1; }
static void end(void) { pthread_kill(T, SIGUSR1); pthread_join(T, NULL); }
/* Fox Hunt's side of a hold: hold.lock taken and touched while the test waits */
static int g_holder = -1;
static int hold_take(void) {
    char p[128];
    snprintf(p, sizeof p, "%s/%s", g_dir, TG_FILE_ANALOG_HOLD_LOCK);
    g_holder = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    return g_holder >= 0 && flock(g_holder, LOCK_EX) == 0 && futimens(g_holder, NULL) == 0;
}
static void hold_let_go(void) { if (g_holder >= 0) close(g_holder); g_holder = -1; }
static int until(const char *name, const char *text) {
    for (int i = 0; i < 400; i++, usleep(5000)) {
        if (g_holder >= 0) futimens(g_holder, NULL);
        if (has(name, text)) return 1;
    }
    return 0;
}
static int until_not(const char *name, const char *text) {
    for (int i = 0; i < 400; i++, usleep(5000)) {
        if (g_holder >= 0) futimens(g_holder, NULL);
        if (!has(name, text)) return 1;
    }
    return 0;
}
static void touching(int ms) { for (int i = 0; i < ms / 5; i++, usleep(5000)) futimens(g_holder, NULL); }
static int ended(void) {                        /* the service stopped by itself, holder touching meanwhile */
    for (int i = 0; i < 400; i++, usleep(5000)) {
        if (g_holder >= 0) futimens(g_holder, NULL);
        if (pthread_tryjoin_np(T, NULL) == 0) return 1;
    }
    end();
    return 0;
}

/* The child: as the picture or the scan, behaving as $CHILD says */
static volatile int c_term;
static void on_term(int s) { (void)s; c_term = 1; }
static int child(int argc, char **argv) {
    const char *how = getenv("CHILD");
    if (!strcmp(how, "clean-env") && getenv("LD_PRELOAD")) return 2;
    if (!strcmp(argv[1], "scan")) {
        char once[300];
        snprintf(once, sizeof once, "%s.deaf", argv[2]);
        if (!strcmp(how, "crash")) return 1;
        if (!strcmp(how, "deaf-once")) {
            int fd = open(once, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0) { close(fd); return SCAN_DEAF; }
            if (errno != EEXIST) return 1;
        }
        if (argc > 4 && !strcmp(argv[4], "live")) {
            if (!strcmp(how, "no-ipc")) return SCAN_NO_IPC;
            signal(SIGTERM, on_term);
            FILE *f = fopen(argv[2], "w");
            fprintf(f, "state=live\nscope=%s\nreq=%s\n", argv[3], argc > 5 ? argv[5] : "0");
            fclose(f);
            while (!c_term) usleep(10000);
            return 0;
        }
        FILE *f = fopen(argv[2], "w"); fprintf(f, "%s\n", argv[3]); fclose(f); return 0; }
    const int hold = !strcmp(argv[1], "hold");
    if (hold ? argc != 10 || strcmp(argv[2], "-f") || strcmp(argv[4], "-b") || strcmp(argv[6], "-m") || strcmp(argv[8], "-s") : argc != 7) return 2;
    if (!strcmp(how, "falls")) signal(SIGTERM, SIG_DFL);        /* dies of it, on its way out */
    else if (strcmp(how, "deaf")) signal(SIGTERM, on_term); else signal(SIGTERM, SIG_IGN);
    analog_settings_t was, set;
    settings_read(getenv("SETTINGS"), &was);
    for (int i = 0; !c_term; i++) {
        settings_read(getenv("SETTINGS"), &set);
        if (set.wide != was.wide) return VIEW_RESTART;
        if (!strcmp(how, "crash") && i == 3) raise(SIGSEGV);
        if (strcmp(how, "hang") || i == 0) {
            FILE *f = fopen(argv[hold ? 9 : 4], "w");
            if (hold) fprintf(f, "state=holding\nlink=0\nholder=%s\nfreq=%s bw=%s\n", argv[7], argv[3], argv[5]);
            else fprintf(f, "state=viewing\nfreq=%s name=%s\n", argv[2], argv[6]);
            fclose(f);
        }
        usleep(10000);
    }
    return 0;
}

#define R5 "set-mode analog band R ch 5 freq 5806\n"
#define R6 "set-mode analog band R ch 6 freq 5843\n"

static void log_stays_small(void) {
    char p[128];
    snprintf(p, sizeof p, "%s/service.log", g_dir);
    const int fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0644);
    for (int i = 0; i < 100; i++) if (write(fd, "0123456789", 10) != 10) fails++;
    log_cap(fd, 1000);
    CHECK(lseek(fd, 0, SEEK_CUR) == 1000);          /* not over it: left alone */
    if (write(fd, "x", 1) != 1) fails++;
    log_cap(fd, 1000);
    if (write(fd, "new", 3) != 3) fails++;
    struct stat s;
    CHECK(fstat(fd, &s) == 0 && s.st_size == 3);    /* goes on at the start, no hole */
    close(fd);
    int pipes[2];
    if (pipe(pipes) == 0) { log_cap(pipes[1], 0); CHECK(write(pipes[1], "y", 1) == 1); close(pipes[0]); close(pipes[1]); }
}

static void log_stays_small_while_viewing(void) {
    static char much[TG_LIMIT_LOG_BYTES + 1];
    char p[128];
    struct stat s = { 0 };
    snprintf(p, sizeof p, "%s/service.log", g_dir);
    const int was = dup(STDERR_FILENO), fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0644);
    dup2(fd, STDERR_FILENO);
    start(R5, "ok");
    CHECK(until("analog.status", "name=R5"));
    if (write(fd, much, sizeof much) != (ssize_t)sizeof much) fails++;
    for (int i = 0; i < 400 && (fstat(fd, &s) < 0 || s.st_size > TG_LIMIT_LOG_BYTES); i++) usleep(5000);
    CHECK(s.st_size <= TG_LIMIT_LOG_BYTES);
    end();
    dup2(was, STDERR_FILENO);
    close(was); close(fd);
}

static void worker_environment(void) {
    CHECK(setenv("LD_PRELOAD", "", 1) == 0);
    start(R5, "clean-env");
    CHECK(until("analog.status", "name=R5"));
    end();
    CHECK(unsetenv("LD_PRELOAD") == 0);
}

/* Many writers against the service's way of taking the file: every line is seen, whole */
static _Atomic int g_wrote, g_writers;
static void *writer(void *a) {
    char p[128], l[64];
    snprintf(p, sizeof p, "%s/analog.cmd", g_dir);
    for (int i = 0; i < 200; i++) {
        snprintf(l, sizeof l, "set-mode analog band %c ch 5 freq 5806", (int)(long)a);
        if (cmd_append(p, l) == 0) g_wrote++;
    }
    g_writers--;
    return NULL;
}
static void no_command_is_lost(void) {
    pthread_t t[4];
    static char b[65536];
    int seen = 0;
    snprintf(F.cmd, sizeof F.cmd, "%s/analog.cmd", g_dir);
    unlink(F.cmd);
    g_wrote = 0; g_writers = 4;
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, writer, (void *)('A' + i));
    for (int last = 0; !last;) {
        last = g_writers == 0;                      /* one more look after they are done */
        want_t w = { .what = W_NOTHING };
        const int lock = files_lock(F.cmd);         /* what take() does, counting */
        if (lock < 0) { last = 0; continue; }
        get(F.cmd, b, sizeof b);
        unlink(F.cmd);
        close(lock);
        for (char *save = NULL, *l = strtok_r(b, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) { w = parse(l); seen += w.what == W_VIEW; }
        usleep(200);
    }
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    CHECK(g_wrote == 800 && seen == 800);
}
static void half_a_command_is_taken_back(void) {
    struct rlimit was, small = { 20, 0 };
    char b[64];
    snprintf(F.cmd, sizeof F.cmd, "%s/analog.cmd", g_dir);
    file("analog.cmd", "search all\n");
    getrlimit(RLIMIT_FSIZE, &was);
    small.rlim_max = was.rlim_max;
    signal(SIGXFSZ, SIG_IGN);
    setrlimit(RLIMIT_FSIZE, &small);                /* a full disk: room for nine more bytes */
    const int r = cmd_append(F.cmd, "set-mode digital");
    setrlimit(RLIMIT_FSIZE, &was);
    get(F.cmd, b, sizeof b);
    CHECK(r < 0 && !strcmp(b, "search all\n"));
    CHECK(cmd_append(F.cmd, "set-mode digital") == 0 && has("analog.cmd", "\nset-mode digital\n"));
    gone("analog.cmd");
}
static void giving_up_spares_a_newer_choice(void) {
    snprintf(F.cmd, sizeof F.cmd, "%s/analog.cmd", g_dir); snprintf(F.conf, sizeof F.conf, "%s/analog.conf", g_dir);
    file("analog.conf", "mode=1\nlocked=1\nband=R\n"); file("analog.cmd", R6);
    forget_mode();
    CHECK(has("analog.conf", "mode=1"));
    gone("analog.cmd");
    forget_mode();
    CHECK(has("analog.conf", "mode=0") && has("analog.conf", "band=R"));
}

static void giving_up_keeps_unknown_keys(void) {
    char conf[1400];
    memset(conf, 'x', sizeof conf);
    memcpy(conf, "mode=1\ncustom=", 14);
    conf[sizeof conf - 2] = '\n'; conf[sizeof conf - 1] = 0;
    snprintf(F.conf, sizeof F.conf, "%s/analog.conf", g_dir);
    snprintf(F.cmd, sizeof F.cmd, "%s/analog.cmd", g_dir);
    gone("analog.cmd"); file("analog.conf", conf);
    forget_mode();
    char actual[sizeof conf + 16];
    get(F.conf, actual, sizeof actual);
    conf[5] = '0';
    CHECK(strcmp(actual, conf) == 0);
}

static void an_armed_aircraft_keeps_its_radio(void) {
    file("flying", "");
    start(R5, "good");
    pthread_join(T, NULL);
    CHECK(!g_loads && !g_stocks && !g_backs && has("analog.status", "state=digital") && has("analog.conf", "mode=0"));
    gone("flying");
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    file("analog.cmd", R6);
    CHECK(until("analog.status", "name=R6"));
    end();
    gone("flying");
}

static void nor_is_it_taken_by_a_second_try(void) {
    g_arms = 1; g_load_fails = 100;
    start(R5, "good");
    pthread_join(T, NULL);
    CHECK(g_loads == 1 && !g_stocks);               /* left as it is, and not forgotten: */
    CHECK(has("radio", "-") && has("analog.status", "state=failed") && has("analog.conf", "mode=0"));
    g_arms = g_load_fails = 0;
    gone("flying");
    start(NULL, "good");                            /* disarmed: the next service puts it back */
    pthread_join(T, NULL);
    CHECK(g_stocks == 1 && !has("radio", "-"));
}

static void commands(void) {
    CHECK(parse("set-mode analog band R ch 5 freq 5806").mhz == 5806);
    CHECK(!strcmp(parse("set-mode analog band R ch 5 freq 5806").name, "R5"));
    CHECK(parse("set-mode analog band R ch 5 freq 0").what == W_NOTHING);
    CHECK(parse("set-mode analog band R ch 9 freq 5806").what == W_NOTHING);
    CHECK(parse("set-mode digital").what == W_DIGITAL);
    CHECK(parse("search common").common && !parse("search all").common);
    CHECK(!parse("search common").live && parse("search live common").live && parse("search live common").common);
    CHECK(parse("search live all").what == W_SCAN && parse("search live all").live && !parse("search live all").common && parse("search live all").req_id == 0);
    CHECK(parse("search live common 1a2b3c").req_id == 0x1a2b3cULL && parse("search live common 1a2b3c").common);
    CHECK(parse("search live bogus").what == W_NOTHING);
    CHECK(parse("rm -rf").what == W_NOTHING);
}
static void view_retune_leave(void) {
    start(R5 "search all\n" R5, "good");
    CHECK(until("analog.status", "freq=5806 name=R5"));
    CHECK(has("radio", "-") && g_loads == 1);
    file("analog.cmd", R6);
    CHECK(until("analog.status", "freq=5843 name=R6"));
    CHECK(g_loads == 1 && g_stocks == 0);       /* the hook stays */
    file("analog.cmd", "set-mode digital\n");
    pthread_join(T, NULL);
    CHECK(g_rc == 0 && g_stocks == 1 && !has("radio", "-") && has("analog.status", "state=digital") && has("analog.conf", "mode=1"));
    CHECK(g_backs == 1);                        /* the panel's clock: once, for digital */
}
static void a_clock_that_stays_is_no_reason_to_stop(void) {
    g_back_fails = 1;
    start(R5, "crash");                         /* asked for after every picture that died, and for digital */
    pthread_join(T, NULL);
    CHECK(g_backs == MAX_FAILS + 1 && g_stocks == 1 && has("analog.status", "state=failed"));
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    file("analog.cmd", "set-mode digital\n");
    pthread_join(T, NULL);
    CHECK(g_rc == 0 && g_backs == 1 && g_stocks == 1 && has("analog.status", "state=digital"));
    g_back_fails = 0;
}
static void search_then_choose(void) {
    start("search common\n", "good");
    CHECK(until("analog.status", "searched") && has("scan-results.txt", "common"));
    usleep(50000);
    CHECK(g_stocks == 0);
    file("analog.cmd", R6);
    CHECK(until("analog.status", "name=R6"));
    end();
    CHECK(g_stocks == 1);
}
static void live_spectrum_then_choose(void) {
    start("search live common\n", "good");
    CHECK(until("analog.status", "state=live") && has("analog.status", "scope=common"));
    file("analog.cmd", R6);
    CHECK(until("analog.status", "name=R6"));
    end();
    CHECK(g_stocks == 1);
}
static void live_spectrum_no_ipc_keeps_mode(void) {
    start("search live all beef\n", "no-ipc");
    CHECK(until("analog.status", "live_error=1"));
    usleep(50000);
    /* Must NOT abandon saved analog mode or exit as a radio fault */
    CHECK(has("analog.conf", "mode=1") && g_stocks == 0);
    file("analog.cmd", R6);
    CHECK(until("analog.status", "name=R6"));
    end();
    CHECK(g_rc == 0 && g_stocks == 1);
}
static void live_spectrum_stops_when_requester_gone(void) {
    char lp[300];
    snprintf(lp, sizeof lp, "%s/%s", g_dir, SERVICE_LIST);
    int fd = open(lp, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    CHECK(fd >= 0 && flock(fd, LOCK_EX) == 0);
    start("search live common cafe\n", "good");
    CHECK(until("analog.status", "state=live") && has("analog.status", "req=cafe"));
    /* Simulate abrupt Search exit: release list.lock without sending a command */
    close(fd);
    CHECK(until("analog.status", "state=searched"));
    end();
    CHECK(g_rc == 0 && g_stocks == 1);
}
static void crashes_end_in_digital(void) {
    start(R5, "crash");
    pthread_join(T, NULL);
    CHECK(g_rc == 1 && g_stocks == 1 && g_loads == 1 + (MAX_FAILS - 2));
    CHECK(g_backs == MAX_FAILS + 1);            /* after every picture that died, and for digital */
    CHECK(has("analog.status", "state=failed") && has("analog.conf", "mode=0") && !has("analog.conf", "mode=1") && has("analog.conf", "band=R"));
}
static void hang_is_restarted(void) {
    start(R5, "hang");
    for (int i = 0; i < 600 && g_loads < 2; i++) usleep(5000);
    CHECK(g_loads >= 2 && g_backs >= 1);        /* killed: its clock is put back */
    end();
    CHECK(g_stocks == 1);
}
static void stop_always_restores(void) {
    start(R5, "deaf");                          /* a child that ignores SIGTERM */
    CHECK(until("analog.status", "name=R5"));
    end();
    CHECK(g_rc == 0 && g_stocks == 1 && has("analog.conf", "mode=1"));
    CHECK(g_backs == 2);                        /* after the kill, and for digital */
    start(R5, "falls");                         /* a picture that dies while it is told to end: before the next one */
    CHECK(until("analog.status", "name=R5"));
    file("analog.cmd", R6);
    for (int i = 0; i < 400 && !g_backs; i++) usleep(5000);
    CHECK(g_backs == 1);
    end();
    start(NULL, "good");                        /* stopped in the middle of loading */
    pthread_join(T, NULL);
    start(R5, "good"); g_load_ms = 100000;
    for (int i = 0; i < 400 && !g_loads; i++) usleep(1000);
    end();
    CHECK(g_stocks == 1 && !has("radio", "-"));
}
static void radio_that_does_not_load(void) {
    g_load_fails = 1;
    start(R5, "good");
    pthread_join(T, NULL);
    CHECK(g_rc == 1 && g_loads == 1 && !g_quiets && g_stocks == 1 && has("analog.conf", "mode=0"));
    g_load_fails = 0;
}
static void after_a_killed_service(void) {
    char b[64];
    get("/proc/sys/kernel/random/boot_id", b, sizeof b);
    file("radio", b);
    tg_rc_state s;
    CHECK(!tg_rc_read(data, &s));
    int worker = tg_rc_update(data, &s, TG_RC_TAKE, TG_RC_ANALOG, ANALOG_RESTORE_GFSK);
    CHECK(worker >= 0 && analog_worker(data, worker, s.lease));
    start(R6, "good");
    CHECK(ended() && g_rc && !g_loads && !g_stocks && has("radio", "-"));
    close(worker);
    gone("analog.cmd");
    start(NULL, "good");                        /* nothing asked: clean up */
    pthread_join(T, NULL);
    CHECK(g_stocks == 1 && !has("radio", "-"));
    file("radio", "another-boot\n");            /* the power cycle did it already */
    start("set-mode digital\n", "good");
    pthread_join(T, NULL);
    CHECK(g_stocks == 0 && has("radio", "another-boot") && g_rc != 0);
    gone("radio"); gone("analog.cmd");
}
static void only_one(void) {
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    volatile int q = 0;
    const pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        const int before = dup(STDERR_FILENO);
        close(before);
        const int rc = analog_service(g_dir, "/proc/self/exe", &q, sv[1], ".");
        _exit(rc == 0 && g_stocks == 0 && dup(STDERR_FILENO) == before ? 0 : 1);
    }
    int st = 1;
    while (waitpid(-1, &st, 0) < 0 && errno == EINTR) { }
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(has("radio", "-"));
    end();
}

/* After 20 MHz the radio gives 10 MHz nothing until it is loaded again */
static void narrow_after_wide_gets_a_fresh_radio(void) {
    start(R5, "good");                          /* 20 MHz: no settings file */
    CHECK(until("analog.status", "name=R5") && g_loads == 1);
    file("analog.cmd", "search all\n");
    CHECK(until("analog.status", "searched") && g_loads == 2);
    file("analog.cmd", R6);
    CHECK(until("analog.status", "name=R6") && g_loads == 2);
    file("settings.conf", "bandwidth=10 MHz\n");
    for (int i = 0; i < 400 && g_loads < 3; i++) usleep(5000);
    CHECK(g_loads == 3 && until("analog.status", "name=R6"));
    file("analog.cmd", "search all\n");        /* 10 MHz after 10 MHz: the same radio */
    CHECK(until("analog.status", "searched") && g_loads == 3);
    end();
    gone("settings.conf");
}
static void search_without_samples_gets_a_fresh_radio(void) {
    gone("scan-results.txt.deaf");
    start("search all\n", "deaf-once");
    CHECK(until("analog.status", "searched") && g_loads == 2);
    end();
    gone("scan-results.txt.deaf");
}

static void list_gets_the_plane(void) {
    char p[128];
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    snprintf(p, sizeof p, "%s/%s", g_dir, SERVICE_LIST);
    int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    CHECK(flock(fd, LOCK_EX) == 0 && until("analog.status", "state=paused"));
    file("analog.cmd", R6);                     /* chosen with the list still open */
    usleep(60000);
    CHECK(has("analog.status", "state=paused"));
    close(fd);                                  /* closed, or died */
    CHECK(until("analog.status", "name=R6") && g_loads == 1 && g_stocks == 0);
    fd = open(p, O_RDWR | O_CLOEXEC);
    CHECK(flock(fd, LOCK_EX) == 0);
    file("analog.cmd", "search all\n");         /* a search needs no plane */
    CHECK(until("analog.status", "searched"));
    end();
    CHECK(g_stocks == 1);
    close(fd);
}

#define H10 "hold freq 5695 bw 10 holder foxhunt\n"
static const char *const O4 = "locked=1\nband=R\nmode=0\n";

static void hold_commands(void) {
    const want_t w = parse("hold freq 5695 bw 20 holder fox.hunt-2");
    CHECK(w.what == W_HOLD && w.mhz == 5695 && w.bw == 20 && !strcmp(w.holder, "fox.hunt-2"));
    CHECK(parse("hold freq 5695 bw 10 holder foxhunt more to come").bw == 10);
    CHECK(parse("hold freq 5695 bw 40 holder x").what == W_NOTHING && parse("hold freq 5469 bw 10 holder x").what == W_NOTHING);
    CHECK(parse("hold freq 5970 bw 10 holder x").what == W_NOTHING && parse("hold freq 5695").what == W_NOTHING && parse("hold").what == W_NOTHING);
    CHECK(parse("hold freq 5695 bw 10").what == W_NOTHING && parse("hold freq 5695 bw 10 holder /x").what == W_NOTHING);
}
static void hold_from_o4(void) {
    g_conf = O4;
    CHECK(hold_take());
    start(H10, "good");
    CHECK(until("analog.status", "state=holding\nlink=0\nholder=foxhunt\nfreq=5695 bw=10"));
    CHECK(g_loads == 1 && has("radio", "-") && has("analog.conf", "mode=0"));
    file("analog.cmd", "hold freq 5740 bw 20 holder foxhunt\n");     /* another channel, the other width */
    CHECK(until("analog.status", "freq=5740 bw=20") && g_loads == 1 && g_stocks == 0);
    const int64_t t0 = mono_ms();
    hold_let_go();                                              /* BACK, or Fox Hunt ended: at once, not when stale */
    CHECK(ended() && mono_ms() - t0 < HOLD_STALE_MS / 2);
    CHECK(g_rc == 0 && g_stocks == 1 && !has("radio", "-") && has("analog.status", "state=digital") && has("analog.conf", "mode=0"));
    g_conf = O4;
}
static void no_lease_no_load(void) {
    start(H10, "good");
    pthread_join(T, NULL);
    CHECK(!g_loads && !g_stocks && has("analog.status", "state=digital"));
}
static void hold_over_a_picture(void) {
    g_conf = "locked=1\nband=R\nmode=1\n";
    file("settings.conf", "bandwidth=10 MHz\n");                /* the picture at 10 MHz, the hold at 20 */
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    CHECK(hold_take());
    file("analog.cmd", "hold freq 5695 bw 20 holder foxhunt\n");
    CHECK(until("analog.status", "state=holding") && has("analog.status", "bw=20"));
    hold_let_go();
    CHECK(until("analog.status", "name=R5") && g_loads == 2 && g_stocks == 0 && has("analog.conf", "mode=1"));    /* 10 MHz after 20 */
    end();
    CHECK(g_stocks == 1);
    gone("settings.conf");
}
/* Fox Hunt's Width row: a held radio from 20 to 10 MHz is loaded again, from 10 to 20 and at 20 it is not */
static void a_hold_narrowed_gets_a_fresh_radio(void) {
    g_conf = O4;
    CHECK(hold_take());
    start(H10, "good");
    CHECK(until("analog.status", "freq=5695 bw=10") && g_loads == 1);
    file("analog.cmd", "hold freq 5695 bw 20 holder foxhunt\n");
    CHECK(until("analog.status", "freq=5695 bw=20") && g_loads == 1);
    file("analog.cmd", "hold freq 5740 bw 20 holder foxhunt\n");
    CHECK(until("analog.status", "freq=5740 bw=20") && g_loads == 1);
    file("analog.cmd", "hold freq 5740 bw 10 holder foxhunt\n");
    CHECK(until("analog.status", "freq=5740 bw=10") && g_loads == 2);
    file("analog.cmd", "hold freq 5695 bw 10 holder foxhunt\n");
    CHECK(until("analog.status", "freq=5695 bw=10") && g_loads == 2);
    hold_let_go();
    CHECK(ended() && g_rc == 0 && g_stocks == 1);
    g_conf = O4;
}
static void killed_holder(void) {
    int ready[2];
    CHECK(pipe(ready) == 0);
    const pid_t pid = fork();
    if (pid == 0) {
        char p[128];
        snprintf(p, sizeof p, "%s/%s", g_dir, TG_FILE_ANALOG_HOLD_LOCK);
        const int fd = open(p, O_RDWR | O_CREAT, 0644);
        if (fd < 0 || flock(fd, LOCK_EX) != 0 || write(ready[1], "1", 1) != 1) _exit(1);
        for (;;) { futimens(fd, NULL); usleep(5000); }
    }
    char c;
    CHECK(read(ready[0], &c, 1) == 1);
    close(ready[0]); close(ready[1]);
    g_conf = O4;
    start(H10, "good");
    CHECK(until("analog.status", "state=holding"));
    kill(pid, SIGKILL);                                         /* the kernel lets go of its lock */
    waitpid(pid, NULL, 0);
    CHECK(ended() && g_stocks == 1 && has("analog.status", "state=digital"));
}
static void hung_holder(void) {
    g_conf = O4;
    CHECK(hold_take());
    const int fd = g_holder;
    g_holder = -1;                                              /* holds the lock, never touches it */
    start(H10, "good");
    CHECK(until("analog.status", "state=holding"));
    const int64_t t0 = mono_ms();
    CHECK(ended() && g_stocks == 1 && has("analog.status", "state=digital"));
    CHECK(mono_ms() - t0 < 3 * HOLD_STALE_MS);
    close(fd);
}
static void hold_while_armed(void) {
    g_conf = O4;
    file("flying", "");
    CHECK(hold_take());
    start(H10, "good");
    pthread_join(T, NULL);
    CHECK(!g_loads && !g_stocks && has("analog.status", "state=digital") && has("analog.conf", "mode=0"));
    hold_let_go();
    gone("flying");
}
static void hold_failures(void) {
    g_conf = O4;
    CHECK(hold_take());
    start(H10, "crash");
    CHECK(ended());
    CHECK(g_rc == 1 && g_stocks == 1 && g_loads == 1 + (MAX_FAILS - 2) && has("analog.status", "state=failed"));
    start(H10, "hang");                                         /* the lease still held */
    for (int i = 0; i < 600 && g_loads < 2; i++) { futimens(g_holder, NULL); usleep(5000); }
    CHECK(g_loads >= 2);
    end();
    CHECK(g_stocks == 1);
    g_load_fails = 2;
    start(H10, "good");
    CHECK(ended() && g_rc && g_loads == 1 && g_stocks == 1);
    g_load_fails = 0;
    start(H10, "deaf");
    CHECK(until("analog.status", "state=holding"));
    end();                                                      /* stopped mid-hold */
    CHECK(g_rc == 0 && g_stocks == 1);
    hold_let_go();
}
static void a_picture_waits_for_the_lease(void) {
    g_conf = O4;
    CHECK(hold_take());
    start(H10, "good");
    CHECK(until("analog.status", "state=holding"));
    file("analog.cmd", R6);                                     /* Analog FPV chosen from the CLI meanwhile */
    touching(3 * HOLD_STALE_MS / 2);
    CHECK(until("analog.status", "state=holding") && !has("analog.status", "name=R6") && g_loads == 1);
    hold_let_go();
    CHECK(until("analog.status", "name=R6") && g_stocks == 0 && g_loads == 1);
    end();
}
static void a_lease_wins_over_a_pending_picture(void) {
    g_conf = O4;
    CHECK(hold_take());
    start(R5 H10, "good");                                      /* the picture asked first, the hold in the same round */
    CHECK(until("analog.status", "state=holding") && g_loads == 1);
    hold_let_go();
    CHECK(until("analog.status", "name=R5") && g_stocks == 0);
    end();
    CHECK(hold_take());
    start(H10 R6, "good");                                      /* and the other way round */
    CHECK(until("analog.status", "state=holding"));
    touching(50);
    CHECK(until("analog.status", "state=holding") && !has("analog.status", "name=R6"));
    hold_let_go();
    CHECK(until("analog.status", "name=R6"));
    end();
}
static void no_search_while_held(void) {
    g_conf = O4;
    CHECK(hold_take());
    start(H10, "good");
    CHECK(until("analog.status", "state=holding"));
    file("analog.cmd", "search all\n");
    CHECK(until("analog.status", "refused=search all"));
    CHECK(!has("scan-results.txt", "all") && g_loads == 1);
    CHECK(until_not("analog.status", "refused") && until("analog.status", "state=holding"));  /* the hold's next status */
    hold_let_go();
    CHECK(ended() && g_stocks == 1 && has("analog.status", "state=digital"));
}
static void an_aircraft_chosen_ends_the_lease(void) {
    g_conf = O4;
    CHECK(hold_take());
    start(H10, "good");
    CHECK(until("analog.status", "state=holding"));
    file("analog.cmd", "set-mode digital\n");
    CHECK(ended() && g_stocks == 1 && has("analog.status", "state=digital"));
    hold_let_go();
}
static int quiet_comes(void) { for (int i = 0; i < 400 && !g_quiet; i++) usleep(5000); return g_quiet; }
static void module_is_quiet_while_analog_is_on(void) {
    start(R5, "good");
    CHECK(quiet_comes());
    file("analog.cmd", R6);
    CHECK(until("analog.status", "name=R6") && g_quiet && g_quiets == 1);
    file("analog.cmd", "set-mode digital\n");
    pthread_join(T, NULL);
    CHECK(!g_quiet);
    start("search all\n", "good");
    CHECK(quiet_comes());
    end();
    CHECK(!g_quiet);
    start(R5, "crash");
    pthread_join(T, NULL);
    CHECK(g_rc == 1 && !g_quiet);
    g_full = 1;                 /* the UI ended while it recorded */
    start(R5, "good");
    CHECK(quiet_comes() && g_full);
    end();
    CHECK(!g_full);
    g_full_late = 1;            /* the UI started a recording while the service was ending */
    start(R5, "good");
    CHECK(quiet_comes());
    end();
    CHECK(g_stocks == 1 && !g_full);
    g_full_late = 0;
    CHECK(!g_late);             /* before the radio, which may take longer than tgd waits */
}
static void module_is_left_to_the_updater_at_the_start(void) {
    g_up = TG_GFSK_UP_MS - 1;
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    usleep(60000);
    CHECK(!g_quiets);
    g_up = TG_GFSK_UP_MS;
    usleep(60000);
    CHECK(!g_quiets);
    file("analog.cmd", R6);
    CHECK(quiet_comes());
    end();
    g_up = 1000000;
}
static void module_comes_back_after_a_killed_service(void) {
    char b[64];
    get("/proc/sys/kernel/random/boot_id", b, sizeof b);
    file("radio", b);
    orphan();
    g_quiet = 1;
    start(NULL, "good");
    pthread_join(T, NULL);
    CHECK(!g_quiet);
}
static void module_comes_back_for_an_armed_aircraft(void) {
    char b[64];
    get("/proc/sys/kernel/random/boot_id", b, sizeof b);
    file("radio", b);
    orphan();
    file("flying", "");
    g_quiet = 1;
    g_arms = 1; g_load_fails = 100;
    start(R5, "good");
    pthread_join(T, NULL);
    CHECK(!g_stocks && g_quiet && !g_loads);
    g_arms = g_load_fails = 0;
    gone("flying"); gone("analog.cmd");
    start(NULL, "good");
    pthread_join(T, NULL);
    CHECK(g_stocks == 1 && !g_quiet);
}
static void failed_quiet_restores_before_view(void) {
    g_quiet_fails = 1;
    start(R5, "good");
    CHECK(ended() && g_rc && g_quiets == 1 && g_stocks == 1 && has("analog.status", "state=failed"));
    g_quiet_fails = 0;
}

static void picture_guard_gap(void) {
    tg_rc_state before, after;
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    CHECK(!tg_rc_read(data, &before));
    analog_guard aged = { .quiet = 1, .grant = before.grant };
    CHECK(!tg_rc_now(&aged.sampled));
    aged.sampled -= TG_LIMIT_ANALOG_GUARD_MS + 1;
    CHECK(send(sv[0], &aged, sizeof aged, MSG_NOSIGNAL) == sizeof aged);
    CHECK(until("analog.status", "state=paused"));
    usleep(1650000);
    CHECK(has("analog.status", "state=paused") && !g_stocks && g_loads == 1);
    pulse(1, 0);
    CHECK(until("analog.status", "name=R5"));
    CHECK(!tg_rc_read(data, &after) && after.lease == before.lease && !after.recovering);
    CHECK(send(sv[0], &aged, sizeof aged, MSG_NOSIGNAL) == sizeof aged);
    CHECK(until("analog.status", "state=paused"));
    CHECK(!tg_rc_update(data, &after, TG_RC_REQUEST, TG_RC_FOXHUNT, 0));
    pulse(1, 1);
    CHECK(ended() && !g_rc && g_stocks == 1 && g_loads == 1);
    CHECK(!tg_rc_read(data, &after) && !after.owner);
    CHECK(!tg_rc_update(data, &after, TG_RC_CANCEL, TG_RC_FOXHUNT, after.ticket));
}

static void coordinated_release(void) {
    tg_rc_state s;
    CHECK(!tg_rc_read(data, &s));
    analog_guard stale = { .sampled = UINT64_MAX, .grant = s.grant, .quiet = 1 };
    int bad[2];
    CHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, bad));
    file("analog.cmd", R6);
    g_loads = g_stocks = g_quit = 0;
    g_load_fails = MAX_FAILS;
    for (int i = 0; i < 3; i++) {
        if (i) CHECK(!tg_rc_now(&stale.sampled));
        if (i == 1) stale.quiet = 0;
        if (i == 2) { stale.quiet = 1; stale.grant++; }
        CHECK(send(bad[0], &stale, sizeof stale, MSG_NOSIGNAL) == sizeof stale);
        CHECK(analog_service(g_dir, "/proc/self/exe", &g_quit, bad[1], ".") && !g_loads && !g_stocks);
    }
    close(bad[0]); close(bad[1]);
    g_load_fails = 0;
    verified = -1;
    start(R5, "good");
    CHECK(ended() && g_rc && !g_loads && !g_stocks && !tg_rc_read(data, &s) && !s.owner);
    verified = 1;
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    CHECK(!tg_rc_read(data, &s) && s.owner == TG_RC_ANALOG && s.obligations == ANALOG_RESTORE_GFSK);
    pulse(0, 0);
    CHECK(!tg_rc_update(data, &s, TG_RC_REQUEST, TG_RC_FOXHUNT, 0));
    file("analog.cmd", R6);
    usleep(50000);
    CHECK(!g_stocks && has("analog.status", "name=R5"));
    CHECK(!tg_rc_update(data, &s, TG_RC_CANCEL, TG_RC_FOXHUNT, s.ticket));
    gone("analog.cmd");
    pulse(1, 0);
    CHECK(!tg_rc_update(data, &s, TG_RC_REQUEST, TG_RC_FOXHUNT, 0));
    pulse(1, 1);
    CHECK(ended() && g_stocks == 1 && !g_rc);
    CHECK(!tg_rc_read(data, &s) && !s.owner && s.front == TG_RC_ANALOG && s.target == TG_RC_FOXHUNT);
    start(R6, "good");
    pulse(1, 1);
    CHECK(ended() && !g_loads && !g_stocks);
    CHECK(!tg_rc_update(data, &s, TG_RC_CANCEL, TG_RC_FOXHUNT, s.ticket));
    verified = 0;
    start(R5, "good");
    CHECK(until("analog.status", "name=R5"));
    end();
    CHECK(g_rc && g_stocks == 1 && has("radio", "unverified"));
    CHECK(!tg_rc_read(data, &s) && s.owner == TG_RC_ANALOG);
    start(R6, "good");
    CHECK(ended() && g_rc && !g_loads && !g_stocks);
}

int main(int argc, char **argv) {
    data = analog_data(".");
    if (argc > 1) {
        if (argc < 5 || strcmp(argv[1], "worker") || !analog_worker(data, atoi(argv[2]), strtoull(argv[3], NULL, 10))) return 2;
        return child(argc - 3, argv + 3);
    }
    tg_rc_state s;
    if (data < 0 || tg_rc_provision(data) || tg_rc_read(data, &s) || tg_rc_update(data, &s, TG_RC_START, TG_RC_NONE, 1) ||
        tg_rc_update(data, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0) || tg_rc_update(data, &s, TG_RC_ACCEPT, TG_RC_ANALOG, s.ticket)) return 1;
    signal(SIGUSR1, on_quit);
    if (!freopen("/dev/null", "w", stderr)) return 1;
    snprintf(g_dir, sizeof g_dir, "./tg-service-XXXXXX");
    if (!mkdtemp(g_dir)) return 1;
    snprintf(g_settings, sizeof g_settings, "%s/settings.conf", g_dir);
    setenv("SETTINGS", g_settings, 1);
    giving_up_keeps_unknown_keys();
    worker_environment();
    log_stays_small(); log_stays_small_while_viewing(); no_command_is_lost(); half_a_command_is_taken_back(); giving_up_spares_a_newer_choice(); an_armed_aircraft_keeps_its_radio(); nor_is_it_taken_by_a_second_try(); commands(); view_retune_leave(); a_clock_that_stays_is_no_reason_to_stop(); search_then_choose(); live_spectrum_then_choose(); live_spectrum_no_ipc_keeps_mode(); live_spectrum_stops_when_requester_gone(); crashes_end_in_digital(); hang_is_restarted();
    stop_always_restores(); radio_that_does_not_load(); after_a_killed_service(); only_one(); list_gets_the_plane();
    hold_commands(); hold_from_o4(); no_lease_no_load(); hold_over_a_picture(); killed_holder(); hung_holder(); hold_while_armed();
    hold_failures(); a_picture_waits_for_the_lease(); a_lease_wins_over_a_pending_picture(); no_search_while_held();
    an_aircraft_chosen_ends_the_lease(); a_hold_narrowed_gets_a_fresh_radio();
    narrow_after_wide_gets_a_fresh_radio(); search_without_samples_gets_a_fresh_radio();
    module_is_quiet_while_analog_is_on(); module_is_left_to_the_updater_at_the_start(); module_comes_back_after_a_killed_service();
    module_comes_back_for_an_armed_aircraft(); failed_quiet_restores_before_view();
    picture_guard_gap();
    coordinated_release();
    puts(fails ? "FAILED" : "ok");
    return fails != 0;
}
