/*
 * Host test for the analog entry logic (entry.c, no device): the decision
 * table over text buffers, exactly as the worker reads the files.
 */
#include <stdio.h>
#include <time.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <math.h>

#define TG_ANALOG_TEST 1
#define ANALOG_TEST_SESSION 1
#include "../entry.c"
#include "../movtime.c"
#undef TG_PATH_ANALOG_RECORD
static char test_request[128];
#define TG_PATH_ANALOG_RECORD test_request
#include "../record.c"
#include "../playback.c"
#include "../see_through.c"
static int fake_analog = 1, fake_flying;
static uint64_t fixed_sample;
int stock_ui_analog(void) { return fake_analog; }
int stock_ui_flying(void) { return fake_flying; }
uint64_t stock_ui_sample(void) { uint64_t now; return fixed_sample ? fixed_sample : !tg_rc_now(&now) && !fake_flying ? now : 0; }
static int closed = 1;
int stock_ui_closed(void) { return closed; }
void stock_ui_radio_state(int busy, uint64_t grant) { (void)busy; (void)grant; }
static char stock_message[STOCK_UI_MESSAGE];
void stock_ui_set(int analog, int connecting, int hud_battery, const char *message) { (void)analog; (void)connecting; (void)hud_battery; snprintf(stock_message, sizeof stock_message, "%s", message); }
void stock_ui_idle(int idle) { (void)idle; }
void stock_ui_refuse_later(const char *why) { (void)why; }

static int toggled[2];
static void *toggled_self;
static void fake_vst_toggle(void *self) { toggled[0]++; toggled_self = self; }
static void fake_vlv_toggle(void *self) { toggled[1]++; toggled_self = self; }
#define PUSH_STATE _ZN10VstManager16pushVstStateToEWE20LIVEVIEW_VST_STATE_t19VST_SWITCH_RESULT_E
#define PUSH_TYPE _ZN10VstManager15pushVstTypeToEWE19LIVEVIEW_VST_TYPE_t
#define TAP_VLV _ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv

static int fails;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } \
} while (0)

static int rec_state = IDLE, rec_starts, rec_fail = 1;
static void *fake_rec_get(void) { static void *rm[RM_HANDLE / sizeof(void *) + 1]; return rm; }
static int fake_rec_start(void *rm)
{
    (void)rm; rec_starts++;
    if (rec_fail) return -1;
    rec_state = RECORDING;
    return 0;
}
static int fake_rec_stop(void *rm) { (void)rm; rec_state = IDLE; return 0; }
static int fake_rec_state(void *rm) { (void)rm; return rec_state; }
static int fake_stale_stop(void *rm)
{
    (void)rm;
    F_SET(F.pending, now_ns(CLOCK_MONOTONIC));  /* a new start between the sample and the lock */
    return STOPPING;
}
static struct { int type, reads, writes, reject, unacknowledged; } stream;
static int fake_stream_get(void *self, int *type)
{
    CHECK(self == &stream, "read from DJI's existing manager");
    stream.reads++;
    *type = stream.type;
    return 0;
}
static _Bool fake_stream_set(void *self, int type, _Bool save)
{
    CHECK(self == &stream && !save, "a temporary change on DJI's existing manager");
    stream.writes++;
    if (stream.reject) return 0;
    stream.type = type;
    return !stream.unacknowledged;
}

static int fake_run_path(int kind, const char *mod, char *out, int n) {
    return kind == TG_PATH_KIND_RUN && !mod ? snprintf(out, (size_t)n, "/run/test") : -1;
}

static int fake_state = IDLE, fake_result, fake_fields = 1;
static const char *setting = "DJI 30 fps";
static void *fake_get(void) { return &fake_state; }
static int get_state(void *p) { return *(int *)p; }
static int conv_peer = -1, held_first = -1;
/* Was the converter told to stop before DJI's recorder was asked to start? */
static int held(void) { char c = 0; return conv_peer >= 0 && recv(conv_peer, &c, 1, MSG_PEEK | MSG_DONTWAIT) == 1 && c == 'S'; }
static void *mgr_get(void) { return fake_rec_get(); }
static int mgr_state(void *rm) { (void)rm; return fake_state; }
static int mgr_start(void *rm) { (void)rm; if (held_first < 0) held_first = held(); if (!fake_result) fake_state = RECORDING; return fake_result; }
static int mgr_stop(void *rm) { (void)rm; if (!fake_result) fake_state = IDLE; return fake_result; }
static int fake_start(void *p) { if (held_first < 0) held_first = held(); if (!fake_result) *(int *)p = RECORDING; return fake_result; }
static int fake_stop(void *p) { if (!fake_result) *(int *)p = IDLE; return fake_result; }
static const char *fake_keep, *fake_idle_timeout;
static int get_fields(const char *mod, const char *key, char *buf, int n) {
    if (!mod && !strcmp(key, "recording")) return snprintf(buf, n, "%s", setting);
    if (!mod && !strcmp(key, "keep_raw")) return fake_keep ? snprintf(buf, n, "%s", fake_keep) : -1;
    if (!mod && !strcmp(key, "idle_timeout_s")) return fake_idle_timeout ? snprintf(buf, n, "%s", fake_idle_timeout) : -1;
    return !mod && !strcmp(key, "record_fields") ? snprintf(buf, n, "%d", fake_fields) : -1;
}
static void no_log(char level, const char *mod, const char *fmt, ...) { (void)level; (void)mod; (void)fmt; }

static void press_test(void) {
    char dir[] = "/tmp/tg-press-XXXXXX";
    if (!mkdtemp(dir)) { CHECK(0, "temporary directory"); return; }
    snprintf(test_request, sizeof test_request, "%s/record", dir);
    H = &(const tg_host){ .cfg_get = get_fields, .log = no_log };
    R.get = mgr_get; R.state = mgr_state; R.start = mgr_start; R.stop = mgr_stop;
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0, "a socket pair");
    g_conv_fd = sv[0]; conv_peer = sv[1];
    CHECK(record_quiet(), "nothing records: quiet");
    record_input_begin();
    CHECK(!record_freeze(1), "a press in flight prevents handoff");
    record_input_end();
    CHECK(record_freeze(1) && record_press(BY_RC, 0) && held_first == -1, "no new recording during handoff");
    record_freeze(0);
    R.get = NULL;
    CHECK(!record_quiet(), "without DJI's recorder in sight: never quiet");
    R.get = mgr_get;
    fake_result = -1;
    record_press(BY_QUICK_BAR, 0); record_step(1, NULL);
    CHECK(held_first == 1, "the converter is told to stop before DJI's recorder starts");
    CHECK(access(test_request, F_OK) < 0, "a refused DJI start does not request fields");
    char drain[16];
    while (recv(conv_peer, drain, sizeof drain, MSG_DONTWAIT) > 0) {}
    fake_result = 0;
    record_press(BY_RC, 0); record_step(1, NULL);
    CHECK(fake_state == RECORDING && !access(test_request, F_OK), "successful press requests both recordings");
    CHECK(!record_quiet(), "DJI records: not quiet");
    CHECK(!record_freeze(1), "DJI recording blocks a switch");
    fake_result = -1;
    record_press(BY_RC, 0); record_step(1, NULL);
    CHECK(fake_state == RECORDING && !access(test_request, F_OK), "a refused DJI stop keeps the request");
    fake_result = 0;
    record_press(BY_RC, 0); record_step(1, NULL);
    CHECK(fake_state == IDLE && access(test_request, F_OK) < 0, "a successful stop clears the request");
    record_freeze(0);
    fake_fields = 0;
    record_press(BY_RC, 0); record_step(1, NULL);
    CHECK(fake_state == RECORDING && access(test_request, F_OK) < 0, "setting off keeps DJI alone");
    record_step(0, NULL);
    setting = "H.264 full rate"; record_step(1, NULL);
    record_press(BY_QUICK_BAR, 0); record_step(1, NULL);
    char request[48], expect[48];
    snprintf(expect, sizeof expect, "avc=1 %lld\n", atomic_load(&since_ms) * 1000);
    CHECK(fake_state == IDLE && read_file(test_request, request, sizeof request) > 6 && !strcmp(request, expect), "H.264 suppresses the DJI DVR and names the press");
    CHECK(!record_runs() && record_requested() && record_own_seconds() < 0, "no REC and no time until the writer has a field");
    CHECK(!record_quiet() && held(), "our own take: not quiet, and the press stopped the converter");
    while (recv(conv_peer, drain, sizeof drain, MSG_DONTWAIT) > 0) {}
    int writer = open(test_request, O_RDWR);
    CHECK(writer >= 0 && flock(writer, LOCK_EX | LOCK_NB) == 0 && pwrite(writer, "2", 1, 4) == 1, "writer confirms start");
    usleep(1100000);
    record_step(1, NULL); CHECK(record_runs() && record_own_seconds() == 1, "the time counts from the press, not from the writer's answer");
    long long wait, press = atomic_load(&since_ms);
    CHECK(record_tick(press + 2300, &wait) == 2 && wait == 700, "the next second comes on the press's second boundary");
    CHECK(record_tick(press - 5, &wait) == -1, "no time before the press");
    setting = "DJI 30 fps"; record_step(1, NULL);
    record_press(BY_RC, 0); record_step(1, NULL);
    CHECK(!record_runs() && !record_requested(), "a stop takes REC and the shortcut's red away at once");
    record_press(BY_RC, 0);
    CHECK(fake_state == IDLE && read_file(test_request, request, sizeof request) == (int)strlen(expect) + 1 && request[strlen(expect)] == '!', "no DJI DVR while the take drains");
    CHECK(!record_quiet() && !record_freeze(1), "a draining take blocks a switch");
    record_freeze(0);
    fake_analog = 0;
    CHECK(record_press(BY_RC, 0) == 1, "drain still owns Record when the picture goes digital");
    fake_analog = 1;
    close(writer); record_step(1, NULL); CHECK(!record_runs() && record_own_seconds() < 0, "end clears REC and its time");
    CHECK(record_quiet(), "after the take: quiet again");
    setting = "Raw full rate"; record_step(1, NULL); record_press(BY_RC, 0); record_step(1, NULL);
    CHECK(fake_state == IDLE && read_file(test_request, request, sizeof request) > 6 && !strncmp(request, "raw=1 ", 6), "raw suppresses the DJI DVR");
    writer = open(test_request, O_RDWR);
    CHECK(writer >= 0 && pwrite(writer, "0", 1, 4) == 1, "writer refuses full card");
    close(writer); record_step(1, NULL); record_step(1, NULL);
    CHECK(!record_runs() && access(test_request, F_OK) < 0, "refusal cancels request and REC");
    setting = "H.264 full rate"; record_lease(1); record_step(0, NULL);
    CHECK(record_press(BY_RC, 0) == 0 && access(test_request, F_OK) < 0 && !record_requested(), "the radio held by another mod: Record is not analog's");
    record_lease(0);
    setting = "DJI 30 fps"; record_step(1, NULL);
    files_replace(test_request, "avc=2\n!", 7);
    writer = open(test_request, O_RDWR);
    CHECK(writer >= 0 && !flock(writer, LOCK_EX | LOCK_NB), "recording outlives its UI");
    record_start(H);
    R.get = mgr_get; R.state = mgr_state; R.start = mgr_start; R.stop = mgr_stop;
    record_step(1, NULL); record_press(BY_RC, 0);
    CHECK(fake_state == IDLE && access(test_request, F_OK) == 0, "restarted UI waits for its previous encoder");
    close(writer); record_step(1, NULL);
    rmdir(dir);
    fake_fields = 1;
    record_press(BY_RC, 0); record_step(1, NULL);
    CHECK(fake_state == RECORDING, "an unwritable request does not cancel DJI");
    record_step(0, NULL);
    g_conv_fd = -1;
    close(sv[0]); close(sv[1]);
    H = NULL;
}

