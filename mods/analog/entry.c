/*
 * entry — what a press on ANALOG in Select Aircraft does.
 *
 * The press itself (aircraft_switch.c) only writes two files in the analog
 * dir: analog-enter ("the user chose ANALOG", ignored when older than 5 s)
 * and menu.cmd. A late thread here consumes them and decides, per the
 * plan's entry table:
 *
 *   an armed O4 aircraft   nothing (refused, logged)
 *   already analog         the channel list, through the menu's launch
 *                          request, exactly as a tap starts an app
 *   a channel remembered   tune it at once: one set-mode line, no UI
 *   nothing remembered     search (all, or common per scan_bands) + the
 *                          list, which waits out the search with feedback
 *
 * The analog radio is a separate process (view/service.c): everything here is
 * its command files, the same protocol channels.c shows (see that file for the
 * formats). It runs only while analog is wanted, so the same thread starts it:
 * when there is a command and no service, when the last session was analog,
 * and when a service was killed and left the radio to be put back.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "files_lock.h"
#include "tg.h"
#include "tg_request.h"
#include "tg_status.h"
#include "entry.h"
#include "record.h"
#include "see_through.h"
#include "stock_ui.h"

#define ENTER_FRESH_MS 5000
#define POLL_MS 250
#define START_AFTER_S 5

/* Standard 5.8 GHz band letters (channels.c has the full table). */
static const char *const BANDS[11] = { "A","B","E","F","R","L","D","U","O","H","X" };

/* ---- the decision, over the files' contents (host-tested) --------------- */

typedef enum { E_NOTHING = 0, E_TUNE, E_LIST, E_SEARCH } entry_act_t;

typedef struct { int mode, locked, band, channel, freq, scan_bands; } econf_t;

static const char *kv_find(const char *text, const char *key)
{
    size_t n = strlen(key);
    for (const char *p = text; p && *p; ) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > n && !memcmp(p, key, n) && p[n] == '=') return p + n + 1;
        p = eol ? eol + 1 : NULL;
    }
    return NULL;
}

static int kv_int(const char *text, const char *key, int dflt)
{
    const char *v = kv_find(text, key);
    return v ? atoi(v) : dflt;
}

static void conf_load(econf_t *c, const char *text)
{
    memset(c, 0, sizeof *c);
    c->band = -1;
    const char *b = kv_find(text, "band");
    if (b) for (int i = 0; i < 11; i++) if (BANDS[i][0] == *b) { c->band = i; break; }
    c->mode = kv_int(text, "mode", 0);
    c->locked = kv_int(text, "locked", 0);
    c->channel = kv_int(text, "channel", 0);
    c->freq = kv_int(text, "freq_mhz", 0);
    c->scan_bands = kv_int(text, "scan_bands", 0);
    if (c->channel < 0 || c->channel > 7) c->channel = 0;
    if (c->band < 0) c->band = 4;   /* R */
}

/* The tune command for the remembered channel (ch on the wire is 1-based). */
static void tune_cmd(char *out, size_t n, const econf_t *c)
{
    snprintf(out, n, "set-mode analog band %s ch %d freq %d",
             BANDS[c->band], c->channel + 1, c->freq);
}

/* An armed O4 aircraft first. "Already analog" is the conf's mode: the radio's status has
 * no mode key, so
 * the conf is the UI's own record of what it switched. A remembered
 * channel on a digital conf is tuned at once. */
static entry_act_t decide(const char *conf, int flying, long enter_age_ms)
{
    if (enter_age_ms < 0 || enter_age_ms > ENTER_FRESH_MS) return E_NOTHING;
    if (flying) return E_NOTHING;
    econf_t c;
    conf_load(&c, conf);
    if (c.mode) return E_LIST;
    if (c.locked) return E_TUNE;
    return E_SEARCH;
}

/* What the service is needed for, when none runs. `last`: the last command
 * waiting (or ""), `ours`: a service took the radio in this boot and is gone. */
typedef enum { S_NOTHING = 0, S_START, S_DROP, S_RESUME } service_act_t;

static service_act_t decide_service(const char *last, int ours, int flying, const char *conf)
{
    if (ours && flying) return last[0] ? S_DROP : S_NOTHING;        /* a load failed and an aircraft has the radio: later */
    econf_t c;
    conf_load(&c, conf);
    if (!strncmp(last, "set-mode digital", 16) && !ours) return S_DROP;   /* it is digital */
    if (last[0]) return S_START;
    if (!ours) return S_NOTHING;
    return c.mode && c.locked ? S_RESUME : S_START;   /* without a command it puts the radio back */
}

/* The service will want the screen: for a picture, or a search that ends in one. Not to put the radio back, nor to
 * hold it for another mod, which has the screen */
static int wants_screen(service_act_t act, const char *last)
{
    return act == S_RESUME || (act == S_START && last[0] && strncmp(last, "set-mode digital", 16) && strncmp(last, "hold ", 5));
}

static void last_line(const char *text, char *out, size_t n)
{
    out[0] = 0;
    for (const char *p = text; p && *p; ) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len) snprintf(out, n, "%.*s", (int)len, p);
        p = eol ? eol + 1 : NULL;
    }
}

