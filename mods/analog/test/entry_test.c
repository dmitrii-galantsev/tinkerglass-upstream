/*
 * Host test for the analog entry logic (entry.c, no device): the decision
 * table over text buffers, exactly as the worker reads the files.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>

#define TG_ANALOG_TEST 1
#include "../entry.c"
#undef TG_PATH_ANALOG_RECORD
static char test_request[128];
#define TG_PATH_ANALOG_RECORD test_request
#include "../record.c"
#include "../playback.c"
#include "../see_through.c"
static int fake_analog = 1;
int stock_ui_analog(void) { return fake_analog; }
int stock_ui_flying(void) { return 0; }
void stock_ui_set(int analog, int connecting, const char *message) { (void)analog; (void)connecting; (void)message; }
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
static int fake_start(void *p) { if (held_first < 0) held_first = held(); if (!fake_result) *(int *)p = RECORDING; return fake_result; }
static int fake_stop(void *p) { if (!fake_result) *(int *)p = IDLE; return fake_result; }
static const char *fake_keep;
static int get_fields(const char *mod, const char *key, char *buf, int n) {
    if (!mod && !strcmp(key, "recording")) return snprintf(buf, n, "%s", setting);
    if (!mod && !strcmp(key, "keep_raw")) return fake_keep ? snprintf(buf, n, "%s", fake_keep) : -1;
    return !mod && !strcmp(key, "record_fields") ? snprintf(buf, n, "%d", fake_fields) : -1;
}
static void no_log(char level, const char *mod, const char *fmt, ...) { (void)level; (void)mod; (void)fmt; }

static void press_test(void) {
    char dir[] = "/tmp/tg-press-XXXXXX";
    if (!mkdtemp(dir)) { CHECK(0, "temporary directory"); return; }
    snprintf(test_request, sizeof test_request, "%s/record", dir);
    H = &(const tg_host){ .cfg_get = get_fields, .log = no_log };
    R.get = fake_get; R.state = get_state; R.start = fake_start; R.stop = fake_stop;
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0, "a socket pair");
    g_conv_fd = sv[0]; conv_peer = sv[1];
    CHECK(record_quiet(), "nothing records: quiet");
    R.get = NULL;
    CHECK(!record_quiet(), "without DJI's recorder in sight: never quiet");
    R.get = fake_get;
    fake_result = -1;
    record_press(BY_QUICK_BAR, 0); record_step(1);
    CHECK(held_first == 1, "the converter is told to stop before DJI's recorder starts");
    CHECK(access(test_request, F_OK) < 0, "a refused DJI start does not request fields");
    char drain[16];
    while (recv(conv_peer, drain, sizeof drain, MSG_DONTWAIT) > 0) {}
    fake_result = 0;
    record_press(BY_RC, 0); record_step(1);
    CHECK(fake_state == RECORDING && !access(test_request, F_OK), "successful press requests both recordings");
    CHECK(!record_quiet(), "DJI records: not quiet");
    fake_result = -1;
    record_press(BY_RC, 0); record_step(1);
    CHECK(fake_state == RECORDING && !access(test_request, F_OK), "a refused DJI stop keeps the request");
    fake_result = 0;
    record_press(BY_RC, 0); record_step(1);
    CHECK(fake_state == IDLE && access(test_request, F_OK) < 0, "a successful stop clears the request");
    fake_fields = 0;
    record_press(BY_RC, 0); record_step(1);
    CHECK(fake_state == RECORDING && access(test_request, F_OK) < 0, "setting off keeps DJI alone");
    record_step(0);
    setting = "H.264 full rate"; record_step(1);
    record_press(BY_QUICK_BAR, 0); record_step(1);
    char request[48], expect[48];
    snprintf(expect, sizeof expect, "avc=1 %lld\n", atomic_load(&since_ms) * 1000);
    CHECK(fake_state == IDLE && read_file(test_request, request, sizeof request) > 6 && !strcmp(request, expect), "H.264 suppresses the DJI DVR and names the press");
    CHECK(!record_runs() && record_requested() && record_own_seconds() < 0, "no REC and no time until the writer has a field");
    CHECK(!record_quiet() && held(), "our own take: not quiet, and the press stopped the converter");
    while (recv(conv_peer, drain, sizeof drain, MSG_DONTWAIT) > 0) {}
    int writer = open(test_request, O_RDWR);
    CHECK(writer >= 0 && flock(writer, LOCK_EX | LOCK_NB) == 0 && pwrite(writer, "2", 1, 4) == 1, "writer confirms start");
    usleep(1100000);
    record_step(1); CHECK(record_runs() && record_own_seconds() == 1, "the time counts from the press, not from the writer's answer");
    long long wait, press = atomic_load(&since_ms);
    CHECK(record_tick(press + 2300, &wait) == 2 && wait == 700, "the next second comes on the press's second boundary");
    CHECK(record_tick(press - 5, &wait) == -1, "no time before the press");
    setting = "DJI 30 fps"; record_step(1);
    record_press(BY_RC, 0); record_step(1);
    CHECK(!record_runs() && !record_requested(), "a stop takes REC and the shortcut's red away at once");
    record_press(BY_RC, 0);
    CHECK(fake_state == IDLE && read_file(test_request, request, sizeof request) == (int)strlen(expect) + 1 && request[strlen(expect)] == '!', "no DJI DVR while the take drains");
    CHECK(!record_quiet(), "a draining take: not quiet");
    fake_analog = 0;
    CHECK(record_press(BY_RC, 0) == 1, "drain still owns Record when the picture goes digital");
    fake_analog = 1;
    close(writer); record_step(1); CHECK(!record_runs() && record_own_seconds() < 0, "end clears REC and its time");
    CHECK(record_quiet(), "after the take: quiet again");
    setting = "Raw full rate"; record_step(1); record_press(BY_RC, 0); record_step(1);
    CHECK(fake_state == IDLE && read_file(test_request, request, sizeof request) > 6 && !strncmp(request, "raw=1 ", 6), "raw suppresses the DJI DVR");
    writer = open(test_request, O_RDWR);
    CHECK(writer >= 0 && pwrite(writer, "0", 1, 4) == 1, "writer refuses full card");
    close(writer); record_step(1); record_step(1);
    CHECK(!record_runs() && access(test_request, F_OK) < 0, "refusal cancels request and REC");
    setting = "H.264 full rate"; record_lease(1); record_step(0);
    CHECK(record_press(BY_RC, 0) == 0 && access(test_request, F_OK) < 0 && !record_requested(), "the radio held by another mod: Record is not analog's");
    record_lease(0);
    setting = "DJI 30 fps"; record_step(1);
    files_replace(test_request, "avc=2\n!", 7);
    writer = open(test_request, O_RDWR);
    CHECK(writer >= 0 && !flock(writer, LOCK_EX | LOCK_NB), "recording outlives its UI");
    record_start(H);
    R.get = fake_get; R.state = get_state; R.start = fake_start; R.stop = fake_stop;
    record_step(1); record_press(BY_RC, 0);
    CHECK(fake_state == IDLE && access(test_request, F_OK) == 0, "restarted UI waits for its previous encoder");
    close(writer); record_step(1);
    rmdir(dir);
    fake_fields = 1;
    record_press(BY_RC, 0); record_step(1);
    CHECK(fake_state == RECORDING, "an unwritable request does not cancel DJI");
    record_step(0);
    g_conv_fd = -1;
    close(sv[0]); close(sv[1]);
    H = NULL;
}

static int logged;
static void count_log(char level, const char *mod, const char *fmt, ...) { (void)level; (void)mod; (void)fmt; logged++; }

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

int main(void)
{
    entry_run_paths(&(tg_host){ .path = fake_run_path }, "/data/test");
    CHECK(!strcmp(g_out, "/run/test/service.log"), "service output belongs to the session");
    char clock[16];
    record_clock(clock, sizeof clock, 0); CHECK(!strcmp(clock, "00:00"), "clock at the start");
    record_clock(clock, sizeof clock, 754); CHECK(!strcmp(clock, "12:34"), "minutes and seconds");
    record_clock(clock, sizeof clock, 3600 + 62); CHECK(!strcmp(clock, "1:01:02"), "hours from the first hour");
    /* ---- freshness: analog-enter qualifies the command ---- */
    CHECK(test_decide("", 0, 0) == E_SEARCH, "fresh, nothing remembered: search");
    CHECK(test_decide("", 0, ENTER_FRESH_MS) == E_SEARCH, "exactly 5 s is still fresh");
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
    CHECK(test_decide("", 0, 0) == E_SEARCH,
          "a link without any conf is still nothing remembered");
    CHECK(test_decide("locked=0\nmode=0\n", 0, 0) == E_SEARCH,
          "nothing remembered: search + the list");

    /* ---- the tune command (ch is 1-based on the wire) ---- */
    char cmd[64];
    test_tune_cmd(cmd, sizeof cmd, "locked=1\nband=R\nchannel=4\nfreq_mhz=5806\n");
    CHECK(!strcmp(cmd, "set-mode analog band R ch 5 freq 5806"), "tune command format");
    test_tune_cmd(cmd, sizeof cmd, "locked=1\n");
    CHECK(!strcmp(cmd, "set-mode analog band R ch 1 freq 0"),
          "a conf without a channel still tunes something sane");

    /* ---- starting the radio's service ---- */
