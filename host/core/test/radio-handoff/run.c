#include <assert.h>
#include <sys/prctl.h>
#include "../../../../mods/analog/entry.c"
#include "../../../../mods/analog/record.c"
#include "../../../../mods/analog/ui_coord.h"
#include "../../../../mods/analog/view/service.h"

/* The service calls these from capture.c and trim.c; this harness has no DJI capture or panel clock. */
int capture_full(int on) { (void)on; return 0; }
int trim_back(void) { return 0; }

#define DATA "." TG_PATH_DATA
#define A "." TG_PATH_ANALOG_DIR
#define FOX DATA "/foxhunt"

void serve_authority(int gate);
int select_fox(void);
void close_fox(uint64_t grant);

static int recorder = IDLE, refused, overlay, verify, loaded, hushed;
static void *manager_stub(void) { return &recorder; }
static int recorder_state(void *p) { return *(int *)p; }
static void log_stub(char level, const char *mod, const char *fmt, ...) {}
static int cfg_stub(const char *mod, const char *key, char *buf, int n) { return -1; }
int stock_ui_flying(void) { return 0; }
int stock_ui_closed(void) { return !overlay; }
void stock_ui_radio_state(int busy, uint64_t grant) {}
void stock_ui_refuse_later(const char *msg) { if (!strcmp(msg, "Stop recording first")) refused++; }
uint64_t stock_ui_sample(void) { uint64_t now; assert(!tg_rc_now(&now)); return now; }
int see_through_clear(void) { return SEE_THROUGH_GO; }

static tg_rc_state snapshot(void) {
    tg_rc_state s;
    assert(!tg_rc_read(g_data, &s));
    return s;
}

static void exclusive(void) {
    tg_rc_state s = snapshot();
    assert(s.owner == TG_RC_ANALOG && s.grant && s.lease && tg_rc_live(&s));
    assert(tg_rc_lock(g_data, TG_FILE_RADIO_LOCK, 0, &s.lock_ino) < 0 && errno == EWOULDBLOCK);
}

int radio_load(const char *hook, const volatile int *stop) {
    exclusive();
    assert(!loaded);
    loaded = 1;
    return 0;
}
int radio_hooked(void) { return loaded; }
int gfsk_quiet(void) { exclusive(); hushed = 1; return 0; }
void gfsk_back(void) { exclusive(); hushed = 0; }
int radio_stock(int wait) {
    exclusive();
    assert(wait && loaded && !hushed && !files_missing(A "/writer.closed"));
    loaded = 0;
    return 0;
}
static int verified(void) { exclusive(); return verify && !loaded && !hushed; }

static volatile sig_atomic_t stopped;
static void stop(int sig) { stopped = 1; }
static int picture(char **argv) {
    assert(analog_worker(g_data, atoi(argv[2]), strtoull(argv[3], NULL, 10)));
    exclusive();
    signal(SIGTERM, stop);
    const char text[] = "state=viewing\nlink=1\n";
    assert(!files_replace(argv[7], text, sizeof text - 1));
    while (!stopped) usleep(10000);
    assert(!files_replace(A "/writer.closed", "1", 1));
    return 0;
}

static pid_t child(void) {
    pid_t parent = getpid(), pid = fork();
    assert(pid >= 0);
    if (!pid) {
        assert(!prctl(PR_SET_PDEATHSIG, SIGKILL) && getppid() == parent);
        alarm(10);
    }
    return pid;
}

static void joined(pid_t pid, int code) {
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == code);
}

static int contains(const char *path, const char *value) {
    char text[512];
    return read_file(path, text, sizeof text) > 0 && strstr(text, value);
}

#define UNTIL(expr) do { \
    uint64_t end = stock_ui_sample() + 2500; \
    while (!(expr) && stock_ui_sample() < end) { coordinate(); usleep(10000); } \
    assert(expr); \
} while (0)

static pid_t ask_analog(int switched) {
    pid_t pid = child();
    if (!pid) {
        for (int fd = 3; fd < 256; fd++) close(fd);
        int was_peer = 0;
        if (!ui_select(A, 1, 0, 0, &was_peer)) _exit(1);
        assert(was_peer == switched);
        assert(!ui_command(g_cmd, "set-mode analog band R ch 5 freq 5806"));
        _exit(0);
    }
    return pid;
}

static pid_t ask_fox(void) {
    pid_t pid = child();
    if (!pid) _exit(select_fox());
    return pid;
}

static void drain_dirty(int gate, pid_t authority, pid_t requester, uint64_t owner, uint64_t lease) {
    assert(snapshot().lease == lease && snapshot().front == owner && snapshot().target);
    assert(write(gate, "D", 1) == 1);
    joined(authority, 0);
    joined(requester, 1);
    tg_rc_state dirty = snapshot();
    assert(!tg_rc_live(&dirty) && dirty.draining && !dirty.target && dirty.owner == owner && dirty.lease == lease);
}