/* What Home says of the converter of our H.264 takes (view/convert.c) */
enum { CV_NONE, CV_RUN, CV_WAIT, CV_FAILED, CV_FULL };
typedef struct { int state; unsigned take, takes, percent, failed; const char *why; } conv_view_t;

static void convert_text(const conv_view_t *cv, char *detail, size_t n, char *shortv, size_t sn, char *tag, size_t tn)
{
    switch (cv->state) {
    case CV_RUN:
        snprintf(detail, n, "Converting %u of %u  \xc2\xb7  %u%%", cv->take, cv->takes, cv->percent);
        snprintf(shortv, sn, "Conv %u%%", cv->percent);
        snprintf(tag, tn, "%u%%", cv->percent);
        break;
    case CV_WAIT:
        if (cv->why) snprintf(detail, n, "Waiting: %s", cv->why);
        else snprintf(detail, n, "Waiting");
        snprintf(tag, tn, "%u%%", cv->percent);
        break;
    case CV_FAILED:
        if (cv->failed) snprintf(detail, n, "%u take%s not converted, raw kept", cv->failed, cv->failed == 1 ? "" : "s");
        else snprintf(detail, n, "Not converted, raw kept");
        break;
    case CV_FULL:
        snprintf(detail, n, "Card full: raw kept");
        break;
    }
}

/* Home's row and card, the LIVE footer and the pill (mod.json home, tg_status.h), from what the worker reads anyway.
 * running: the service holds its lock; coming: analog was on last and the service is not up yet; failed: the
 * service this UI saw gave up; cv: the converter, NULL for none. */
static int home_text(char *out, size_t n, long pid, const char *conf, const char *status, int running, int coming,
                     int flying, int failed, const conv_view_t *cv)
{
    static const char *const tones[] = { "grey", "green", "amber", "red", "blue" };
    enum { GREY, GREEN, AMBER, RED, BLUE };
    econf_t c;
    conf_load(&c, conf);
    char chan[40], tuned[40], name[16], detail[64];
    if (c.freq) snprintf(chan, sizeof chan, "%s%d  \xc2\xb7  %d MHz", BANDS[c.band], c.channel + 1, c.freq);
    else snprintf(chan, sizeof chan, "No channel yet");
    snprintf(name, sizeof name, "%s%d", BANDS[c.band], c.channel + 1);
    const char *ch = kv_find(status, "channel");
    const int mhz = kv_int(status, "freq_mhz", 0);
    if (ch && mhz) {
        snprintf(name, sizeof name, "%.*s", (int)strcspn(ch, "\n"), ch);
        snprintf(tuned, sizeof tuned, "%s  \xc2\xb7  %d MHz", name, mhz);
    } else snprintf(tuned, sizeof tuned, "%s", chan);
    int tone = GREY;
    const char *value = "Off", *shortv = "Off";
    snprintf(detail, sizeof detail, "%s", flying ? "O4 armed" : chan);
    if (!running && !coming) {
        if (failed) { tone = RED; value = "Failed"; shortv = "Failed"; snprintf(detail, sizeof detail, "Back to O4"); }
    } else if (!running || !strncmp(status, "state=starting\n", 15)) {
        tone = AMBER; value = "Starting\xe2\x80\xa6"; shortv = "Starting";
        snprintf(detail, sizeof detail, "%s", chan);
    } else if (!strncmp(status, "state=searching\n", 16)) {
        tone = AMBER; value = "Searching"; shortv = "Search";
        snprintf(detail, sizeof detail, "%s", c.scan_bands ? "Common bands" : "All channels");
    } else if (!strncmp(status, "state=searched\n", 15)) {
        tone = BLUE; value = "Pick a channel"; shortv = "Pick";
        snprintf(detail, sizeof detail, "Search done");
    } else if (!strncmp(status, "state=paused\n", 13)) {
        tone = BLUE; value = chan; shortv = name;
        snprintf(detail, sizeof detail, "Paused");
    } else if (!strncmp(status, "state=holding\n", 14)) {
        tone = BLUE; value = "Held"; shortv = "Held";
        const char *by = kv_find(status, "holder");
        snprintf(detail, sizeof detail, "%.*s  \xc2\xb7  %d  \xc2\xb7  %d", by ? (int)strcspn(by, "\n") : 0, by ? by : "",
                 kv_int(status, "freq_mhz", 0), kv_int(status, "bw_mhz", 10));
    } else if (!strncmp(status, "state=viewing\n", 14)) {
        value = tuned; shortv = name;
        if (kv_int(status, "video", 1)) {
            const char *std = kv_find(status, "standard");
            tone = GREEN;
            snprintf(detail, sizeof detail, "%.*s  \xc2\xb7  %d dB", std ? (int)strcspn(std, "\n") : 0, std ? std : "",
                     kv_int(status, "signal_db", 0));
        } else {
            tone = AMBER;
            snprintf(detail, sizeof detail, "No video");
        }
        int seconds = kv_int(status, "recording_s", -1);
        if (seconds >= 0) snprintf(detail, sizeof detail, "Recording %d s%s", seconds, tone == AMBER ? "  ·  No video" : "");
    } else {
        tone = AMBER; value = "Stopping\xe2\x80\xa6"; shortv = "Stopping";
        snprintf(detail, sizeof detail, "Back to O4");
    }
    char conv_short[24], tag[16] = "", film[24] = "- grey -";
    if (cv && cv->state != CV_NONE && kv_int(status, "recording_s", -1) < 0) {
        snprintf(conv_short, sizeof conv_short, "%s", shortv);
        convert_text(cv, detail, sizeof detail, conv_short, sizeof conv_short, tag, sizeof tag);
        shortv = conv_short;
    }
    if (cv && cv->state != CV_NONE) {
        static const char *const film_tones[] = { [CV_RUN] = "blue", [CV_WAIT] = "amber", [CV_FAILED] = "red", [CV_FULL] = "red" };
        if (cv->state == CV_RUN || cv->state == CV_WAIT) snprintf(film, sizeof film, "film %s %u", film_tones[cv->state], cv->percent);
        else snprintf(film, sizeof film, "film %s -", film_tones[cv->state]);
    }
    const int k = snprintf(out, n, "pid=%ld\ntone=%s\nvalue=%s\ndetail=%s\nshort=%s\n%s%s%spill=picture %s -\npill=%s\n", pid,
                           tones[tone], value, detail, shortv, tag[0] ? "tag=" : "", tag, tag[0] ? "\n" : "", tones[tone], film);
    return k > 0 && (size_t)k < n ? k : -1;
}

