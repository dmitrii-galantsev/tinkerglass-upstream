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
static int analog_on = 1;
int stock_ui_analog(void) { return analog_on; }
int stock_ui_flying(void) { return 0; }
void stock_ui_set(int analog, int connecting, const char *message) { (void)analog; (void)connecting; (void)message; }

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
static int fake_start(void *p) { if (!fake_result) *(int *)p = RECORDING; return fake_result; }
static int fake_stop(void *p) { if (!fake_result) *(int *)p = IDLE; return fake_result; }
static int get_fields(const char *mod, const char *key, char *buf, int n) {
    if (!mod && !strcmp(key, "recording")) return snprintf(buf, n, "%s", setting);
    return !mod && !strcmp(key, "record_fields") ? snprintf(buf, n, "%d", fake_fields) : -1;
}
static void no_log(char level, const char *mod, const char *fmt, ...) { (void)level; (void)mod; (void)fmt; }

static void press_test(void) {
    char dir[] = "/tmp/tg-press-XXXXXX";
    if (!mkdtemp(dir)) { CHECK(0, "temporary directory"); return; }
    snprintf(test_request, sizeof test_request, "%s/record", dir);
    H = &(const tg_host){ .cfg_get = get_fields, .log = no_log };
    R.get = fake_get; R.state = get_state; R.start = fake_start; R.stop = fake_stop;
    fake_result = -1;
    record_press(BY_QUICK_BAR, 0); record_step(1);
    CHECK(access(test_request, F_OK) < 0, "a refused DJI start does not request fields");
    fake_result = 0;
    record_press(BY_RC, 0); record_step(1);
    CHECK(fake_state == RECORDING && !access(test_request, F_OK), "successful press requests both recordings");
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
    CHECK(fake_state == IDLE && read_file(test_request, request, sizeof request) == (int)strlen(expect) + 1 && request[strlen(expect)] == '!', "no DJI DVR while the encoder drains");
    analog_on = 0;
    CHECK(record_press(BY_RC, 0) == 1, "drain still owns Record when the picture goes digital");
    analog_on = 1;
    close(writer); record_step(1); CHECK(!record_runs() && record_own_seconds() < 0, "end clears REC and its time");
    setting = "Raw full rate"; record_step(1); record_press(BY_RC, 0); record_step(1);
    CHECK(fake_state == IDLE && read_file(test_request, request, sizeof request) > 6 && !strncmp(request, "raw=1 ", 6), "raw suppresses the DJI DVR");
    writer = open(test_request, O_RDWR);
    CHECK(writer >= 0 && pwrite(writer, "0", 1, 4) == 1, "writer refuses full card");
    close(writer); record_step(1); record_step(1);
    CHECK(!record_runs() && access(test_request, F_OK) < 0, "refusal cancels request and REC");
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
    H = NULL;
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

    CHECK(test_works("state=viewing\nlink=0\n") && test_works("state=searched\n"), "a picture or a search: earlier starts don't count");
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

    /* ---- the record button ---- */
    CHECK(record_wanted(BY_QUICK_BAR, 0, 0) == 1 && record_wanted(BY_QUICK_BAR, 0, 1) == 0, "a press starts, the next one stops");
    CHECK(record_wanted(BY_RC, 0, 0) == 1, "the remote's button too");
    CHECK(record_wanted(BY_QUICK_BAR, 1, 0) == -1, "a long press (photo or video) does nothing");
    CHECK(record_wanted(BY_MOTOR_UP, 0, 0) == -1 && record_wanted(BY_MOTOR_OFF, 0, 1) == -1, "no aircraft's motors");
    press_test();

    /* ---- what the message box says ---- */
    char msg[STOCK_UI_MESSAGE];
    test_no_signal("state=viewing\nvideo=0\nchannel=R6\nfreq_mhz=5843\n", msg, sizeof msg);
    CHECK(!strcmp(msg, "No video signal on R6 (5843 MHz). Check the video transmitter or select another channel in More > Tinkerglass > Apps > Analog FPV"), "no signal: says where");
    test_no_signal("state=viewing\nvideo=1\nchannel=R6\nfreq_mhz=5843\n", msg, sizeof msg);
    CHECK(!msg[0], "a picture: says nothing");
    test_no_signal("state=viewing\nvideo=1\nrecording_s=3\nrecording_fallback=raw\n", msg, sizeof msg);
    CHECK(!strcmp(msg, "The H.264 encoder did not start: recording raw fields"), "a take that fell back to raw says so");
    test_no_signal("state=paused\nvideo=0\n", msg, sizeof msg);
    CHECK(!msg[0], "the list is open: says nothing");
    test_no_signal("state=starting\n", msg, sizeof msg);
    CHECK(!msg[0], "starting: says nothing");

    /* ---- Home's status ---- */
    char home[TG_HOME_STATUS_MAX];
    const char *tuned = "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n";
    CHECK(test_home(home, sizeof home, "", "", 0, 0, 0, 0) > 0 &&
          !strcmp(home, "pid=7\ntone=grey\nvalue=Off\ndetail=No channel yet\nshort=Off\npill=picture grey -\n"), "off, nothing remembered");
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
    test_home(home, sizeof home, tuned, "state=viewing\nvideo=1\nrecording_s=4\nrecording_fallback=raw\n", 1, 0, 0, 0);
    CHECK(strstr(home, "detail=Recording 4 s  ·  Raw, no H.264\n"), "Home names a raw fallback");
    test_home(home, sizeof home, tuned, "state=digital\nlink=0\n", 1, 0, 0, 0);
    CHECK(strstr(home, "value=Stopping\xe2\x80\xa6\n"), "the service on its way out");
    test_home(home, sizeof home, tuned, "", 0, 0, 0, 1);
    CHECK(strstr(home, "tone=red\nvalue=Failed\ndetail=Back to O4\n"), "the service gave up");

    if (fails) { printf("%d FAILURE(S)\n", fails); return 1; }
    printf("entry_test: OK (freshness + armed + the entry table + tune)\n");
    return 0;
}