static void setup(void) {
    static const tg_host host = { .log = log_stub, .cfg_get = cfg_stub };
    H = &host;
    R.get = manager_stub;
    R.state = recorder_state;
    strcpy(g_dir, A);
    strcpy(g_cmd, A "/" TG_FILE_ANALOG_CMD);
    strcpy(g_conf, A "/analog.conf");
    strcpy(g_status, A "/" TG_FILE_ANALOG_STATUS);
    strcpy(g_lock, A "/" TG_FILE_ANALOG_SERVICE_LOCK);
    strcpy(g_leave, A "/" TG_FILE_ANALOG_LEAVE);
    strcpy(g_enter, A "/analog-enter");
    strcpy(g_menu, A "/menu.cmd");
    strcpy(g_radio, A "/radio");
    strcpy(g_hold, A "/" TG_FILE_ANALOG_HOLD_LOCK);
    strcpy(g_view, "/proc/self/exe");
    strcpy(g_hook, "verified");
    strcpy(g_out, A "/service.log");
    assert(!tgc_mkdirs(A, 0700) && !tgc_mkdirs(FOX, 0700) && !tgc_mkdirs("." TG_PATH_RUN, 0700));
}

int main(int argc, char **argv) {
    char cwd[512];
    assert(getcwd(cwd, sizeof cwd) && !setenv("TG_ROOT", cwd, 1));
    if (argc == 1) setup();
    g_data = analog_data(DATA);
    assert(g_data >= 0);
    if (argc == 10 && !strcmp(argv[1], "worker")) return picture(argv);
    if (argc == 3 && !strcmp(argv[1], "serve")) {
        volatile int quit = 0;
        alarm(10);
        verify = !strcmp(argv[2], "verified");
        return service(A, "/proc/self/exe", "sim", &quit, 3, DATA, verified);
    }
    assert(argc == 1);
    int gate[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, gate));
    pid_t authority = child();
    if (!authority) { close(gate[0]); serve_authority(gate[1]); _exit(0); }
    close(gate[1]);
    char ready;
    assert(read(gate[0], &ready, 1) == 1 && ready == 'R');
    tg_rc_state initial = snapshot();
    assert(tg_rc_live(&initial));
    pid_t analog = ask_analog(0);
    UNTIL(contains(g_status, "state=viewing"));
    joined(analog, 0);
    exclusive();
    uint64_t first = snapshot().lease;
    int ui = analog_data(FOX);
    assert(ui >= 0 && !flock(ui, LOCK_EX | LOCK_NB));
    overlay = 1;
    const int states[] = { STARTING, RECORDING, STOPPING, IDLE };
    for (int i = 0; i < 4; i++) {
        recorder = states[i];
        atomic_store(&own, recorder == IDLE ? ENDING : 0);
        pid_t request = ask_fox();
        UNTIL(refused == i + 1);
        joined(request, 1);
        assert(snapshot().lease == first && !snapshot().ticket && files_missing(A "/writer.closed"));
    }
    atomic_store(&own, 0);
    pid_t fox = ask_fox();
    UNTIL(!snapshot().owner && !service_runs());
    assert(snapshot().front == TG_RC_ANALOG && snapshot().target == TG_RC_FOXHUNT && !files_missing(A "/writer.closed"));
    overlay = 0;
    UNTIL(snapshot().front == TG_RC_FOXHUNT);
    joined(fox, 0);
    uint64_t grant = snapshot().grant;
    assert(!snapshot().owner && g_block_convert);
    int hold = open(FOX "/hold.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    assert(hold >= 0 && !flock(hold, LOCK_EX | LOCK_NB));
    char id[64], guard[192];
    assert(read_file(TG_PATH_BOOT_ID, id, sizeof id) > 0);
    int n = snprintf(guard, sizeof guard, "safe=1\nstate=safe\nconnected=0\nmotors=0\nboot=%s", id);
    assert(!files_replace(FOX "/flying", guard, n) && !cmd_append(FOX "/analog.cmd", "hold freq 5695 bw 10 holder foxhunt"));
    pid_t receiver = child();
    if (!receiver) { execl(getenv("FH_STUB_EXE"), "fox", "worker", FOX, (char *)NULL); _exit(127); }
    UNTIL(contains(FOX "/analog.status", "state=holding"));
    assert(snapshot().owner == TG_RC_FOXHUNT && snapshot().lease != first);
    assert(!unlink(A "/writer.closed"));
    strcpy(g_hook, "unverified");
    uint64_t fox_lease = snapshot().lease;
    analog = ask_analog(1);
    if (getenv("STUB_UNVERIFIED")) {
        UNTIL(contains(FOX "/analog.status", "reason=restore-unconfirmed"));
        joined(receiver, 1);
        close(hold); close(ui);
        close_fox(grant);
        assert(files_missing(g_cmd) && !files_missing(FOX "/radio.owner"));
        drain_dirty(gate[0], authority, analog, TG_RC_FOXHUNT, fox_lease);
        return 0;
    }
    UNTIL(!snapshot().owner);
    joined(receiver, 0);
    assert(snapshot().front == TG_RC_FOXHUNT && snapshot().target == TG_RC_ANALOG);
    assert(contains(FOX "/stub.log", "load\nstock\n") && files_missing(g_cmd));
    close(hold); close(ui);
    close_fox(grant);
    UNTIL(contains(g_status, "state=viewing"));
    joined(analog, 0);
    exclusive();
    uint64_t second = snapshot().lease;
    assert(second != first);
    fox = ask_fox();
    UNTIL(contains(g_radio, "unverified") && !service_runs());
    drain_dirty(gate[0], authority, fox, TG_RC_ANALOG, second);
    return 0;
}