/* ---- the file side ------------------------------------------------------- */

static long read_file(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n - 1);
    close(fd);
    if (r < 0) return -1;
    buf[r] = 0;
    return r;
}

/* mode=<value> in a key=value file, every other line passed through. All or nothing. */
static int conf_set_mode(const char *path, const char *value)
{
    const int lock = files_lock(path);
    if (lock < 0) return -1;
    int rc = files_mode_locked(path, value[0] == '1', 1);
    close(lock);
    return rc;
}

/* The menu's launch request (core.menu, tg_request.h): "<mod> [args…]", picked up by the
 * UI's launch thread within ~100 ms. One file per request, published by rename. */
static int launch_app(const char *prefix, const char *args)
{
    char line[128], path[TG_REQUEST_PATH];
    int len = snprintf(line, sizeof line, "analog%s%s\n", args ? " " : "", args ? args : "");
    return len > 0 && (size_t)len < sizeof line && tg_request_put(prefix, "analog", line, (size_t)len, path, sizeof path) == 0 ? 0 : -1;
}

static int64_t wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const tg_host *H;
static char g_dir[96], g_cmd[192], g_conf[192], g_status[192];
static char g_enter[192], g_menu[192], g_launch[192], g_leave[192];
static char g_flying[192];
static char g_lock[192], g_hold[192], g_radio[192], g_view[300], g_hook[300], g_out[300], g_home[300];

/* One consumed press. Returns 0 on a clean decision, -1 when nothing should
 * happen (the files are consumed either way: a press is a press). */
static int entry_step(void)
{
    static char menu[64], conf[8192];
    long n;
    int fd = open(g_menu, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;                       /* no press pending */
    n = read(fd, menu, sizeof menu - 1);
    close(fd);
    menu[n > 0 ? n : 0] = 0;

    /* the age first: the flag is consumed together with the command below */
    struct stat st;
    long age = stat(g_enter, &st) == 0 ? (long)(wall_ms() - (int64_t)st.st_mtime * 1000) : -1;
    unlink(g_menu);
    unlink(g_enter);

    n = read_file(g_conf, conf, sizeof conf);
    if (n < 0) conf[0] = 0;
    const int flying = stock_ui_flying();
    econf_t c;
    conf_load(&c, conf);
    char line[64];
    switch (decide(conf, flying, age)) {
    case E_NOTHING:
        if (age >= 0 && age <= ENTER_FRESH_MS && flying)
            TG_LOG(H, TG_INFO, "entry refused: armed");
        else
            TG_LOG(H, TG_INFO, "entry ignored: analog-enter %s",
                   age >= 0 ? "stale" : "missing");
        return -1;
    case E_TUNE:
        tune_cmd(line, sizeof line, &c);
        if (cmd_append(g_cmd, line) == 0 && conf_set_mode(g_conf, "1") == 0) {
            TG_LOG(H, TG_INFO, "entry: tuned %s%d %d MHz at once",
                   BANDS[c.band], c.channel + 1, c.freq);
            return 0;
        }
        TG_LOG(H, TG_WARN, "entry: the tune command could not be written");
        return -1;
    case E_LIST:
        if (launch_app(g_launch, NULL) == 0) {
            TG_LOG(H, TG_INFO, "entry: already analog, the channel list");
            return 0;
        }
        TG_LOG(H, TG_WARN, "entry: the launch request could not be written");
        return -1;
    case E_SEARCH:
        snprintf(line, sizeof line, "search %s", c.scan_bands ? "common" : "all");
        if (cmd_append(g_cmd, line) == 0 && launch_app(g_launch, "--entry-search") == 0) {
            TG_LOG(H, TG_INFO, "entry: nothing remembered, %s + the list", line);
            return 0;
        }
        TG_LOG(H, TG_WARN, "entry: the search command could not be written");
        return -1;
    }
    return -1;
}

/* An aircraft was chosen in Select Aircraft while analog ran: the radio goes
 * digital (the marker is written by the press hook). Unconditional on
 * purpose — a digital radio treats the command as a no-op, and the conf
 * refresh keeps the UI's own record straight. */
static void leave_step(void)
{
    if (access(g_leave, F_OK) != 0) return;
    unlink(g_leave);
    if (cmd_append(g_cmd, "set-mode digital") == 0 && conf_set_mode(g_conf, "0") == 0)
        TG_LOG(H, TG_INFO, "an aircraft was chosen: the radio goes digital");
    else
        TG_LOG(H, TG_WARN, "the leave command could not be written");
}

static int locked(const char *path)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    int held = flock(fd, LOCK_SH | LOCK_NB) != 0;
    close(fd);
    return held;
}