/* A recorder of DJI's, as record.c uses it */
static struct { int state, start_slow, start_fails, set_fails, full, full_result, gives_back, full_at_start; uint32_t num, den; uint8_t manager[64]; void *instance; } D;
#define DJI48 3145728
#define DJI50 3276800
#define DJI60 3932160                   /* over 65536: DJI's own after an O4 stream of 60 or 120 */
int capture_full(int on)
{
    if (!on) D.gives_back++;
    if (D.full_result) return D.full_result;
    const int was = D.full;
    D.full = on;
    return was == on ? CAPTURE_OK : CAPTURE_CHANGED;
}
static void *rec_get(void) { return D.manager; }
static int rec_start(void *rm) { (void)rm; D.full_at_start = D.full; if (!D.start_fails && !D.start_slow) D.state = STARTING; return D.start_fails; }
static int rec_stop(void *rm) { (void)rm; D.state = STOPPING; return 0; }
static void (*g_meanwhile)(void);        /* another thread, right after the state was read */
static int old_rec_state(void *rm)
{
    (void)rm;
    const int s = D.state;
    void (*const f)(void) = g_meanwhile;
    g_meanwhile = NULL;
    if (f) f();
    return s;
}
static int rec_get_param(void *h, rec_param_t *p) { (void)h; p->fps_num = D.num; p->fps_den = D.den; return 0; }
static int rec_set_param(void *h, rec_param_t *p) { (void)h; if (!D.set_fails) { D.num = p->fps_num; D.den = p->fps_den; } return D.set_fails; }

static void stops_and_is_pressed(void) { D.state = 1 /* IDLE */; D.start_slow = 1; record_press(0, 0); }

static void is_stopped(void) { record_press(0, 0); }

static int logged, g_warned;
static void count_log(char level, const char *mod, const char *fmt, ...) { (void)mod; (void)fmt; logged++; g_warned += level == TG_WARN; }

static void convert_test(void) {
    CHECK(test_convert(0, 1, 0, 10000, 8000, 0) == C_START, "quiet for 2 s with work: start");
    CHECK(test_convert(0, 1, 0, 10000, 8001, 0) == C_NOTHING, "quiet for less than 2 s: wait");
    CHECK(test_convert(0, 1, 1, 10000, 0, 0) == C_NOTHING, "a recording, an armed aircraft or no card: no start");
    CHECK(test_convert(0, 0, 0, 10000, 0, 0) == C_NOTHING, "nothing to convert: no start");
    CHECK(test_convert(0, 1, 0, 10000, 0, 10001) == C_NOTHING && test_convert(0, 1, 0, 10001, 0, 10001) == C_START, "after a failure: its retry time");
    CHECK(test_convert(1, 1, 1, 10000, 0, 0) == C_STOP && test_convert(1, 1, 0, 10000, 0, 0) == C_NOTHING, "running: stopped when blocked");
    CHECK(test_convert_held(0) == C_START && test_convert_held(1) == C_NOTHING, "held: no start");

    /* runs that end abnormally, three in a row, hold the converter until the next take */
    H = &(const tg_host){ .cfg_get = get_fields, .log = no_log };
    CV.abnormal = 0;
    test_convert_gone(4, KILLED_NOT); test_convert_gone(-1, KILLED_SILENT);
    CHECK(CV.abnormal == 2 && CV.view.state == CV_FAILED, "two abnormal runs");
    test_convert_gone(3, KILLED_STOP);
    CHECK(CV.abnormal == 0 && CV.view.state == CV_WAIT, "a kill asked for by a stop counts as stopped");
    for (int i = 0; i < 3; i++) test_convert_gone(4, KILLED_NOT);
    CHECK(CV.abnormal == 3, "three in a row");
    CHECK(test_convert_silent(77, 1000, 1000 + TG_LIMIT_ANALOG_CONVERT_SILENT_S * 1000LL + 1), "silent too long: killed");
    CHECK(!test_convert_silent(77, 1000, 1000 + TG_LIMIT_ANALOG_CONVERT_SILENT_S * 1000LL), "not yet");
    CHECK(test_convert_paced(0) && test_convert_paced(1), "paced with analog off too, until the bench says otherwise");
    CV.abnormal = 0;
    CHECK(test_convert_full(0, 0) == 0 && test_convert_full(1ull << 30, (1ull << 30) + (1 << 20)) && !test_convert_full(1ull << 30, (1ull << 30) + (64 << 20)),
          "card full: held until its free space changes");
    CV.full_free = 0;
    CV.abnormal = 0; CV.pid = 0;
    CV.given_up = 2;
    test_convert_gone(0, KILLED_NOT);
    CHECK(CV.view.state == CV_FAILED && CV.view.failed == 2, "takes given up stay on Home after a clean run");
    CV.given_up = 0;
    /* the converter ended with our byte unread: the reset first, then its lines */
    int pair[2];
    CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0, "a pair");
    send(pair[0], "P", 1, 0);
    send(pair[1], "x 0\n", 4, 0);
    close(pair[1]);
    CV.code = 4; CV.maybe = 1;
    test_convert_read(pair[0]);
    const tg_host *was = H;
    H = &(const tg_host){ .cfg_get = get_fields, .log = no_log };
    fake_keep = NULL;
    CHECK(!test_keep_raw(), "keep_raw unreadable: the fields go after a verified MP4");
    fake_keep = "0";
    CHECK(!test_keep_raw(), "keep_raw off: the fields go");
    fake_keep = "1";
    CHECK(test_keep_raw(), "keep_raw on: the fields stay");
    fake_keep = NULL;
    H = NULL;
    CHECK(!test_keep_raw(), "no host: the fields go");
    H = was;
    CHECK(CV.code == 0 && !CV.maybe && g_conv_fd < 0, "its exit line is read after the reset");
    char home2[TG_HOME_STATUS_MAX];
    conv_view_t neutral = { .state = CV_WAIT, .percent = 5 };
    test_home_conv(home2, sizeof home2, "", &neutral);
    CHECK(strstr(home2, "detail=Waiting\n"), "nothing blocks: no reason given");

    CV.view = (conv_view_t){ 0 };
    test_convert_line("h 4242\n"); test_convert_line("p TAKE-0003 3 0 1000\n");
    CHECK(CV.pid == 4242 && CV.view.state == CV_RUN && CV.view.take == 1 && CV.view.takes == 3, "progress: the first of three");
    test_convert_line("p TAKE-0004 2 420 1000\n");
    char home[TG_HOME_STATUS_MAX];
    test_home_conv(home, sizeof home, "", &CV.view);
    CHECK(strstr(home, "detail=Converting 2 of 3  \xc2\xb7  42%\nshort=Conv 42%\ntag=42%\n"), "Home while converting");
    CHECK(strstr(home, "pill=film blue 42\n"), "the film pill while converting");
    test_convert_line("p TAKE-0004 2 410 1000\n");
    CHECK(CV.view.percent == 42, "the percent never goes back");
    test_home_conv(home, sizeof home, "state=viewing\nvideo=1\nrecording_s=4\n", &CV.view);
    CHECK(strstr(home, "detail=Recording 4 s\n") && !strstr(home, "tag="), "a recording's line wins");
    conv_view_t v = { .state = CV_WAIT, .percent = 42, .why = "recording" };
    test_home_conv(home, sizeof home, "", &v);
    CHECK(strstr(home, "detail=Waiting: recording\n") && strstr(home, "tag=42%\n") && strstr(home, "pill=film amber 42\n"), "waiting");
    v = (conv_view_t){ .state = CV_FAILED, .failed = 1 };
    test_home_conv(home, sizeof home, "", &v);
    CHECK(strstr(home, "detail=1 take not converted, raw kept\n") && strstr(home, "pill=film red -\n"), "a failed take");
    v = (conv_view_t){ .state = CV_FULL };
    test_home_conv(home, sizeof home, "", &v);
    CHECK(strstr(home, "detail=Card full: raw kept\n"), "card full");

    /* Progress alone rewrites Home's file at most every 2 s; a change of state at once */
    char dir[] = "/tmp/tg-home-XXXXXX", text[TG_HOME_STATUS_MAX];
    CHECK(mkdtemp(dir) != NULL, "a directory");
    snprintf(g_home, sizeof g_home, "%s/status", dir);
    snprintf(g_lock, sizeof g_lock, "%s/none.lock", dir);
    snprintf(g_conf, sizeof g_conf, "%s/none.conf", dir);
    snprintf(g_status, sizeof g_status, "%s/none.status", dir);
    CV.view = (conv_view_t){ .state = CV_RUN, .take = 1, .takes = 1, .percent = 10 };
    home_step();
    CHECK(read_file(g_home, text, sizeof text) > 0 && strstr(text, "tag=10%"), "first write");
    CV.view.percent = 11;
    home_step();
    CHECK(read_file(g_home, text, sizeof text) > 0 && strstr(text, "tag=10%"), "progress alone within 2 s: no write");
    CV.view.state = CV_WAIT;
    home_step();
    CHECK(read_file(g_home, text, sizeof text) > 0 && strstr(text, "Waiting"), "a change of state: at once");
    CV.view.percent = 12;
    usleep(2100000);
    home_step();
    CHECK(read_file(g_home, text, sizeof text) > 0 && strstr(text, "tag=12%"), "progress after 2 s: written");
    unlink(g_home); rmdir(dir);
    g_home[0] = 0;
    CV.view = (conv_view_t){ 0 };
}