#define ON "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n"
#define TUNE "set-mode analog band R ch 5 freq 5806\n"
    CHECK(test_service("", 0, 0, ON) == S_NOTHING, "nothing asked, radio stock: no service");
    CHECK(test_service(TUNE, 0, 0, "") == S_START, "a command starts it");
    CHECK(test_service("search all\n", 0, 0, "") == S_START, "a search starts it");
    CHECK(test_service(TUNE "set-mode digital\n", 0, 0, ON) == S_DROP, "digital while digital: nothing to start");
    CHECK(test_service("set-mode digital\n" TUNE, 0, 0, ON) == S_START, "the last command counts");
    CHECK(test_service("set-mode digital\n", 1, 0, "") == S_START, "digital, but the radio is still ours");
    CHECK(test_service("", 1, 0, ON) == S_RESUME, "killed while analog: on again");
    CHECK(test_service("", 1, 0, "mode=0\nlocked=1\n") == S_START, "killed on the way out: put the radio back");
    CHECK(test_service("", 1, 1, "mode=0\n") == S_NOTHING && test_service(TUNE, 1, 1, ON) == S_DROP, "not while an O4 aircraft flies with it");

    CHECK(test_wants_screen(TUNE, 0, "") && test_wants_screen("search all\n", 0, "") && test_wants_screen("", 1, ON),
          "a picture, a search, a resume: DJI's camera view must be off first");
    CHECK(!test_wants_screen("set-mode digital\n", 1, "") && !test_wants_screen("", 1, "mode=0\nlocked=1\n"),
          "putting the radio back needs no screen");
    CHECK(test_service("hold freq 5695 bw 10 holder foxhunt\n", 0, 0, "mode=0\n") == S_START && !test_wants_screen("hold freq 5695 bw 10 holder foxhunt\n", 0, "mode=0\n"),
          "a hold starts the service and needs no screen: the mod holding it has the screen");

    CHECK(test_works("state=viewing\nlink=0\n") && test_works("state=searched\n"), "a picture or a search: earlier starts don't count");
    CHECK(test_works("state=holding\nlink=0\nfreq_mhz=5695\n"), "a hold works too: a holder's starts don't use up the service's");
    CHECK(!test_works("state=starting\n") && !test_works("state=digital\n") && !test_works(""), "anything else does not prove that it works");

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
    press_test();
    convert_test();

    /* ---- what the message box says ---- */
    char msg[STOCK_UI_MESSAGE];
    test_no_signal("state=viewing\nvideo=0\nchannel=R6\nfreq_mhz=5843\n", msg, sizeof msg);
    CHECK(!strcmp(msg, "No video signal on R6 (5843 MHz). Check the video transmitter or select another channel in More > Tinkerglass > Apps > Analog FPV"), "no signal: says where");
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
          !strcmp(home, "pid=7\ntone=grey\nvalue=Off\ndetail=No channel yet\nshort=Off\npill=picture grey -\npill=- grey -\n"), "off, nothing remembered");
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
    CHECK(strstr(home, "detail=Recording 12 s  ·  No video\n"), "recording duration without hiding signal loss");
    test_home(home, sizeof home, tuned, "state=viewing\nvideo=1\nrecording_s=4\n", 1, 0, 0, 0);
    CHECK(strstr(home, "detail=Recording 4 s\n"), "Home counts a take");
    test_home(home, sizeof home, tuned, "state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\nbw_mhz=20\ngain=-6\nsignal_db=-62\nant=2\n", 1, 0, 0, 0);
    CHECK(strstr(home, "tone=blue\nvalue=Held\ndetail=foxhunt  \xc2\xb7  5695  \xc2\xb7  20\nshort=Held\npill=picture blue -\n"),
          "held by another mod: who, its channel and width, not the remembered one");
    test_home(home, sizeof home, tuned, "state=digital\nlink=0\n", 1, 0, 0, 0);
    CHECK(strstr(home, "value=Stopping\xe2\x80\xa6\n"), "the service on its way out");
    test_home(home, sizeof home, tuned, "", 0, 0, 0, 1);
    CHECK(strstr(home, "tone=red\nvalue=Failed\ndetail=Back to O4\n"), "the service gave up");

    if (fails) { printf("%d FAILURE(S)\n", fails); return 1; }
    printf("entry_test: OK (freshness + armed + the entry table + tune)\n");
    return 0;
}