static int service_runs(void) { return locked(g_lock); }

/* Another mod holds the radio (view/service.c): nothing of analog's own runs meanwhile, no take and no conversion */
static int leased(void) { return locked(g_hold); }

/* As the menu starts an app: not our child, its own session, and without our
 * preloads. Its messages go to a file that starts anew with it. */
static int clean_env(char **env, int max);
static void service_start(void)
{
    static char *env[256];
    clean_env(env, 256);
    char *argv[] = { g_view, (char *)"serve", g_hook, NULL };
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        int nul = open("/dev/null", O_RDWR), out = open(g_out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (nul >= 0) dup2(nul, 0);
        if (out < 0) out = nul;
        if (out >= 0) { dup2(out, 1); dup2(out, 2); }
        for (int fd = 3; fd < 1024; fd++) close(fd);   /* the UI's devices */
        execve(g_view, argv, env);
        _exit(127);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

/* The camera view stays on: the command goes, and a radio still ours goes back to stock (that needs no screen) */
static void refuse_start(const char *last, int ours)
{
    static char text[65536];
    char now[96];
    const int lock = files_lock(g_cmd);
    if (lock < 0) return;
    last_line(read_file(g_cmd, text, sizeof text) > 0 ? text : "", now, sizeof now);
    if (!strcmp(now, last)) unlink(g_cmd);              /* else there is a newer one */
    if (files_missing(g_cmd)) files_mode_locked(g_conf, 0, 0);
    close(lock);
    if (ours && cmd_append(g_cmd, "set-mode digital") != 0) TG_LOG(H, TG_WARN, "the radio could not be sent back to digital");
    stock_ui_refuse_later("Close the camera view (double tap), then select Analog again");
}

/* Starts in a row without a picture, a search or a hold: something kills it at once, and the rest is left to a power cycle */
#define STARTS_MAX 20
static int works(const char *status)
{
    return !strncmp(status, "state=viewing\n", 14) || !strncmp(status, "state=searched\n", 15) ||
           !strncmp(status, "state=holding\n", 14);
}

static void service_step(void)
{
    static char text[65536], conf[8192], status[512];
    static int quiet, starts;
    char last[96], boot[64], mark[64], line[64];
    if (quiet > 0) { quiet--; return; }
    int cmd = read_file(g_cmd, text, sizeof text) > 0;
    int ours = read_file(g_radio, mark, sizeof mark) > 0 &&
               read_file("/proc/sys/kernel/random/boot_id", boot, sizeof boot) > 0 && !strcmp(mark, boot);
    if (!cmd && !ours) return;
    if (service_runs()) {
        if (starts && read_file(g_status, status, sizeof status) > 0 && works(status)) starts = 0;
        return;
    }
    last_line(cmd ? text : "", last, sizeof last);
    if (read_file(g_conf, conf, sizeof conf) < 0) conf[0] = 0;
    service_act_t act = decide_service(last, ours, stock_ui_flying(), conf);
    if (act == S_DROP) {
        const int lock = files_lock(g_cmd);
        if (lock < 0) return;
        char now[96];
        last_line(read_file(g_cmd, text, sizeof text) > 0 ? text : "", now, sizeof now);
        if (!strcmp(now, last)) unlink(g_cmd);          /* else there is a newer one */
        close(lock);
        return;
    }
    if (act == S_NOTHING) return;
    /* DJI's camera view has the planes the picture needs (see_through.c) */
    const int clear = wants_screen(act, last) ? see_through_clear() : SEE_THROUGH_GO;
    if (clear == SEE_THROUGH_WAIT) return;
    if (clear == SEE_THROUGH_REFUSE) {
        refuse_start(last, ours);
        return;
    }
    if (act == S_RESUME) {
        econf_t c;
        conf_load(&c, conf);
        tune_cmd(line, sizeof line, &c);
        TG_LOG(H, TG_WARN, "the radio's service was killed: starting it again");
        if (cmd_append(g_cmd, line) != 0) return;
    }
    if (++starts > STARTS_MAX) {
        if (starts == STARTS_MAX + 1) TG_LOG(H, TG_ERROR, "the radio's service does not stay; no more starts");
        return;
    }
    TG_LOG(H, TG_INFO, "starting the radio's service");
    service_start();
    quiet = 8;             /* 2 s: until it holds its lock */
}

/* What to tell the pilot about the picture; "" when there is one, or when none is meant to be shown */
static void no_signal(const char *status, char *out, size_t n)
{
    const char *ch = kv_find(status, "channel");
    out[0] = 0;
    if (strncmp(status, "state=viewing\n", 14) || kv_int(status, "video", 1)) return;
    snprintf(out, n, "No video signal on %.*s (%d MHz). Check the video transmitter or select another channel in More > Tinkerglass > Apps > Analog FPV",
             ch ? (int)strcspn(ch, "\n") : 0, ch ? ch : "", kv_int(status, "freq_mhz", 0));
}

/* Analog was on last: the UI starts as analog instead of looking for O4 until the service runs. Rounds
 * left, in case it never does. */
static int g_coming;

static void stock_ui_step(void)
{
    char status[512], msg[STOCK_UI_MESSAGE] = "";
    int on = service_runs(), connecting = !on;
    const int held = leased();
    if (on) g_coming = 0;
    if (on && read_file(g_status, status, sizeof status) > 0) {
        no_signal(status, msg, sizeof msg);
        connecting = !strncmp(status, "state=starting\n", 15);
    }
    if (g_coming > 0) g_coming--;
    stock_ui_set(on || g_coming > 0, connecting, msg);
    record_lease(held);
    record_step(on && !held);
}

/* ---- the converter: our H.264 takes become MP4s after the take ---------- */

static long long conv_mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

typedef enum { C_NOTHING, C_START, C_STOP } conv_act_t;

/* blocked: a recording (DJI's or ours, draining included), an armed O4 aircraft or no card. The converter runs only
 * with none of them for analog_convert_quiet_s, and not before a failed run's retry time. held: given up for now
 * (runs that crashed, hung or failed in a row; a full card whose free space has not changed) */
static conv_act_t convert_decide(int running, int maybe, int held, int blocked, long long now, long long clear_since,
                                 long long retry_at)
{
    if (running) return blocked ? C_STOP : C_NOTHING;
    if (!maybe || held || blocked || now < retry_at) return C_NOTHING;
    return now - clear_since >= TG_LIMIT_ANALOG_CONVERT_QUIET_S * 1000 ? C_START : C_NOTHING;
}

static pthread_mutex_t g_conv_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_conv_fd = -1;              /* our end of its control socket, under g_conv_lock */
static atomic_llong g_conv_hold;
static char g_conv_lockfile[200];
enum { KILLED_NOT, KILLED_STOP, KILLED_SILENT };
static struct {
    long pid;
    int code, paced, maybe, card, full, encoder, given_up, abnormal, killed;
    long long clear_since, retry_at, stop_at, heard;
    unsigned long long full_free;
    conv_view_t view;
} CV = { .maybe = 1, .paced = -1 };

static unsigned long long card_free(void)
{
    struct statvfs v;
    return statvfs(TG_PATH_SD_ANALOG_DIR, &v) == 0 ? (unsigned long long)v.f_bavail * v.f_frsize : 0;
}

/* The converter says something at least every second while it works; silence means a hang inside DJI's code */
static int convert_silent(long long now)
{
    return CV.pid > 0 && CV.killed == KILLED_NOT && now - CV.heard > TG_LIMIT_ANALOG_CONVERT_SILENT_S * 1000LL;
}

/* Given up for now: runs that crashed, hung or failed in a row, or a full card whose free space has not changed */
static int convert_held(unsigned long long free_now)
{
    const unsigned long long d = free_now > CV.full_free ? free_now - CV.full_free : CV.full_free - free_now;
    return CV.abnormal >= TG_LIMIT_ANALOG_CONVERT_FAIL_MAX || (CV.full_free && d < 16ull << 20);
}

/* Paced while a picture is viewed; with analog off only once the bench has shown that unpaced is safe */
static int convert_paced(int viewing) { return viewing || !TG_LIMIT_ANALOG_CONVERT_FAST_OFF; }

void convert_hold(void)
{
    atomic_store(&g_conv_hold, conv_mono_ms());
    pthread_mutex_lock(&g_conv_lock);
    if (g_conv_fd >= 0 && send(g_conv_fd, "S", 1, MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {}
    pthread_mutex_unlock(&g_conv_lock);
}

static void convert_send(char c)
{
    pthread_mutex_lock(&g_conv_lock);
    if (g_conv_fd >= 0 && send(g_conv_fd, &c, 1, MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {}
    pthread_mutex_unlock(&g_conv_lock);
}

static void convert_line(const char *l)
{
    char take[32];
    unsigned left;
    unsigned long long done, total;
    switch (l[0]) {
    case 'h':
        CV.pid = atol(l + 2);
        break;
    case 'p':
        if (sscanf(l, "p %31s %u %llu %llu", take, &left, &done, &total) != 4 || !strcmp(take, "-")) break;
        CV.view.state = CV_RUN;
        if (left > CV.view.takes) CV.view.takes = left;
        CV.view.take = CV.view.takes - left + 1;
        if (total && done * 100 / total > CV.view.percent) CV.view.percent = (unsigned)(done * 100 / total);
        break;
    case 'e':
        CV.full |= !strncmp(l + 2, "full", 4);
        CV.encoder |= !strncmp(l + 2, "encoder", 7);
        CV.view.failed += !strncmp(l + 2, "failed", 6);
        break;
    case 'x':
        CV.code = atoi(l + 2);
        break;
    case 'g':
        CV.given_up = atoi(l + 2);
        break;
    }
}

static void convert_gone(long long now)
{
    pthread_mutex_lock(&g_conv_lock);
    close(g_conv_fd);
    g_conv_fd = -1;
    pthread_mutex_unlock(&g_conv_lock);
    /* a kill this UI asked for to stop it counts as stopped; a kill for silence as a failed run */
    const int code = CV.killed == KILLED_STOP ? 3 : CV.killed == KILLED_SILENT ? 4 : CV.code;
    const int silent = CV.killed == KILLED_SILENT;
    CV.pid = 0;
    CV.stop_at = 0;
    CV.killed = KILLED_NOT;
    CV.abnormal = code == 0 || code == 3 ? 0 : CV.abnormal + 1;
    if (code == 0) {
        CV.maybe = 0;
        CV.view = (conv_view_t){ .state = CV.given_up ? CV_FAILED : CV_NONE, .failed = (unsigned)CV.given_up };
        return;
    }
    if (code == 3) { CV.view.state = CV_WAIT; return; }
    CV.retry_at = now + TG_LIMIT_ANALOG_CONVERT_RETRY_S * 1000LL;
    CV.view.state = CV.full ? CV_FULL : CV_FAILED;
    CV.full_free = CV.full ? card_free() : 0;
    TG_LOG(H, TG_WARN, "converter: %s (exit %d, %d in a row)", silent ? "silent, killed" : CV.full ? "card full" : CV.encoder ? "no encoder" : "a take failed",
           code, CV.abnormal);
}

static void convert_read(long long now)
{
    char b[256];
    for (;;) {
        const ssize_t n = recv(g_conv_fd, b, sizeof b - 1, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (n < 0 && errno == ECONNRESET) continue;     /* it ended with our last byte unread: its lines follow */
        if (n <= 0) { convert_gone(now); return; }
        b[n] = 0;
        CV.heard = now;
        convert_line(b);
    }
}

static int clean_env(char **env, int max)
{
    extern char **environ;
    int n = 0;
    for (int i = 0; environ[i] && n < max - 1; i++)
        if (strncmp(environ[i], "LD_PRELOAD=", 11) && strncmp(environ[i], "TG_", 3)) env[n++] = environ[i];
    env[n] = NULL;
    return n;
}

/* As the service starts: not our child, its own session, no preloads; it keeps its end of the socket as fd 3, and
 * when this UI goes the socket closes and the converter ends */
/* Off unless asked for: the fields go only after the converter has checked the MP4 against them */
static int keep_raw(void)
{
    char v[4];
    return H && H->cfg_get(NULL, "keep_raw", v, sizeof v) > 0 && !strcmp(v, "1");
}

static int convert_start(int keep)
{
    static char *env[256];
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) return -1;
    clean_env(env, 256);
    char *argv[] = { g_view, (char *)"convert", (char *)TG_PATH_SD_ANALOG_DIR, g_conv_lockfile, (char *)"3",
                     (char *)(keep ? "1" : "0"), NULL };
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        int nul = open("/dev/null", O_RDWR), out = open(g_out, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (nul >= 0) dup2(nul, 0);
        if (out < 0) out = nul;
        if (out >= 0) { dup2(out, 1); dup2(out, 2); }
        if (sv[1] == 3 ? fcntl(3, F_SETFD, 0) < 0 : dup2(sv[1], 3) < 0) _exit(127);
        for (int fd = 4; fd < 1024; fd++) close(fd);
        execve(g_view, argv, env);
        _exit(127);
    }
    close(sv[1]);
    if (pid < 0) { close(sv[0]); return -1; }
    waitpid(pid, NULL, 0);
    pthread_mutex_lock(&g_conv_lock);
    g_conv_fd = sv[0];
    pthread_mutex_unlock(&g_conv_lock);
    return 0;
}

static void convert_step(void)
{
    const long long now = conv_mono_ms();
    struct stat st;
    const int card = stat(TG_PATH_SD_ANALOG_DIR, &st) == 0 && S_ISDIR(st.st_mode);
    const int quiet = record_quiet(), flying = stock_ui_flying(), held = leased(), blocked = !quiet || flying || !card || held;
    if (!quiet || (card && !CV.card)) CV.maybe = 1;
    if (!quiet) { CV.abnormal = 0; CV.full_free = 0; }        /* a new take: try again */
    CV.card = card;
    const long long hold = atomic_load(&g_conv_hold);
    if (blocked) CV.clear_since = now;
    if (hold > CV.clear_since) CV.clear_since = hold;
    if (g_conv_fd >= 0) convert_read(now);
    const int running = g_conv_fd >= 0;
    CV.view.why = !quiet ? "recording" : flying ? "O4 armed" : held ? "radio held" : !card ? "no card" : NULL;
    if (running && convert_silent(now)) {
        TG_LOG(H, TG_WARN, "converter: nothing heard for %d s, killed", TG_LIMIT_ANALOG_CONVERT_SILENT_S);
        CV.killed = KILLED_SILENT;
        kill((pid_t)CV.pid, SIGKILL);
    }
    const int paced = convert_paced(service_runs());
    if (running && !blocked && CV.paced != paced) {
        CV.paced = paced;
        convert_send(paced ? 'P' : 'U');
    }
    switch (convert_decide(running, CV.maybe, convert_held(CV.full_free ? card_free() : 0), blocked, now, CV.clear_since, CV.retry_at)) {
    case C_START:
        CV.code = 4;
        CV.heard = now;
        CV.full = CV.encoder = CV.given_up = 0;
        CV.paced = -1;
        CV.view = (conv_view_t){ .state = CV.view.state == CV_WAIT ? CV_WAIT : CV_NONE, .percent = 0 };
        if (convert_start(keep_raw()) == 0)
            TG_LOG(H, TG_INFO, "converter started");
        break;
    case C_STOP:
        if (CV.stop_at && now - CV.stop_at > TG_LIMIT_ANALOG_REC_AVC_STOP_MS && CV.pid > 0 && CV.killed == KILLED_NOT) {
            CV.killed = KILLED_STOP;
            kill((pid_t)CV.pid, SIGKILL);
        }
        if (!CV.stop_at) { convert_send('S'); CV.stop_at = now; }
        break;
    case C_NOTHING:
        break;
    }
}

static void home_step(void)
{
    static char conf[8192], status[512], last[TG_HOME_STATUS_MAX], last_key[TG_HOME_STATUS_MAX];
    static long long written;
    static int seen, failed;
    char text[TG_HOME_STATUS_MAX], key[TG_HOME_STATUS_MAX];
    if (!*g_home) return;
    const int running = service_runs();
    if (read_file(g_conf, conf, sizeof conf) < 0) conf[0] = 0;
    if (read_file(g_status, status, sizeof status) < 0) status[0] = 0;
    if (running) { seen = 1; failed = 0; }
    else if (seen) { seen = 0; failed = !strncmp(status, "state=failed\n", 13); }
    conv_view_t still = CV.view;
    still.percent = 0;
    /* run/ is on flash: progress alone rewrites it at most every analog_convert_status_s */
    const long long now = conv_mono_ms();
    if (home_text(text, sizeof text, (long)getpid(), conf, running ? status : "", running, g_coming > 0,
                  stock_ui_flying(), failed, &CV.view) < 0 || !strcmp(text, last)) return;
    home_text(key, sizeof key, (long)getpid(), conf, running ? status : "", running, g_coming > 0, stock_ui_flying(), failed, &still);
    if (!strcmp(key, last_key) && now - written < TG_LIMIT_ANALOG_CONVERT_STATUS_S * 1000LL) return;
    if (tg_status_store(g_home, text) == 0) {
        snprintf(last, sizeof last, "%s", text);
        snprintf(last_key, sizeof last_key, "%s", key);
        written = now;
    }
}

static int was_analog(econf_t *c)
{
    static char conf[8192];
    if (read_file(g_conf, conf, sizeof conf) < 0) conf[0] = 0;
    conf_load(c, conf);
    return c->mode && c->locked && c->freq;
}

/* Commands from before this UI are stale unless a service still works on them;
 * the goggles come up analog again when that is how they were left. */
static void service_resume(void)
{
    char line[64];
    econf_t c;
    if (service_runs()) return;
    unlink(g_cmd);
    if (!was_analog(&c)) return;
    tune_cmd(line, sizeof line, &c);
    if (cmd_append(g_cmd, line) == 0) TG_LOG(H, TG_INFO, "analog was on last: %s", line);
}

/* For the channel list and the service, which are other processes */
static void flying_step(void)
{
    static int was;
    const int now = stock_ui_flying();
    if (now == was) return;
    if (now) {
        const int fd = open(g_flying, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) return;         /* again in the next round */
        close(fd);
    } else unlink(g_flying);
    TG_LOG(H, TG_INFO, "the O4 aircraft is %s", now ? "armed: analog is refused" : "disarmed");
    was = now;
}

static void *worker(void *arg)
{
    econf_t c;
    (void)arg;
    if (was_analog(&c)) g_coming = (START_AFTER_S + 5) * 1000 / POLL_MS;
    /* The stock service starts the radio itself at this time; taking it away
     * in the middle only costs another start, but there is no hurry either. */
    for (int i = 0; i < START_AFTER_S * 4; i++) {
        stock_ui_step();    /* the service outlives a restart of the UI */
        flying_step();
        home_step();
        usleep(POLL_MS * 1000);
    }
    service_resume();
    for (;;) {
        flying_step();
        leave_step();
        entry_step();
        service_step();
        stock_ui_step();
        convert_step();
        home_step();
        usleep(POLL_MS * 1000);
    }
    return NULL;
}

static void entry_run_paths(const tg_host *host, const char *fallback)
{
    char run[200];
    const int have_run = host->path(TG_PATH_KIND_RUN, NULL, run, sizeof run) > 0;
    if (have_run) snprintf(g_home, sizeof g_home, "%s/" TG_HOME_STATUS, run);
    snprintf(g_out, sizeof g_out, "%s/service.log", have_run ? run : fallback);
}

int analog_entry_start(const tg_host *host)
{
    H = host;
    snprintf(g_dir, sizeof g_dir, "%s", TG_PATH_ANALOG_DIR);
    snprintf(g_cmd, sizeof g_cmd, "%s/analog.cmd", g_dir);
    snprintf(g_conf, sizeof g_conf, "%s/analog.conf", g_dir);
    snprintf(g_status, sizeof g_status, "%s/analog.status", g_dir);
    snprintf(g_enter, sizeof g_enter, "%s/analog-enter", g_dir);
    snprintf(g_menu, sizeof g_menu, "%s/menu.cmd", g_dir);
    snprintf(g_leave, sizeof g_leave, "%s/analog-leave", g_dir);
    snprintf(g_launch, sizeof g_launch, "%s/%s", TG_PATH_RUN, TG_FILE_LAUNCH);
    snprintf(g_lock, sizeof g_lock, "%s/service.lock", g_dir);      /* view/service.h */
    snprintf(g_radio, sizeof g_radio, "%s/radio", g_dir);
    snprintf(g_hold, sizeof g_hold, "%s/" TG_FILE_ANALOG_HOLD_LOCK, g_dir);
    snprintf(g_conv_lockfile, sizeof g_conv_lockfile, "%s/convert.lock", g_dir);
    entry_run_paths(H, g_dir);
    char files[200];
    H->path(TG_PATH_KIND_FILES, NULL, files, sizeof files);
    snprintf(g_view, sizeof g_view, "%s/bin/analog_view", files);
    snprintf(g_hook, sizeof g_hook, "%s/assets/radio_hook.bin", files);
    snprintf(g_flying, sizeof g_flying, "%s/" FILES_FLYING, g_dir);
    unlink(g_flying);
    unlink(g_leave);      /* a marker from a UI that died unclaimed is stale */
    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&th, &a, worker, NULL);
    pthread_attr_destroy(&a);
    return r == 0 ? 0 : -1;
}

#ifdef TG_ANALOG_TEST
/* The host test drives decide() and the formatting helpers directly. */
void test_no_signal(const char *status, char *out, size_t n) { no_signal(status, out, n); }
entry_act_t test_decide(const char *conf, int flying, long age) { return decide(conf, flying, age); }
service_act_t test_service(const char *cmds, int ours, int flying, const char *conf) { char l[96]; last_line(cmds, l, sizeof l); return decide_service(l, ours, flying, conf); }
int test_wants_screen(const char *cmds, int ours, const char *conf) { char l[96]; last_line(cmds, l, sizeof l); return wants_screen(decide_service(l, ours, 0, conf), l); }
int test_works(const char *status) { return works(status); }
int test_set_mode(const char *path, const char *value) { return conf_set_mode(path, value); }
void test_tune_cmd(char *out, size_t n, const char *conf) { econf_t c; conf_load(&c, conf); tune_cmd(out, n, &c); }
int test_home(char *out, size_t n, const char *conf, const char *status, int running, int coming, int flying, int failed) { return home_text(out, n, 7, conf, status, running, coming, flying, failed, NULL); }
int test_home_conv(char *out, size_t n, const char *status, const conv_view_t *cv) { return home_text(out, n, 7, "", status, 1, 0, 0, 0, cv); }
conv_act_t test_convert(int running, int maybe, int blocked, long long now, long long clear, long long retry) { return convert_decide(running, maybe, 0, blocked, now, clear, retry); }
conv_act_t test_convert_held(int held) { return convert_decide(0, 1, held, 0, 10000, 0, 0); }
void test_convert_gone(int code, int killed) { CV.code = code; CV.killed = killed; g_conv_fd = -1; convert_gone(0); }
int test_convert_silent(long pid, long long heard, long long now) { CV.pid = pid; CV.heard = heard; CV.killed = KILLED_NOT; return convert_silent(now); }
int test_convert_paced(int viewing) { return convert_paced(viewing); }
int test_convert_full(unsigned long long full_free, unsigned long long free_now) { CV.full_free = full_free; return convert_held(free_now); }
void test_convert_line(const char *l) { convert_line(l); }
void test_convert_read(int fd) { g_conv_fd = fd; convert_read(0); }
int test_keep_raw(void) { return keep_raw(); }
#endif