static void handoff_test(void)
{
    H = &(const tg_host){ .cfg_get = get_fields, .log = no_log };
    snprintf(g_dir, sizeof g_dir, ".");
    snprintf(g_cmd, sizeof g_cmd, "./analog.cmd");
    snprintf(g_conf, sizeof g_conf, "./analog.conf");
    snprintf(g_lock, sizeof g_lock, "./service.lock");
    snprintf(g_menu, sizeof g_menu, "./menu.cmd");
    snprintf(g_leave, sizeof g_leave, "./analog-leave");
    snprintf(g_enter, sizeof g_enter, "./analog-enter");
    snprintf(g_launch, sizeof g_launch, "./launch-");
    g_data = analog_data(g_dir);
    tg_rc_state s;
    CHECK(!tg_rc_provision(g_data) && !tg_rc_read(g_data, &s) && !tg_rc_update(g_data, &s, TG_RC_START, TG_RC_NONE, 1), "live session");
    const char conf[] = "mode=0\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n";
    CHECK(!files_replace(g_conf, conf, sizeof conf - 1) && !files_replace(g_menu, "analog\n", 7) && !files_replace(g_enter, "1", 1), "aircraft press");
    CHECK(!entry_step(s.revision) && files_missing(g_cmd), "direct tune delegates before queuing");
    char paths[TG_REQUEST_MAX][TG_REQUEST_PATH], line[128];
    CHECK(tg_request_list(g_launch, paths, TG_REQUEST_MAX) == 1 && tg_request_take(paths[0], line, sizeof line) > 0 &&
          !strncmp(line, "analog --remember ", 18), "direct tune uses guarded launcher");
    CHECK(!tg_rc_update(g_data, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0) && !tg_rc_update(g_data, &s, TG_RC_ACCEPT, TG_RC_ANALOG, s.ticket), "selected");
    int ui = analog_ui_lock(g_dir);
    CHECK(ui >= 0, "popup lock");
    char req[64];
    uint64_t now = 0;
    CHECK(!tg_rc_now(&now), "boot time");
    int n = snprintf(req, sizeof req, "?%" PRIu64 " %" PRIu64 "\n", s.grant, now);
    CHECK(write(ui, req, n) == n && !analog_ui_reply(ui, s.grant, now, 1) &&
          !analog_ui_reply(ui, s.grant + 1, now + 1, 1) && analog_ui_reply(ui, s.grant, now + 1, 1),
          "only post-selection aircraft status and original grant admit UI");
    R.get = fake_get; R.state = get_state; R.instance = NULL;
    F_SET(F.pending, 0); F_SET(M.restore, 0);
    atomic_store(&generation, 0); atomic_store(&own, 0);
    CV.pid = 0; CV.view.state = CV_NONE; g_conv_fd = -1;
    fake_state = RECORDING;
    CHECK(!tg_rc_update(g_data, &s, TG_RC_REQUEST, TG_RC_FOXHUNT, 0), "peer requests recording");
    coordinate();
    CHECK(!tg_rc_read(g_data, &s) && !s.ticket && s.front == TG_RC_ANALOG && fake_state == RECORDING, "refused without stopping a recording");
    char guard[96], expected[96];
    snprintf(expected, sizeof expected, "%" PRIu64 " %" PRIu64 " 0\n", s.grant, g_guard.sampled);
    CHECK(read_file("radio.guard", guard, sizeof guard) > 0 && !strcmp(guard, expected), "manager sees recording veto");
    fake_state = IDLE;
    fake_flying = 1;
    coordinate();
    snprintf(expected, sizeof expected, "%" PRIu64 " 0 0\n", s.grant);
    CHECK(read_file("radio.guard", guard, sizeof guard) > 0 && !strcmp(guard, expected), "unsafe sample revokes manager permission");
    fake_flying = 0;
    CHECK(!tg_rc_update(g_data, &s, TG_RC_REQUEST, TG_RC_FOXHUNT, 0), "peer tries again");
    CHECK(!cmd_append(g_cmd, "search all"), "old search");
    coordinate();
    CHECK(!tg_rc_read(g_data, &s) && s.front && g_block_convert, "wait for popup and pause conversion");
    snprintf(expected, sizeof expected, "%" PRIu64 " %" PRIu64 " 1\n", s.grant, g_guard.sampled);
    CHECK(read_file("radio.guard", guard, sizeof guard) > 0 && !strcmp(guard, expected), "manager gets original sample during release");
    close(ui);
    closed = 0;
    coordinate();
    CHECK(!tg_rc_read(g_data, &s) && s.front, "stock overlay still visible");
    closed = 1;
    CV.pid = 42;
    coordinate();
    CHECK(!tg_rc_read(g_data, &s) && s.front, "converter still running");
    CV.pid = 0;
    coordinate();
    CHECK(!tg_rc_read(g_data, &s) && !s.front && files_missing(g_cmd) && s.ticket, "closed popup and idle radio: yield without replay");
    CHECK(!tg_rc_update(g_data, &s, TG_RC_ACCEPT, TG_RC_FOXHUNT, s.ticket), "peer gets foreground");
    coordinate();
    CHECK(g_block_convert, "conversion stays paused for peer");
    CHECK(files_missing("radio.guard"), "no Analog permission while peer owns foreground");
    CHECK(!files_replace(g_leave, "1", 1), "stock aircraft requested");
    coordinate();
    CHECK(!tg_rc_read(g_data, &s) && s.target == TG_RC_ANALOG && s.front == TG_RC_FOXHUNT, "digital requests release, never steals");
    CHECK(!tg_rc_update(g_data, &s, TG_RC_YIELD, TG_RC_FOXHUNT, s.grant), "peer closed");
    coordinate(); coordinate(); coordinate();
    CHECK(!tg_rc_read(g_data, &s) && !s.target && !s.front && !g_block_convert && files_missing(g_leave), "digital cancels instead of accepting");
    CHECK(!tg_rc_update(g_data, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0) && !tg_rc_update(g_data, &s, TG_RC_ACCEPT, TG_RC_ANALOG, s.ticket), "select again");
    int running = open(g_lock, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    int lease = tg_rc_update(g_data, &s, TG_RC_TAKE, TG_RC_ANALOG, 1);
    CHECK(running >= 0 && !flock(running, LOCK_EX | LOCK_NB) && lease >= 0, "service holds lease during manager call");
    coordinate();
    uint64_t before = g_guard.sampled;
    snprintf(expected, sizeof expected, "%" PRIu64 " %" PRIu64 " 1\n", s.grant, before);
    CHECK(read_file("radio.guard", guard, sizeof guard) > 0 && !strcmp(guard, expected), "guard during load");
    snprintf(g_status, sizeof g_status, "./analog.status");
    const char dark[] = "state=viewing\nvideo=0\nchannel=R2\nfreq_mhz=5695\nhunt_bw=20\n";
    CHECK(!files_replace(g_status, dark, sizeof dark - 1), "no video");
    fixed_sample = before - TG_LIMIT_ANALOG_GUARD_MS - 1;
    coordinate();
    CHECK(atomic_load(&frozen) && g_block_convert, "late sample blocks new recordings and conversion");
    CHECK(!g_guard.leaving && !analog_fresh(g_guard.sampled), "late sample pauses instead of latching a permanent departure");
    fixed_sample = 0;
    coordinate();
    CHECK(!g_guard.leaving && analog_fresh(g_guard.sampled), "fresh sample on the same grant");
    int picture = analog_ui_open(g_dir);
    CHECK(picture >= 0 && !flock(picture, LOCK_SH | LOCK_NB), "Fox Hunt overlay holds shared lock");
    coordinate(); stock_ui_step();
    CHECK(!stock_message[0], "no stock message under the minimap");
    close(picture);
    coordinate(); stock_ui_step();
    CHECK(strstr(stock_message, "No video signal on R2"), "stock message returns after Back");
    unlink(g_status);
    close(lease);
    lease = tg_rc_update(g_data, &s, TG_RC_RECOVER, TG_RC_ANALOG, s.lease);
    CHECK(lease >= 0 && !tg_rc_update(g_data, &s, TG_RC_DRAIN, TG_RC_NONE, 0), "drain during recovery");
    usleep(2000);
    coordinate();
    snprintf(expected, sizeof expected, "%" PRIu64 " %" PRIu64 " 1\n", s.grant, g_guard.sampled);
    CHECK(g_guard.sampled > before && read_file("radio.guard", guard, sizeof guard) > 0 && !strcmp(guard, expected), "guard renewed during recovery and drain");
    fixed_sample = before - TG_LIMIT_ANALOG_GUARD_MS - 1;
    coordinate();
    snprintf(expected, sizeof expected, "%" PRIu64 " %" PRIu64 " 0\n", s.grant, fixed_sample);
    CHECK(read_file("radio.guard", guard, sizeof guard) > 0 && !strcmp(guard, expected), "publication never refreshes stale aircraft data");
    fixed_sample = 0;
    close(lease);
    close(running);
    close(g_data);
}

int main(void)
{
    entry_run_paths(&(tg_host){ .path = fake_run_path }, "/data/test");
    CHECK(!strcmp(g_out, "/run/test/service.log"), "service output belongs to the session");
    char clock[16];
    record_clock(clock, sizeof clock, 0); CHECK(!strcmp(clock, "00:00"), "clock at the start");
    record_clock(clock, sizeof clock, 754); CHECK(!strcmp(clock, "12:34"), "minutes and seconds");
    record_clock(clock, sizeof clock, 3600 + 62); CHECK(!strcmp(clock, "1:01:02"), "hours from the first hour");
    /* ---- freshness: analog-enter qualifies the command ---- */
    CHECK(test_decide("", 0, 0) == E_LIST, "fresh, nothing remembered: open matrix");
    CHECK(test_decide("", 0, ENTER_FRESH_MS) == E_LIST, "exactly 5 s is still fresh");
    CHECK(test_decide("", 0, ENTER_FRESH_MS + 1) == E_NOTHING, "stale: ignored");
    CHECK(test_decide("", 0, -1) == E_NOTHING, "missing: ignored");

    /* ---- armed always refuses ---- */
    CHECK(test_decide("locked=1\nband=R\n", 1, 0) == E_NOTHING, "armed refuses");
    CHECK(test_decide("", 1, 0) == E_NOTHING, "armed refuses even on air");

    /* ---- the entry table (the status carries no mode; the conf is it) ---- */
    CHECK(test_decide("locked=1\nband=R\nchannel=4\nfreq_mhz=5806\n", 0, 0) == E_TUNE,
          "remembered, digital: tune at once");
    CHECK(test_decide("mode=1\nband=R\nchannel=4\nfreq_mhz=5806\n", 0, 0) == E_LIST,
          "conf says analog: the list, no retune");
    CHECK(test_decide("mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n", 0, 0) == E_LIST,
          "analog with a picture: still the list, no retune");
    CHECK(test_decide("", 0, 0) == E_LIST,
          "a link without any conf opens the channel matrix");
    CHECK(test_decide("locked=0\nmode=0\n", 0, 0) == E_LIST,
          "nothing remembered: open matrix directly without forced search");

    /* ---- starting the radio's service ---- */
#define ON "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n"
#define TUNE "set-mode analog band R ch 5 freq 5806\n"
    CHECK(test_service("", 0, 0, ON) == S_NOTHING, "nothing asked, radio stock: no service");
    CHECK(test_service(TUNE, 0, 0, "") == S_START, "a command starts it");
    CHECK(test_service("search all\n", 0, 0, "") == S_START, "a search starts it");
    CHECK(test_service(TUNE "set-mode digital\n", 0, 0, ON) == S_DROP, "digital while digital: nothing to start");
    CHECK(test_service("set-mode digital\n" TUNE, 0, 0, ON) == S_START, "the last command counts");
    CHECK(test_service("set-mode digital\n", 1, 0, "") == S_START, "digital, but the radio is still ours");
    CHECK(test_service("", 1, 0, ON) == S_START, "killed while analog: recovery only");
    CHECK(test_service("", 1, 0, "mode=0\nlocked=1\n") == S_START, "killed on the way out: put the radio back");
    CHECK(test_service("", 1, 1, "mode=0\n") == S_NOTHING && test_service(TUNE, 1, 1, ON) == S_DROP, "not while an O4 aircraft flies with it");

    CHECK(test_wants_screen(TUNE, 0, "") && test_wants_screen("search all\n", 0, "") && !test_wants_screen("", 1, ON),
          "only the picture and search need the screen");
    CHECK(!test_wants_screen("set-mode digital\n", 1, "") && !test_wants_screen("", 1, "mode=0\nlocked=1\n"),
          "putting the radio back needs no screen");
    CHECK(test_service("hold freq 5695 bw 10 holder foxhunt\n", 0, 0, "mode=0\n") == S_START && !test_wants_screen("hold freq 5695 bw 10 holder foxhunt\n", 0, "mode=0\n"),
          "a hold starts the service and needs no screen: the mod holding it has the screen");

    CHECK(test_works("state=viewing\nlink=0\n") && test_works("state=searched\n") && test_works("state=live\nlink=0\n"),
          "a picture, search, or live sweep: earlier starts don't count");
    CHECK(test_works("state=holding\nlink=0\nfreq_mhz=5695\n"), "a hold works too: a holder's starts don't use up the service's");
    CHECK(!test_works("state=starting\n") && !test_works("state=searching\n") && !test_works("state=digital\n") && !test_works(""),
          "anything else does not prove that it works");
    CHECK(test_clean_exit_ack("state=digital\nlink=0\n", 1) && !test_clean_exit_ack("state=digital\nlink=0\n", 0),
          "a fresh digital shutdown resets the start budget, an unchanged pre-start file does not");
    CHECK(!test_clean_exit_ack("state=failed\nlink=0\n", 1) && !test_clean_exit_ack("state=starting\nlink=0\n", 1),
          "failed or interrupted starts do not reset the start budget");

    /* ---- is an O4 aircraft flying ---- */
    int64_t until = 0;
    CHECK(!stock_ui_is_flying(0, 0, 1000, &until) && !stock_ui_is_flying(0, 1, 1000, &until), "no aircraft, whatever its last motors: free");
    CHECK(!stock_ui_is_flying(1, 0, 2000, &until) && stock_ui_is_flying(1, 1, 3000, &until), "connected: the motors decide");
    CHECK(stock_ui_is_flying(0, 1, 4000, &until) && stock_ui_is_flying(0, 0, 12999, &until), "a gap in the link changes nothing");
    CHECK(!stock_ui_is_flying(0, 1, 13000, &until), "a lost aircraft does not block for good");
    CHECK(stock_ui_is_flying(1, 1, 20000, &until) && !stock_ui_is_flying(1, 0, 20250, &until), "disarmed: free at once");

    /* ---- the conf: all or nothing ---- */
    char dir[] = "/tmp/tg-entry-XXXXXX", path[64], text[9000];
    CHECK(mkdtemp(dir) != NULL, "a directory");
    snprintf(path, sizeof path, "%s/analog.conf", dir);
    FILE *f = fopen(path, "w");
    fputs("mode=0\ntheme=Ember\n", f); fclose(f);
    CHECK(test_set_mode(path, "1") == 0, "mode set");
    f = fopen(path, "r"); text[fread(text, 1, sizeof text - 1, f)] = 0; fclose(f);
    CHECK(!strcmp(text, "mode=1\ntheme=Ember\n"), "and the rest kept");
    f = fopen(path, "w"); fputs("mode=0\n", f); for (int i = 0; i < 9000; i++) fputc('x', f); fclose(f);
    CHECK(test_set_mode(path, "1") != 0, "more than fits: refused");
    f = fopen(path, "r"); const size_t kept = fread(text, 1, sizeof text - 1, f); fclose(f);
    CHECK(kept == sizeof text - 1 && !memcmp(text, "mode=0\nxxx", 10), "and the file left alone");
    unlink(path);
    snprintf(path, sizeof path, "%s/files.lock", dir); unlink(path); rmdir(dir);

    /* ---- a video from the Album ---- */
    int held = 0;
    CHECK(playback_decide(SCENE_PLAY, 1, 0, &held) && !held && playback_decide(SCENE_PLAY, 2, 0, &held), "digital: as stock");
    CHECK(!playback_decide(SCENE_PLAY, 1, 1, &held) && held, "analog: the radio keeps its power, the picture pauses");
    CHECK(!playback_decide(SCENE_PLAY, 2, 1, &held) && !held, "and goes on after the video");
    playback_decide(SCENE_PLAY, 1, 1, &held);
    CHECK(!playback_decide(SCENE_PLAY, 2, 0, &held) && !held, "no end without a begin, even if analog ended meanwhile");
    playback_decide(SCENE_PLAY, 1, 0, &held);
    CHECK(playback_decide(SCENE_PLAY, 2, 1, &held), "an end the system waits for, even if analog began meanwhile");
    CHECK(playback_decide(SCENE_PLAY + 1, 1, 1, &held) && !held, "other scenes pass");

    /* ---- DJI's tap for the camera view ---- */
    _ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv(NULL);
    CHECK(!dropped("x"), "before the build check every tap passes");
    see_through_start(&(tg_host){ .log = count_log });
    logged = 0;
    _ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv(NULL);
    _ZN10VstManager29triggerNormalVstToggleRequestEv(NULL);
    CHECK(logged == 2, "analog: both taps are ignored, and said so");
    fake_analog = 0;
    CHECK(!dropped("x") && logged == 2, "digital: as stock");
    fake_analog = 1;

    /* ---- analog asked for while the camera view is on: the gate ---- */
    gate_t g = { 0 };
    int toggle, r;
    const int64_t t = 100000;
    CHECK(gate_step(&g, 0, 0, t, &toggle) == SEE_THROUGH_GO && !toggle, "the view off: analog goes at once");
    CHECK(gate_busy(&g, t + 1000) && !gate_busy(&g, t + HOLD_MS), "taps wait until the service runs");
    g = (gate_t){ 0 };
    CHECK(gate_step(&g, 1, 0, t, &toggle) == SEE_THROUGH_WAIT && toggle, "on: turned off");
    CHECK(gate_step(&g, 1, 0, t + 250, &toggle) == SEE_THROUGH_WAIT && !toggle, "once, not again while it switches");
    CHECK(gate_busy(&g, t + 250), "taps wait meanwhile");
    CHECK(gate_step(&g, 0, t + 400, t + 500, &toggle) == SEE_THROUGH_WAIT && !toggle, "off: DJI gets a moment for the planes");
    CHECK(gate_step(&g, 0, t + 400, t + 400 + SETTLE_MS, &toggle) == SEE_THROUGH_GO && !toggle, "then analog goes");
    g = (gate_t){ 0 };
    int64_t now = t;
    gate_step(&g, 1, 0, now, &toggle);
    for (now += 250; (r = gate_step(&g, 1, 0, now, &toggle)) == SEE_THROUGH_WAIT && !toggle; now += 250) {}
    CHECK(r == SEE_THROUGH_REFUSE && now >= t + OFF_WAIT_MS && now < t + OFF_WAIT_MS + 250, "a view that stays on refuses analog, in bounded time");
    CHECK(!gate_busy(&g, now), "and taps work again");
    CHECK(gate_step(&g, 1, 0, now + 250, &toggle) == SEE_THROUGH_WAIT && toggle, "the next request tries again");
    g = (gate_t){ 0 };
    gate_step(&g, 1, 0, t, &toggle);
    CHECK(gate_step(&g, 1, 0, t + OFF_WAIT_MS + 5000, &toggle) == SEE_THROUGH_WAIT && toggle,
          "a request that went away while waiting does not refuse the next one");

    /* ---- the same over DJI's calls ---- */
    int vst_mgr, vlv_mgr;
    g_toggle[0] = fake_vst_toggle; g_toggle[1] = fake_vlv_toggle;
    fake_analog = 0;
    PUSH_TYPE(&vst_mgr, 1);
    PUSH_STATE(&vst_mgr, 0, 0);
    CHECK(see_through_clear() == SEE_THROUGH_GO && !toggled[0] && !toggled[1], "as at boot: the view is off, analog goes");
    g_gate = (gate_t){ 0 };
    TAP_VLV(&vlv_mgr);
    CHECK(toggled[1] == 1, "digital: the tap passes");
    PUSH_STATE(&vst_mgr, 1, 0);
    CHECK(see_through_clear() == SEE_THROUGH_WAIT && toggled[1] == 2 && toggled_self == &vlv_mgr,
          "analog asked with the view on: the tap's toggle, on the tap's manager");
    logged = 0;
    TAP_VLV(&vlv_mgr);
    CHECK(toggled[1] == 2 && logged == 1, "a tap meanwhile is ignored");
    CHECK(see_through_clear() == SEE_THROUGH_WAIT && toggled[1] == 2, "toggled once");
    _ZN10VstManager22pushVirtualLvStateToEWE20LIVEVIEW_VST_STATE_t19VST_SWITCH_RESULT_E(&vst_mgr, 0, 0);
    CHECK(g_state == 1, "the virtual lv push only goes to the log: its numbers are not known");
    PUSH_STATE(&vst_mgr, 0, 0);
    CHECK(see_through_clear() == SEE_THROUGH_WAIT && toggled[1] == 2, "off: a moment for the planes, no toggle");
    g_gate = (gate_t){ 0 };
    PUSH_TYPE(&vst_mgr, 0);
    PUSH_STATE(&vst_mgr, 1, 0);
    CHECK(see_through_clear() == SEE_THROUGH_WAIT && toggled[0] == 1 && toggled_self == &vst_mgr, "the plain view: its own toggle");
    g_gate = (gate_t){ 0 };
    g_toggle[0] = NULL;
    CHECK(see_through_clear() == SEE_THROUGH_REFUSE && toggled[0] == 1, "no toggle: refused at once");
    PUSH_STATE(&vst_mgr, 0, 0);
    g_gate = (gate_t){ 0 };
    fake_analog = 1;

    /* ---- the record button ---- */
    CHECK(record_wanted(BY_QUICK_BAR, 0, 0) == 1 && record_wanted(BY_QUICK_BAR, 0, 1) == 0, "a press starts, the next one stops");
    CHECK(record_wanted(BY_RC, 0, 0) == 1, "the remote's button too");
    CHECK(record_wanted(BY_QUICK_BAR, 1, 0) == -1, "a long press (photo or video) does nothing");
    CHECK(record_wanted(BY_MOTOR_UP, 0, 0) == -1 && record_wanted(BY_MOTOR_OFF, 0, 1) == -1, "no aircraft's motors");

    /* ---- the recorder's source: write-back for analog, then DJI's own again ---- */
    {
        void *rm = fake_rec_get(), *ms = NULL;
        H = &(const tg_host){ .cfg_get = get_fields, .log = count_log };
        R.instance = &rm; R.state = fake_rec_state; R.get = fake_rec_get; R.start = fake_rec_start; R.stop = fake_rec_stop;
        M.get = fake_stream_get; M.set = fake_stream_set; source_start(&ms);
        record_step(1, NULL);
        CHECK(record_press(BY_QUICK_BAR, 0) && !rec_starts, "an early press cannot start on wireless");
        ms = &stream;
        record_step(0, NULL);
        CHECK(!stream.reads && !stream.writes, "no media service yet, then digital: leave it alone");
        fake_analog = 0;
        record_input_begin();
        CHECK(!record_press(BY_RC, 0), "a digital press goes to DJI");
        fake_analog = 1;
        record_step(1, NULL);
        CHECK(!stream.writes, "hold wireless while the digital press is in flight");
        rec_state = RECORDING;
        record_input_end();
        record_step(1, NULL);
        CHECK(!stream.writes, "leave an O4 recording alone");
        rec_state = IDLE;
        F_SET(F.pending, now_ns(CLOCK_MONOTONIC));
        record_step(1, NULL);
        CHECK(!stream.writes, "a pending start keeps its source");
        F_SET(F.pending, 0);
        record_step(1, NULL);
        CHECK(M.ready && stream.type == 1 && stream.writes == 1 && stream.reads >= 2, "select write-back and read it back");
        CHECK(record_press(BY_QUICK_BAR, 0) && rec_starts == 1, "a press reaches the recorder once the panel is ready");
        const int reads = stream.reads;
        record_step(1, NULL);
        CHECK(stream.reads == reads && stream.writes == 1, "no polling once set");
        fake_analog = 0;   /* stock_ui_set publishes digital before record_step */
        CHECK(record_press(BY_QUICK_BAR, 0) && record_press(BY_RC, 0) && rec_starts == 1, "no O4 start before restoration");
        CHECK(!record_press(BY_MOTOR_OFF, 0) && !record_press(BY_RC, 1), "motor off and long presses still reach DJI");
        /* Pause a press between accepting the panel and publishing its pending start. */
        pthread_mutex_lock(&g_rate);
        source_step(0, rm);
        CHECK(stream.type == 1 && stream.writes == 1, "do not switch under an admitted press");
        F_SET(F.pending, now_ns(CLOCK_MONOTONIC));
        pthread_mutex_unlock(&g_rate);
        record_step(0, NULL);
        CHECK(!M.ready && stream.type == 1 && stream.writes == 1, "wait for the admitted start to reach DJI");
        rec_state = RECORDING;
        CHECK(!record_press(BY_QUICK_BAR, 0) && !record_press(BY_RC, 0), "stops still reach DJI");
        CHECK(record_press(BY_MOTOR_UP, 0), "a motor start is never a stop");
        for (rec_state = STARTING; rec_state <= STOPPING; rec_state++) record_step(0, NULL);
        CHECK(!M.ready && stream.type == 1 && stream.writes == 1, "wait for the recording to finish before restoring");
        rec_state = IDLE;
        stream.reject = 1;
        record_step(0, NULL);
        CHECK(stream.type == 1 && stream.writes == 2, "restore failed");
        CHECK(record_press(BY_QUICK_BAR, 0) && record_press(BY_RC, 0), "O4 starts wait for a successful retry");
        stream.reject = 0;
        record_step(0, NULL);
        CHECK(stream.type == 0 && stream.writes == 3, "restore retried when idle");
        CHECK(!record_press(BY_QUICK_BAR, 0) && !record_press(BY_RC, 0), "confirmed wireless: DJI handles both controls");
        fake_analog = 1;

        stream.writes = 0;
        stream.type = 1;
        record_step(1, NULL);
        CHECK(M.ready, "already on write-back: ready to record");
        record_step(0, NULL);
        stream.type = 2;
        record_step(1, NULL); record_step(0, NULL);
        CHECK(!stream.writes, "leave pre-existing write-back and unknown sources alone");
        stream.type = 0;
        stream.reject = 1;
        record_step(1, NULL);
        CHECK(!M.ready && stream.type == 0 && stream.writes == 1, "the source did not change");
        stream.reject = 0; stream.unacknowledged = 1;
        record_step(1, NULL);
        CHECK(M.ready && stream.type == 1 && stream.writes == 2, "retry succeeds even when notification fails");
        record_step(0, NULL);
        CHECK(stream.type == 0 && stream.writes == 3, "restore after an unacknowledged change");
        F_SET(F.pending, now_ns(CLOCK_MONOTONIC) - (TG_RECORD_SETTLE_MS + 1) * 1000000LL);
        R.state = fake_stale_stop;
        rate_step(rm);
        CHECK(F_GET(F.pending), "a stale STOPPING sample cannot clear a newer start");
        R.state = fake_rec_state;
        F_SET(F.pending, now_ns(CLOCK_MONOTONIC) - (TG_RECORD_SETTLE_MS + 1) * 1000000LL);
        rate_step(rm);
        CHECK(!F_GET(F.pending), "an unchanged pending start still times out");
        R.instance = NULL; rec_fail = 0;
        source_start(&ms);
        CHECK(!M.instance, "no recorder instance symbol: leave the source to DJI");
        for (int i = 0; i < 2; i++) {
            fake_analog = 1;
            record_step(1, NULL);
            CHECK(record_press(BY_RC, 0) && rec_state == RECORDING, "getInstance alone still permits a start");
            CHECK(record_press(BY_RC, 0) && rec_state == IDLE, "getInstance alone still permits a stop");
            fake_analog = 0;
            record_step(0, NULL);
        }
        CHECK(stream.writes == 3 && !F_GET(F.pending), "neither session changed the source or left a pending start");
        fake_analog = 1;
        R.get = NULL; R.start = NULL; R.stop = NULL; R.state = NULL;
        M.instance = NULL; M.get = NULL; M.set = NULL; H = NULL;
    }

    press_test();
    convert_test();

    /* ---- a recording's frame period: whole fields, from the frames and the time between the presses ---- */
    const double ntsc = 1001 / 60000.0;
    CHECK(fabs(record_period(466.727, 13982, ntsc) - 2 * ntsc) < 1e-12, "7 min 47 s: every second field (measured)");
    CHECK(fabs(record_period(7.584, 217, ntsc) - 2 * ntsc) < 1e-12, "8 s, the start's delay in it: still two");
    CHECK(fabs(record_period(20.4, 1020, 1 / 50.0) - 1 / 50.0) < 1e-12, "PAL, every field");
    CHECK(fabs(record_period(60.3, 3597, ntsc) - ntsc) < 1e-12, "a minute of every field");
    CHECK(fabs(record_period(60.3, 3560, ntsc) - ntsc) < 1e-12 && record_period(60.3, 3500, ntsc) == 0, "some lost: still every field; many: left as it is");
    CHECK(record_period(4.5, 135, ntsc) == 0, "too short to tell");
    CHECK(record_period(100, 2400, ntsc) == 0, "2.5 fields a frame: no whole number");
    CHECK(record_period(100, 1000, ntsc) == 0, "6 fields a frame: not a rate of ours");
    CHECK(record_period(300, 8090, ntsc) == 0, "a tenth of the frames lost: left as DJI stamped them");
    CHECK(record_period(100, 3000, 0) == 0 && record_period(0, 3000, ntsc) == 0, "nothing known");

    /* ---- which files are this recording's: after the last one before it, or written since it began ---- */
    {
        char root[] = "/tmp/rec-XXXXXX", dir[128], f[192], paths[REC_FILES_MAX][560], names[REC_FILES_MAX][64];
        CHECK(mkdtemp(root) != NULL, "a DCIM");
        snprintf(dir, sizeof dir, "%s/100MEDIA", root); mkdir(dir, 0700);
        const time_t start = time(NULL);
        const char *files[] = { "DJI_0001.MOV", "DJI_0002.MOV", "DJI_0003.MOV", "notes.txt" };
        for (int i = 0; i < 4; i++) {
            snprintf(f, sizeof f, "%s/%s", dir, files[i]);
            FILE *o = fopen(f, "w"); if (o) fclose(o);
            struct timespec ts[2] = { { start - (i ? 0 : 60), 0 }, { start - (i ? 0 : 60), 0 } };   /* 0001: a minute old */
            utimensat(AT_FDCWD, f, ts, 0);
        }
        g_dcim = root; g_last[0] = 0;
        int n = ours(paths, names, start);
        CHECK(n == 2 && strstr(names[0] + strlen(names[0]) - 12, "DJI_000") && strcmp(names[0], names[1]), "the two written since, not the old one or other files");
        snprintf(g_last, sizeof g_last, "100MEDIA/DJI_0002.MOV");    /* 0002 retimed just now: its mtime is new again */
        n = ours(paths, names, start);
        CHECK(n == 1 && !strcmp(names[0], "100MEDIA/DJI_0003.MOV"), "a quick second recording: only its own file");
        /* goggles whose clock went back when they were switched on: the files of before are newer than the recording's */
        g_last[0] = 0; D.state = IDLE; F_SET(F.pending, 0); F_SET(F.armed, 0);
        newest_step(D.manager, 1);
        CHECK(!strcmp(g_last, "100MEDIA/DJI_0003.MOV"), "the last file before a recording");
        snprintf(f, sizeof f, "%s/DJI_0004.MOV", dir);
        FILE *mine = fopen(f, "w"); if (mine) fclose(mine);
        const struct timespec back[2] = { { start - 1600, 0 }, { start - 1600, 0 } };
        utimensat(AT_FDCWD, f, back, 0);
        n = ours(paths, names, start - 1610);
        CHECK(n == 1 && !strcmp(names[0], "100MEDIA/DJI_0004.MOV"), "only the recording's own file, whatever the others' times");
        F_SET(F.armed, 1); newest_step(D.manager, 1);
        CHECK(!strcmp(g_last, "100MEDIA/DJI_0003.MOV"), "not looked for while its times are still to be put right");
        F_SET(F.armed, 0); F_SET(F.pending, 1); newest_step(D.manager, 1);
        CHECK(!strcmp(g_last, "100MEDIA/DJI_0003.MOV"), "nor while one starts");
        F_SET(F.pending, 0); newest_step(D.manager, 1);
        CHECK(!strcmp(g_last, "100MEDIA/DJI_0004.MOV"), "and at once when all is quiet");
        g_last[0] = 0;
        for (int i = 4; i <= 4 + REC_FILES_MAX; i++) {
            snprintf(f, sizeof f, "%s/DJI_%04d.MOV", dir, i);
            FILE *o = fopen(f, "w"); if (o) fclose(o);
        }
        CHECK(ours(paths, names, start) == -1, "more files than we take: none");
        for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
            snprintf(f, sizeof f, "%s/%s", dir, files[i]);
            CHECK(unlink(f) == 0, "remove fixture file");
        }
        for (int i = 4; i <= 4 + REC_FILES_MAX; i++) {
            snprintf(f, sizeof f, "%s/DJI_%04d.MOV", dir, i);
            CHECK(unlink(f) == 0, "remove extra recording");
        }
        CHECK(rmdir(dir) == 0 && rmdir(root) == 0, "remove fixture directories");
        g_dcim = TG_PATH_SD_DCIM_DIR; g_last[0] = 0;
    }

    /* ---- the recorder's frame rate: 59.94 while analog is on with NTSC, DJI's otherwise ---- */
    {
        const uint32_t dn = DJI50, dd = 65536, pn = TG_RECORD_PAL_FPS_NUM, pd = TG_RECORD_PAL_FPS_DEN, nn = TG_RECORD_NTSC_FPS_NUM, nd = TG_RECORD_NTSC_FPS_DEN;
        uint32_t n = 0, d = 0;
        const int N = RECORD_NTSC, P = RECORD_PAL;
        CHECK(record_rate(1, N, 1, 1, dn, dd, &n, &d) == 1 && n == nn && d == nd, "a start with NTSC: the grid of 59.94");
        CHECK(record_rate(1, N, 1, 1, nn, nd, &n, &d) == 0, "already so: no call");
        CHECK(record_rate(1, P, 1, 1, dn, dd, &n, &d) == 0, "a start with PAL: 50 fits");
        CHECK(record_rate(1, P, 1, 1, DJI60, dd, &n, &d) == 1 && n == pn && d == pd, "a start with PAL, DJI's at 60: 50");
        CHECK(record_rate(1, P, 1, 1, 50, 1, &n, &d) == 0, "50 in other words");
        CHECK(record_rate(0, 0, 1, 0, pn, pd, &n, &d) == 1 && n == DJI60 && record_rate(0, 0, 1, 1, pn, pd, &n, &d) == 0, "our 50 goes back too, not for a start pending");
        CHECK(record_rate(1, P, 1, 1, nn, nd, &n, &d) == 1 && n == pn && d == pd, "a start with PAL after NTSC: 50");
        CHECK(record_rate(1, 0, 1, 1, dn, dd, &n, &d) == 0 && record_rate(1, 0, 1, 1, nn, nd, &n, &d) == 0,
              "a start with the standard not known (picture paused): as it is");
        CHECK(record_rate(0, N, 1, 0, nn, nd, &n, &d) == 1 && n == DJI60 && d == dd,
              "idle with no start pending: DJI's back, analog on or not (also what a crash left)");
        CHECK(record_rate(0, N, 1, 0, dn, dd, &n, &d) == 0, "DJI's own 50 is not taken for ours");
        CHECK(record_rate(0, N, 1, 1, nn, nd, &n, &d) == 0, "a start pending: kept for it");
        CHECK(record_rate(0, 0, 0, 0, nn, nd, &n, &d) == 0, "not while starting, recording or stopping");
        CHECK(record_rate(1, N, 1, 1, 0, 0, &n, &d) == 0 && record_rate(0, 0, 1, 0, 0, 0, &n, &d) == 0, "a rate not read");
    }

    /* ---- a recording of ours takes every field: from before its start until the recorder is idle again ---- */
    {
        const tg_host host = { .log = count_log };
        const char *ntsc_on = "state=viewing\nstandard=NTSC\n", *pal_on = "state=viewing\nstandard=PAL\n";
        H = &host;
        R.get = rec_get; R.start = rec_start; R.stop = rec_stop; R.state = old_rec_state; R.instance = &D.instance;
        P.get = rec_get_param; P.set = rec_set_param;
        *(void **)(D.manager + RM_HANDLE) = D.manager;
        D.instance = D.manager; D.state = IDLE; D.num = DJI60; D.den = 65536;

        /* the first rounds come before record_start */
        H = NULL; D.full = 1; D.full_result = CAPTURE_UNKNOWN;
        record_step(0, NULL);
        CHECK(D.gives_back == 1 && !g_full, "code we do not know, and no log yet: left alone");
        H = &host; g_full = 1; D.full_result = 0; D.gives_back = 0;
        record_step(0, NULL);
        CHECK(!D.full && D.gives_back == 1, "left over from a session that ended while recording: given back, analog or not");
        record_step(1, ntsc_on); record_step(1, ntsc_on);
        CHECK(D.gives_back == 1, "and not asked again");

        CHECK(record_press(BY_QUICK_BAR, 0) == 1 && D.full_at_start && is_ntsc(D.num, D.den), "NTSC: every field and 59.94 before the start");
        record_step(1, ntsc_on);
        D.state = RECORDING; record_step(1, ntsc_on);
        CHECK(D.full, "kept while recording");
        record_press(BY_QUICK_BAR, 0); record_step(1, ntsc_on);
        CHECK(D.full, "kept while stopping");
        D.state = IDLE; record_step(1, ntsc_on);
        CHECK(!D.full && D.num == DJI60, "idle: both given back");

        D.start_slow = 1; record_press(BY_QUICK_BAR, 0);
        record_step(1, ntsc_on); record_step(1, ntsc_on);
        CHECK(D.state == IDLE && D.full && is_ntsc(D.num, D.den), "the recorder is still idle after the press: both kept");
        D.start_slow = 0; D.state = RECORDING; record_step(1, ntsc_on);
        D.state = IDLE; record_step(1, ntsc_on);
        CHECK(!D.full && D.num == DJI60, "and given back after");

        record_step(1, pal_on); record_press(BY_QUICK_BAR, 0);
        CHECK(D.full_at_start && D.num == TG_RECORD_PAL_FPS_NUM && D.den == TG_RECORD_PAL_FPS_DEN, "PAL: every field on a grid of 50, DJI's was 60");
        record_step(1, pal_on); D.state = RECORDING; record_step(1, pal_on);
        CHECK(D.full && D.num == TG_RECORD_PAL_FPS_NUM, "kept while recording");
        record_step(0, NULL);
        CHECK(D.state == STOPPING && !D.full, "analog ends: the recording stops, the capture is DJI's at once");
        D.state = IDLE; record_step(0, NULL);
        CHECK(D.num == DJI60, "and the rate, its 60 and not our 50");

        record_step(1, ntsc_on);
        D.num = DJI50; D.den = 65536;   /* another O4 stream meanwhile */
        record_press(BY_QUICK_BAR, 0); record_step(1, ntsc_on); D.state = IDLE; record_step(1, ntsc_on);
        CHECK(D.num == DJI50, "DJI's rate is read again at each start");

        record_step(1, ntsc_on); D.set_fails = 1; record_press(BY_QUICK_BAR, 0);
        CHECK(D.state == STARTING && !D.full_at_start, "the rate does not change: recorded, every second field");
        D.set_fails = 0; record_step(1, ntsc_on); D.state = IDLE; record_step(1, ntsc_on);

        record_step(1, "state=paused\n"); record_press(BY_QUICK_BAR, 0);
        CHECK(D.state == STARTING && !D.full_at_start, "the standard not known: every second field");
        record_step(1, ntsc_on); D.state = IDLE; record_step(1, ntsc_on);

        record_press(BY_QUICK_BAR, 0); record_step(1, ntsc_on); record_press(BY_QUICK_BAR, 0);
        g_meanwhile = stops_and_is_pressed; record_step(1, ntsc_on);    /* the worker saw STOPPING, then came a new start */
        CHECK(D.full && is_ntsc(D.num, D.den) && F_GET(F.pending), "a start while the worker looks at the stop before it keeps every field and its rate");
        D.start_slow = 0; D.state = RECORDING; record_step(1, ntsc_on); D.state = IDLE; record_step(1, ntsc_on);
        CHECK(!D.full && !F_GET(F.pending), "and gives them back after");

        F_SET(F.armed, 0); record_press(BY_QUICK_BAR, 0); D.state = RECORDING; record_step(1, ntsc_on);
        g_meanwhile = is_stopped; retime_step(D.manager);       /* the stop came while the worker looked */
        CHECK(F_GET(F.armed) && F_GET(F.t1), "a stop while the worker looks is no new recording");
        D.state = RECORDING; retime_step(D.manager);
        CHECK(F_GET(F.armed), "nor is a recorder that still says so after it");
        F_SET(F.t1, F_GET(F.t1) - 2000000000LL); retime_step(D.manager);
        CHECK(!F_GET(F.armed), "but one of DJI's own is, which began after it: its file is not ours to change");
        F_SET(F.t1, 0); F_SET(F.armed, 1); D.state = RECORDING; record_press(BY_QUICK_BAR, 0);
        D.state = IDLE; record_press(BY_QUICK_BAR, 0); D.state = RECORDING; retime_step(D.manager);
        CHECK(!F_GET(F.armed), "a new one before the files got their times: left as they are");
        D.state = IDLE; record_step(1, ntsc_on); record_step(1, ntsc_on);

        D.start_fails = -1; record_press(BY_QUICK_BAR, 0);
        CHECK(D.full, "a start that fails");
        record_step(1, ntsc_on);
        CHECK(!D.full, "is given back at once");
        D.start_fails = 0;

        D.full_result = CAPTURE_UNKNOWN; record_press(BY_QUICK_BAR, 0);
        CHECK(D.state == STARTING, "code we do not know: recorded all the same");
        record_step(1, ntsc_on); D.state = IDLE; D.gives_back = 0; record_step(1, ntsc_on); record_step(1, ntsc_on);
        CHECK(D.gives_back == 1, "and nothing to give back");

        D.full_result = CAPTURE_OK; record_press(BY_QUICK_BAR, 0); record_step(1, ntsc_on);
        D.state = IDLE; D.full_result = CAPTURE_LATER; record_step(1, ntsc_on);
        D.full_result = CAPTURE_OK;
        for (int i = 0; i <= RATE_PAUSE; i++) record_step(1, ntsc_on);
        CHECK(!D.full, "not possible at once: tried again");
        g_full = 1; g_full_pause = RATE_PAUSE; record_press(BY_QUICK_BAR, 0); record_step(1, ntsc_on); D.state = IDLE; record_step(1, ntsc_on);
        CHECK(!D.full, "a new start does not wait for an old try");

        /* ---- a session that ends while recording: the next one knows DJI's rate ---- */
        char note[] = "/tmp/tg-rate-XXXXXX";
        const int fd = mkstemp(note);
        CHECK(fd >= 0, "a file"); close(fd); unlink(note);
        g_note = note;
#define NEW_SESSION() do { memset(&P, 0, sizeof P); P.get = rec_get_param; P.set = rec_set_param; F_SET(F.pending, 0); D.state = IDLE; } while (0)
        NEW_SESSION(); D.num = DJI48; D.den = 65536; record_press(BY_QUICK_BAR, 0);
        CHECK(is_ntsc(D.num, D.den) && !access(note, F_OK), "DJI's rate is written down while ours is set");
        NEW_SESSION(); record_step(0, NULL);
        CHECK(D.num == DJI48 && access(note, F_OK), "the next session gives back DJI's 48, and the note goes");

        NEW_SESSION(); D.num = DJI60; record_step(1, pal_on); record_press(BY_QUICK_BAR, 0);
        NEW_SESSION(); record_step(0, NULL);
        CHECK(D.num == DJI60 && access(note, F_OK), "PAL too");

        NEW_SESSION(); D.num = DJI60; record_step(1, pal_on); record_press(BY_QUICK_BAR, 0); unlink(note);
        NEW_SESSION(); record_step(0, NULL);
        CHECK(D.num == DJI60 && D.den == 65536, "our 50 without a note: known as ours, 60");

        g_note = "/nonexistent/recorder.rate";
        NEW_SESSION(); D.num = DJI48; g_warned = 0; record_step(1, pal_on); record_press(BY_QUICK_BAR, 0);
        CHECK(D.full_at_start && g_warned, "the note cannot be written: said, and recorded all the same");
        record_step(1, pal_on); D.state = RECORDING; record_step(1, pal_on); D.state = IDLE; record_step(1, pal_on);
        CHECK(D.num == DJI48 && D.den == 65536, "this session still gives DJI's back");
        g_note = note;

        NEW_SESSION(); record_step(1, ntsc_on); record_press(BY_QUICK_BAR, 0);
        NEW_SESSION(); D.num = DJI48; D.den = 65536; record_step(0, NULL);
        CHECK(D.num == DJI48 && access(note, F_OK), "DJI set its own meanwhile: that one stays");

        NEW_SESSION(); D.num = DJI48; record_step(1, ntsc_on); record_press(BY_QUICK_BAR, 0);
        FILE *nf = fopen(note, "w"); fputs("3145728 65536 another-boot\n", nf); fclose(nf);
        NEW_SESSION(); record_step(0, NULL);
        CHECK(D.num == DJI60, "a note of another boot does not count: 60");

        NEW_SESSION(); D.num = DJI48; record_step(1, ntsc_on); record_press(BY_QUICK_BAR, 0);
        record_step(1, ntsc_on); D.state = RECORDING; record_step(1, ntsc_on);
        D.num = DJI50; D.den = 65536;   /* an O4 stream came before ours was over */
        D.state = IDLE; record_step(1, ntsc_on); record_step(1, ntsc_on);
        CHECK(D.num == DJI50 && access(note, F_OK), "DJI's 50 set during our recording is not overwritten");

        NEW_SESSION(); D.num = DJI60; record_step(1, pal_on); record_press(BY_QUICK_BAR, 0);
        record_step(1, pal_on); D.state = RECORDING; record_step(1, pal_on);
        D.num = DJI50; D.den = 65536;
        D.state = IDLE; record_step(1, pal_on); record_step(1, pal_on);
        CHECK(D.num == DJI50 && D.den == 65536 && access(note, F_OK), "nor with PAL, where ours is 50 too");
        unlink(note);
        memset(&R, 0, sizeof R); memset(&P, 0, sizeof P); F_SET(F.armed, 0);
    }

    /* ---- what the message box says ---- */
    char msg[STOCK_UI_MESSAGE];
    test_no_signal("state=viewing\nvideo=0\nchannel=R6\nfreq_mhz=5843\n", msg, sizeof msg);
    CHECK(!strcmp(msg, "No video signal on R6 (5843 MHz). Check the video transmitter or select another channel in More > tinkerglass > Mods > Analog FPV"), "no signal: says where");
    test_no_signal("state=viewing\nvideo=1\nchannel=R6\nfreq_mhz=5843\n", msg, sizeof msg);
    CHECK(!msg[0], "a picture: says nothing");
    test_no_signal("state=viewing\nvideo=1\nrecording_s=3\n", msg, sizeof msg);
    CHECK(!msg[0], "a take with a picture: says nothing");
    test_no_signal("state=paused\nvideo=0\n", msg, sizeof msg);
    CHECK(!msg[0], "the list is open: says nothing");
    test_no_signal("state=starting\n", msg, sizeof msg);
    CHECK(!msg[0], "starting: says nothing");

    /* ---- Home's status ---- */
    char home[TG_HOME_STATUS_MAX];
    const char *tuned = "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n";
    CHECK(test_home(home, sizeof home, "", "", 0, 0, 0, 0) > 0 &&
          !strcmp(home, "pid=7\nstart=9\ntone=grey\nvalue=Off\ndetail=No channel yet\nshort=Off\npill=picture grey -\npill=- grey -\n"), "off, nothing remembered");
    test_home(home, sizeof home, "mode=0\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n", "", 0, 0, 0, 0);
    CHECK(strstr(home, "tone=grey\nvalue=Off\ndetail=R5  \xc2\xb7  5806 MHz\n"), "off: the remembered channel");
    test_home(home, sizeof home, tuned, "", 0, 0, 1, 0);
    CHECK(strstr(home, "detail=O4 armed\n"), "off while an O4 aircraft is armed");
    test_home(home, sizeof home, tuned, "", 0, 1, 0, 0);
    CHECK(strstr(home, "tone=amber\nvalue=Starting\xe2\x80\xa6\n"), "analog was on last: starting until the service runs");
    test_home(home, sizeof home, tuned, "state=starting\nlink=0\n", 1, 0, 0, 0);
    CHECK(strstr(home, "tone=amber\nvalue=Starting\xe2\x80\xa6\n") && strstr(home, "pill=picture amber -\n"), "the service starts the radio");
    test_home(home, sizeof home, "scan_bands=1\n", "state=searching\nlink=0\n", 1, 0, 0, 0);
    CHECK(strstr(home, "value=Searching\ndetail=Common bands\n"), "a search");
    test_home(home, sizeof home, "", "state=searched\nlink=0\n", 1, 0, 0, 0);
    CHECK(strstr(home, "tone=blue\nvalue=Pick a channel\n"), "searched: waits for a pick");
    test_home(home, sizeof home, tuned, "state=paused\nlink=0\n", 1, 0, 0, 0);
    CHECK(strstr(home, "tone=blue\nvalue=R5  \xc2\xb7  5806 MHz\ndetail=Paused\n"), "the list is open");
    test_home(home, sizeof home, tuned, "state=viewing\nlink=1\nvideo=1\nsignal_db=-62\nchannel=B3\nfreq_mhz=5771\nstandard=NTSC\n", 1, 0, 0, 0);
    CHECK(strstr(home, "tone=green\nvalue=B3  \xc2\xb7  5771 MHz\ndetail=NTSC  \xc2\xb7  -62 dB\nshort=B3\npill=picture green -\n"), "a picture: what is tuned, not what is remembered");
    test_home(home, sizeof home, tuned, "state=viewing\nlink=0\nvideo=0\nchannel=R5\nfreq_mhz=5806\n", 1, 0, 0, 0);
    CHECK(strstr(home, "tone=amber\nvalue=R5  \xc2\xb7  5806 MHz\ndetail=No video\n"), "no video");
    test_home(home, sizeof home, tuned, "state=viewing\nvideo=0\nrecording_s=12\n", 1, 0, 0, 0);
    CHECK(strstr(home, "detail=Recording 12 s  \xc2\xb7  No video\n"), "recording duration without hiding signal loss");
    test_home(home, sizeof home, tuned, "state=viewing\nvideo=1\nrecording_s=4\n", 1, 0, 0, 0);
    CHECK(strstr(home, "detail=Recording 4 s\n"), "Home counts a take");
    test_home(home, sizeof home, tuned, "state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\nbw_mhz=20\ngain=-6\nsignal_db=-62\nant=2\n", 1, 0, 0, 0);
    CHECK(strstr(home, "tone=blue\nvalue=Held\ndetail=foxhunt  \xc2\xb7  5695  \xc2\xb7  20\nshort=Held\npill=picture blue -\n"),
          "held by another mod: who, its channel and width, not the remembered one");
    test_home(home, sizeof home, tuned, "state=digital\nlink=0\n", 1, 0, 0, 0);
    CHECK(strstr(home, "value=Stopping\xe2\x80\xa6\n"), "the service on its way out");
    test_home(home, sizeof home, tuned, "", 0, 0, 0, 1);
    CHECK(strstr(home, "tone=red\nvalue=Failed\ndetail=Check radio recovery\n"), "do not claim a verified return");
    test_home_idle(home, sizeof home, tuned, 1);
    CHECK(strstr(home, "tone=blue\nvalue=Idle\ndetail=No signal  \xc2\xb7  R5  \xc2\xb7  5806 MHz\nshort=Idle\n"), "idle on Home");
    test_home_idle(home, sizeof home, "", 1);
    CHECK(strstr(home, "tone=blue\nvalue=Idle\ndetail=No signal\n"), "idle without a remembered channel");

    /* ---- no-signal idle: config, entry, marker, wake ---- */
    H = &(const tg_host){ .cfg_get = get_fields, .log = no_log };
    fake_idle_timeout = NULL; CHECK(idle_timeout_s() == 60, "idle_timeout_s defaults to 60");
    fake_idle_timeout = "0"; CHECK(idle_timeout_s() == 0, "idle_timeout_s=0 disables");
    fake_idle_timeout = "15"; CHECK(idle_timeout_s() == 15, "idle_timeout_s=15");
    fake_idle_timeout = "9999"; CHECK(idle_timeout_s() == 60, "out of range: default");
    fake_idle_timeout = "junk"; CHECK(idle_timeout_s() == 60, "not a number: default");
    fake_idle_timeout = NULL;
    CHECK(decide_ex(tuned, 0, 0, 1) == E_TUNE, "idle: ANALOG tunes the remembered channel");
    CHECK(decide_ex("locked=1\nband=R\nchannel=4\nfreq_mhz=0\n", 0, 0, 1) == E_LIST, "idle with none remembered: open matrix");
    CHECK(decide_ex(tuned, 1, 0, 1) == E_NOTHING && decide_ex(tuned, 0, ENTER_FRESH_MS + 1, 1) == E_NOTHING,
          "idle follows the armed and freshness gates");
    {
        char dir[] = "/tmp/tg-idle-XXXXXX";
        CHECK(mkdtemp(dir) != NULL, "an idle temp dir");
        snprintf(g_cmd, sizeof g_cmd, "%s/analog.cmd", dir);
        snprintf(g_conf, sizeof g_conf, "%s/analog.conf", dir);
        snprintf(g_idle_path, sizeof g_idle_path, "%s/analog.idle", dir);
        snprintf(g_leave, sizeof g_leave, "%s/analog-leave", dir);
        snprintf(g_launch, sizeof g_launch, "%s/launch", dir);
        snprintf(g_flying, sizeof g_flying, "%s/flying", dir);
        snprintf(g_enter, sizeof g_enter, "%s/analog-enter", dir);
        snprintf(g_status, sizeof g_status, "%s/analog.status", dir);
        snprintf(g_lock, sizeof g_lock, "%s/service.lock", dir);
        snprintf(g_hold, sizeof g_hold, "%s/hold.lock", dir);
        FILE *f = fopen(g_conf, "w"); fputs(tuned, f); fclose(f);
        char msg[STOCK_UI_MESSAGE], cmdtext[256];
        idle_message(g_conf, msg, sizeof msg);
        CHECK(!strcmp(msg, "No video signal on R5 (5806 MHz). Select Analog again to wake"), "idle requires explicit selection");
        g_idle = g_idle_stopping = g_coming = 0; fake_flying = 0;
        CHECK(idle_enter(60) == 1 && access(g_idle_path, F_OK) == 0 && g_idle && g_idle_stopping, "idle enter: marker and stop command");
        CHECK(read_file(g_cmd, cmdtext, sizeof cmdtext) > 0 && !strcmp(cmdtext, "set-mode digital\n"), "idle enter returns the radio through the service");
        unlink(g_cmd);                       /* the service took it and put the radio back */
        idle_step(); idle_step();
        CHECK(files_missing(g_cmd) && g_idle, "idle does not reacquire");
        f = fopen(g_leave, "w"); fputs("1\n", f); fclose(f);
        leave_step();
        CHECK(!g_idle && access(g_idle_path, F_OK) != 0, "choosing an aircraft ends idle");
        CHECK(read_file(g_conf, cmdtext, sizeof cmdtext) > 0 && strstr(cmdtext, "mode=0\n") && strstr(cmdtext, "band=R"), "and the conf says O4, other keys kept");
        CHECK(files_missing(g_cmd), "no stale commands after leaving");
        /* Record presses do nothing while idle */
        record_suspend(1);
        CHECK(record_press(BY_QUICK_BAR, 0) == 1, "idle swallows the Record button");
        record_suspend(0);
        unlink(g_cmd); unlink(g_conf); unlink(g_leave); unlink(g_idle_path);
        rmdir(dir);
    }
    fake_analog = 1;

    handoff_test();
    if (fails) { printf("%d FAILURE(S)\n", fails); return 1; }
    printf("entry_test: OK (freshness + armed + the entry table + tune)\n");
    return 0;
}
