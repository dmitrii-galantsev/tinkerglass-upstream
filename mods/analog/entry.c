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
 *   nothing remembered     open the channel matrix right away (no forced scan)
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
#include <linux/input.h>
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
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "files_lock.h"
#include "coord.h"
#include "tg.h"
#include "tg_request.h"
#include "tg_status.h"
#include "entry.h"
#include "idle.h"
#include "record.h"
#include "see_through.h"
#include "stock_ui.h"
#include "tg_analog_contract.h"

#define ENTER_FRESH_MS 5000
#define POLL_MS 250
#define START_AFTER_S 5

/* Standard 5.8 GHz band letters (channels.c has the full table). */
static const char *const BANDS[11] = { "A","B","E","F","R","L","D","U","O","H","X" };

/* ---- the decision, over the files' contents (host-tested) --------------- */

typedef enum { E_NOTHING = 0, E_TUNE, E_LIST } entry_act_t;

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

/* An armed O4 aircraft first. "Already analog" is the conf's mode: the radio's status has
 * no mode key, so
 * the conf is the UI's own record of what it switched. A remembered
 * channel on a digital conf is tuned at once. While idle no picture is running: ANALOG tunes the
 * remembered channel again, or opens the channel matrix when none is remembered. */
static entry_act_t decide_ex(const char *conf, int flying, long enter_age_ms, int idle)
{
    if (enter_age_ms < 0 || enter_age_ms > ENTER_FRESH_MS) return E_NOTHING;
    if (flying) return E_NOTHING;
    econf_t c;
    conf_load(&c, conf);
    if (idle) return c.locked && c.freq >= 5470 && c.freq <= 5969 ? E_TUNE : E_LIST;
    if (c.mode) return E_LIST;
    if (c.locked) return E_TUNE;
    return E_LIST;
}

/* What the service is needed for, when none runs. `last`: the last command
 * waiting (or ""), `ours`: a service took the radio in this boot and is gone. */
typedef enum { S_NOTHING = 0, S_START, S_DROP } service_act_t;

static service_act_t decide_service(const char *last, int ours, int flying)
{
    if (ours && flying) return last[0] ? S_DROP : S_NOTHING;        /* a load failed and an aircraft has the radio: later */
    if (!strncmp(last, "set-mode digital", 16) && !ours) return S_DROP;   /* it is digital */
    return last[0] || ours ? S_START : S_NOTHING;
}

/* The service will want the screen: for a picture, or a search that ends in one. Not to put the radio back, nor to
 * hold it for another mod, which has the screen */
static int wants_screen(service_act_t act, const char *last)
{
    return act == S_START && last[0] && strncmp(last, "set-mode digital", 16) && strncmp(last, "hold ", 5);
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
 * self: the writer's lines (tg_status_self); running: the service holds its lock; coming: analog was on last and
 * the service is not up yet; failed: the service this UI saw gave up; idle: the no-signal idle state; cv: the
 * converter, NULL for none. */
static int home_text(char *out, size_t n, const char *self, const char *conf, const char *status, int running, int coming,
                     int flying, int failed, int idle, const conv_view_t *cv)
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
    if (idle && !running) {
        tone = BLUE; value = "Idle"; shortv = "Idle";
        if (c.freq) snprintf(detail, sizeof detail, "No signal  \xc2\xb7  %s", chan);
        else snprintf(detail, sizeof detail, "No signal");
    } else if (!running && !coming) {
        if (failed) { tone = RED; value = "Failed"; shortv = "Failed"; snprintf(detail, sizeof detail, "Check radio recovery"); }
    } else if (!running || !strncmp(status, "state=starting\n", 15)) {
        tone = AMBER; value = "Starting\xe2\x80\xa6"; shortv = "Starting";
        snprintf(detail, sizeof detail, "%s", chan);
    } else if (!strncmp(status, "state=searching\n", 16)) {
        tone = AMBER; value = "Searching"; shortv = "Search";
        snprintf(detail, sizeof detail, "%s", c.scan_bands ? "Common bands" : "All channels");
    } else if (!strncmp(status, "state=live\n", 11)) {
        tone = AMBER; value = "Live Spectrum"; shortv = "Live";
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
    const int k = snprintf(out, n, "%stone=%s\nvalue=%s\ndetail=%s\nshort=%s\n%s%s%spill=picture %s -\npill=%s\n", self,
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
static int launch_app(const char *prefix, const char *args, uint64_t revision)
{
    char line[128], path[TG_REQUEST_PATH];
    int len = snprintf(line, sizeof line, "analog %s %" PRIu64 "\n", args, revision);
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
static char g_flying[192], g_idle_path[192];
static char g_lock[192], g_hold[192], g_radio[192], g_view[300], g_out[300], g_home[300];
#ifdef TG_HOST
static char g_hook[300];
#endif
#if defined(TG_HOST) || defined(ANALOG_TEST_SESSION)
#define GUARD_PATH "radio.guard"
#else
#define GUARD_PATH TG_PATH_ANALOG_GUARD
#endif
static long long conv_mono_ms(void);
static int g_control = -1, g_data = -1, g_block_convert, g_recovery;
static analog_guard g_guard;

static int g_idle, g_idle_stopping, g_coming, g_picture_popup;
static long long g_idle_stop_at;
static idle_timer_t g_idle_timer;

static int idle_ui_active(void) { return g_idle && !g_idle_stopping; }

static int idle_timeout_s(void)
{
    const int dflt = TG_LIMIT_ANALOG_IDLE_TIMEOUT_DEFAULT_S, max = TG_LIMIT_ANALOG_IDLE_TIMEOUT_MAX_S;
    if (!H) return dflt;
    char v[16];
    if (H->cfg_get(NULL, "idle_timeout_s", v, sizeof v) <= 0) return dflt;
    return idle_timeout_parse(v, dflt, max);
}

static void idle_message(const char *conf_path, char *out, size_t n)
{
    static char conf[8192];
    econf_t c = { .band = 4 };
    if (read_file(conf_path, conf, sizeof conf) > 0) conf_load(&c, conf);
    char chan[32] = "";
    if (c.freq) snprintf(chan, sizeof chan, " on %s%d (%d MHz)", BANDS[c.band], c.channel + 1, c.freq);
    snprintf(out, n, "No video signal%s. Select Analog again to wake", chan);
}

static void idle_clear(const char *why)
{
    const int was = g_idle;
    unlink(g_idle_path);
    g_idle = 0;
    g_idle_stopping = 0;
    g_idle_timer.since = 0;
    if (was) TG_LOG(H, TG_INFO, "idle: ended (%s)", why);
}

static int idle_enter(int timeout_s)
{
    static const char mark[] = "no-signal\n";
    if (files_replace(g_idle_path, mark, sizeof mark - 1) != 0) {
        TG_LOG(H, TG_WARN, "idle: cannot write %s: %s", g_idle_path, strerror(errno));
        return 0;
    }
    if (cmd_append(g_cmd, "set-mode digital") != 0) {
        unlink(g_idle_path);
        TG_LOG(H, TG_WARN, "idle: cannot stop the picture: %s", strerror(errno));
        return 0;
    }
    g_idle = 1;
    g_idle_stopping = 1;
    g_idle_stop_at = conv_mono_ms();
    g_idle_timer.since = 0;
    TG_LOG(H, TG_INFO, "idle: no signal for %d s: picture stopped, radio back to stock", timeout_s);
    return 1;
}

/* One consumed press. Returns 0 on a clean decision, -1 when nothing should
 * happen (the files are consumed either way: a press is a press). */
static int entry_step(uint64_t revision)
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
    const int idle = idle_ui_active();
    econf_t c;
    conf_load(&c, conf);
    switch (decide_ex(conf, flying, age, idle)) {
    case E_NOTHING:
        if (age >= 0 && age <= ENTER_FRESH_MS && flying)
            TG_LOG(H, TG_INFO, "entry refused: armed");
        else
            TG_LOG(H, TG_INFO, "entry ignored: analog-enter %s",
                   age >= 0 ? "stale" : "missing");
        return -1;
    case E_TUNE:
        return launch_app(g_launch, "--remember", revision);
    case E_LIST:
        if (launch_app(g_launch, "--aircraft", revision) == 0) {
            if (idle) { idle_clear("ANALOG chosen"); g_coming = 12; }
            TG_LOG(H, TG_INFO, "entry: %s, the channel list", c.mode ? "already analog" : "first entry");
            return 0;
        }
        TG_LOG(H, TG_WARN, "entry: the launch request could not be written");
        return -1;
    }
    return -1;
}

static void leave_step(void)
{
    if (access(g_leave, F_OK) != 0) return;
    if (g_idle || access(g_idle_path, F_OK) == 0) idle_clear("an aircraft was chosen");
    g_coming = 0;
    if (conf_set_mode(g_conf, "0") == 0)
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

static int clean_env(char **env, int max)
{
    extern char **environ;
    int n = 0;
    for (int i = 0; environ[i] && n < max - 1; i++)
        if (strncmp(environ[i], "LD_PRELOAD=", 11) && strncmp(environ[i], "TG_", 3)) env[n++] = environ[i];
    env[n] = NULL;
    return n;
}

static void service_start(void)
{
    static char *env[256];
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sv)) return;
    if (send(sv[0], &g_guard, sizeof g_guard, MSG_NOSIGNAL) != sizeof g_guard) {
        close(sv[0]); close(sv[1]); return;
    }
    clean_env(env, 256);
    char *argv[] = { g_view, (char *)"serve",
#ifdef TG_HOST
                     g_hook,
#endif
                     NULL };
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        if (dup2(sv[1], 3) < 0 || fcntl(3, F_SETFD, 0)) _exit(127);
        int nul = open("/dev/null", O_RDWR), out = open(g_out, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (nul >= 0) dup2(nul, 0);
        if (out < 0) out = nul;
        if (out >= 0) { dup2(out, 1); dup2(out, 2); }
        for (int fd = 4; fd < 1024; fd++) close(fd);
        execve(g_view, argv, env);
        _exit(127);
    }
    close(sv[1]);
    if (g_control >= 0) close(g_control);
    g_control = sv[0];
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
    return  !strncmp(status, "state=viewing\n", 14) || !strncmp(status, "state=searched\n", 15) ||
           !strncmp(status, "state=holding\n", 14) || !strncmp(status, "state=live\n", 11);
}

static int status_changed(const char *path, const struct stat *before)
{
    struct stat now;
    if (stat(path, &now) != 0) return 0;
    return now.st_ino != before->st_ino || now.st_size != before->st_size ||
           now.st_mtim.tv_sec != before->st_mtim.tv_sec || now.st_mtim.tv_nsec != before->st_mtim.tv_nsec;
}

static int clean_exit_ack(const char *status, int changed)
{
    return changed && (works(status) || !strncmp(status, "state=digital\n", 14));
}

static void service_step(void)
{
    static char text[65536], status[512];
    static int quiet, starts, have_st;
    static struct stat started_st;
    char last[96], boot[64], mark[64];
    if (quiet > 0) { quiet--; return; }
    if (starts && !service_runs() && have_st && status_changed(g_status, &started_st) &&
        read_file(g_status, status, sizeof status) > 0 && clean_exit_ack(status, 1)) {
        starts = 0;
        have_st = 0;
    }
    int cmd = read_file(g_cmd, text, sizeof text) > 0;
    int ours = read_file(g_radio, mark, sizeof mark) > 0 &&
               read_file("/proc/sys/kernel/random/boot_id", boot, sizeof boot) > 0 && !strcmp(mark, boot);
    if (g_idle && ours && !cmd) {         /* killed on the way into idle: put the radio back, never resume */
        if (cmd_append(g_cmd, "set-mode digital") != 0) return;
        g_idle_stopping = 1;
        g_idle_stop_at = conv_mono_ms();
        cmd = read_file(g_cmd, text, sizeof text) > 0;
    }
    if (!cmd && !ours) return;
    if (service_runs()) {
        if (starts && read_file(g_status, status, sizeof status) > 0 && works(status)) {
            starts = 0;
            have_st = 0;
        }
        return;
    }
    last_line(cmd ? text : "", last, sizeof last);
    if (g_recovery && !ours) return;
    service_act_t act = decide_service(last, ours, stock_ui_flying());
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
    const int clear = !ours && wants_screen(act, last) ? see_through_clear() : SEE_THROUGH_GO;
    if (clear == SEE_THROUGH_WAIT) return;
    if (clear == SEE_THROUGH_REFUSE) {
        refuse_start(last, ours);
        return;
    }
    if (++starts > STARTS_MAX) {
        if (starts == STARTS_MAX + 1) TG_LOG(H, TG_ERROR, "the radio's service does not stay; no more starts");
        return;
    }
    if (stat(g_status, &started_st) != 0) memset(&started_st, 0, sizeof started_st);
    have_st = 1;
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
    snprintf(out, n, "No video signal on %.*s (%d MHz). Check the video transmitter or select another channel in More > tinkerglass > Mods > Analog FPV",
             ch ? (int)strcspn(ch, "\n") : 0, ch ? ch : "", kv_int(status, "freq_mhz", 0));
}

static void stock_ui_step(void)
{
    char status[512], msg[STOCK_UI_MESSAGE] = "";
    int on = service_runs(), connecting = !on, have = 0, battery = 0;
    const int held = leased(), idle = idle_ui_active();
    const int coming = !on && g_coming > 0;
    if (on) g_coming = 0;
    if (on && read_file(g_status, status, sizeof status) > 0) {
        if (!g_picture_popup) no_signal(status, msg, sizeof msg);
        connecting = !strncmp(status, "state=starting\n", 15);
        battery = kv_int(status, "hud_battery", 0);
        have = 1;
    }
    if (g_coming > 0) g_coming--;
    if (idle) {
        idle_message(g_conf, msg, sizeof msg);
        connecting = 0;
        battery = 0;
        have = 0;
    }
    stock_ui_idle(idle);
    stock_ui_set(on || coming || idle, connecting, battery, msg);
    record_lease(held);
    record_suspend(g_idle);
    record_step(on && !held && !idle, have && !idle ? status : NULL);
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
    const int quiet = record_quiet(), flying = stock_ui_flying(), held = leased() || g_block_convert, idle = g_idle;
    const int blocked = !quiet || flying || !card || held || idle;
    if (!quiet || (card && !CV.card)) CV.maybe = 1;
    if (!quiet) { CV.abnormal = 0; CV.full_free = 0; }        /* a new take: try again */
    CV.card = card;
    const long long hold = atomic_load(&g_conv_hold);
    if (blocked) CV.clear_since = now;
    if (hold > CV.clear_since) CV.clear_since = hold;
    if (g_conv_fd >= 0) convert_read(now);
    const int running = g_conv_fd >= 0;
    CV.view.why = !quiet ? "recording" : flying ? "O4 armed" : held ? "radio held" : idle ? "analog idle" : !card ? "no card" : NULL;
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

static int convert_active(void) { return g_conv_fd >= 0 || CV.pid > 0 || CV.view.state == CV_RUN; }

static void idle_step(void)
{
    const long long now = conv_mono_ms();
    if (g_idle) {
        if (g_idle_stopping) {
            if (!service_runs()) g_idle_stopping = 0;
            else if (now - g_idle_stop_at > 3000) {
                g_idle_stop_at = now;
                if (cmd_append(g_cmd, "set-mode digital") != 0) {}
            }
        } else if (service_runs()) {
            idle_clear("the service started");
            g_coming = 8;
        }
        return;
    }
    if (!service_runs()) { g_idle_timer.since = 0; return; }
    struct stat cmd_st;
    if (stat(g_cmd, &cmd_st) == 0 && cmd_st.st_size > 0) { g_idle_timer.since = 0; return; }   /* a tune/search is pending */
    char status[512];
    if (read_file(g_status, status, sizeof status) < 0) { g_idle_timer.since = 0; return; }
    const int no_signal = idle_no_signal(status);
    const int timeout_s = idle_timeout_s();
    const int blocked = leased() || stock_ui_flying() || access(g_flying, F_OK) == 0 ||
                        record_runs() || record_requested() || convert_active();
    if (idle_due(&g_idle_timer, timeout_s, TG_LIMIT_ANALOG_IDLE_CONFIRM_S, no_signal, blocked, now)) {
        if (idle_enter(timeout_s)) g_idle_timer.since = 0;
    }
}

static void home_step(void)
{
    static char conf[8192], status[512], last[TG_HOME_STATUS_MAX], last_key[TG_HOME_STATUS_MAX], self[64];
    static long long written;
    static int seen, failed;
    char text[TG_HOME_STATUS_MAX], key[TG_HOME_STATUS_MAX];
    if (!*g_home) return;
    if (!*self) tg_status_self(self, sizeof self);
    const int running = service_runs();
    if (read_file(g_conf, conf, sizeof conf) < 0) conf[0] = 0;
    if (read_file(g_status, status, sizeof status) < 0) status[0] = 0;
    if (running) { seen = 1; failed = 0; }
    else if (seen) { seen = 0; failed = !strncmp(status, "state=failed\n", 13); }
    if (g_recovery) failed = 1;
    conv_view_t still = CV.view;
    still.percent = 0;
    const int idle = idle_ui_active();
    /* run/ is on flash: progress alone rewrites it at most every analog_convert_status_s */
    const long long now = conv_mono_ms();
    if (home_text(text, sizeof text, self, conf, running ? status : "", running, g_coming > 0,
                  stock_ui_flying(), failed, idle, &CV.view) < 0 || !strcmp(text, last)) return;
    home_text(key, sizeof key, self, conf, running ? status : "", running, g_coming > 0, stock_ui_flying(), failed, idle, &still);
    if (!strcmp(key, last_key) && now - written < TG_LIMIT_ANALOG_CONVERT_STATUS_S * 1000LL) return;
    if (tg_status_store(g_home, text) == 0) {
        snprintf(last, sizeof last, "%s", text);
        snprintf(last_key, sizeof last_key, "%s", key);
        written = now;
    }
}

static void yield_if_closed(tg_rc_state *s, int leaving)
{
    if (s->owner || !stock_ui_closed() || !record_restored() || convert_active()) return;
    int ui = analog_ui_lock(g_dir);
    if (ui < 0) return;
    int service = open(g_lock, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (service >= 0 && !flock(service, LOCK_EX | LOCK_NB)) {
        int lock = files_lock(g_cmd);
        if (lock >= 0) {
            if (leaving) unlink(g_cmd);
            if (files_missing(g_cmd) && (files_missing(g_conf) || !files_mode_locked(g_conf, 0, 0)))
                tg_rc_update(g_data, s, TG_RC_YIELD, TG_RC_ANALOG, s->grant);
            close(lock);
        }
    }
    if (service >= 0) close(service);
    close(ui);
}

static int publish_guard(const analog_guard *g)
{
    char line[64];
    int safe = g->quiet && analog_fresh(g->sampled) && !stock_ui_flying();
    int n = snprintf(line, sizeof line, "%" PRIu64 " %" PRIu64 " %d\n", g->grant, g->sampled, safe);
    const char *tmp = GUARD_PATH ".tmp";
    if (unlink(tmp) && errno != ENOENT) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    int ok = n > 0 && (size_t)n < sizeof line && write(fd, line, n) == n;
    if (!close(fd) && ok && !rename(tmp, GUARD_PATH)) return 0;
    unlink(tmp);
    return -1;
}

static void coordinate(void)
{
    static uint64_t departing, digital_ticket;
    tg_rc_state s;
    int digital = !files_missing(g_leave);
    g_picture_popup = 0;
    if (g_data < 0) g_data = analog_data(TG_PATH_DATA);
    if (g_data < 0 || tg_rc_read(g_data, &s)) {
        unlink(GUARD_PATH);
        g_block_convert = 1;
        stock_ui_radio_state(1, 0);
        if (service_runs()) record_freeze(1);
        return;
    }
    int ours = s.front == TG_RC_ANALOG, live = tg_rc_live(&s);
    if (!ours) unlink(GUARD_PATH);
    int running = service_runs();
    g_recovery = s.owner == TG_RC_ANALOG && !running;
    stock_ui_radio_state(s.front || s.ticket || s.owner, ours && live && !s.ticket && !s.draining ? s.grant : 0);
    g_block_convert = !live || s.draining || s.ticket || (s.front && !ours) || g_recovery || digital;
    if (digital) {
        unlink(g_menu);
        unlink(g_enter);
        if (s.ticket && (s.ticket != digital_ticket || !s.front)) {
            tg_rc_update(g_data, &s, TG_RC_CANCEL, s.target, s.ticket);
            if (!ours) return;
        }
        if (!ours && s.front && !s.ticket && live && !s.draining && !tg_rc_update(g_data, &s, TG_RC_REQUEST, TG_RC_ANALOG, 0))
            digital_ticket = s.ticket;
        if (!s.front && !s.ticket) {
            leave_step();
            unlink(g_leave);
        }
    } else if (live && !s.draining && !s.ticket && !g_recovery) entry_step(s.revision);
    else { unlink(g_menu); unlink(g_enter); }
    if (!ours) {
        record_freeze(s.ticket || s.draining || digital);
        return;
    }
    uint64_t sampled = stock_ui_sample();
    const int fresh = analog_fresh(sampled);
    const int waiting = !fresh && running && sampled && s.owner == TG_RC_ANALOG;
    int leaving = departing == s.grant || digital || !live || s.draining || g_recovery ||
                  (!fresh && !waiting && (running || !files_missing(g_cmd)));
    if (waiting) g_block_convert = 1;
    int ui = analog_ui_open(g_dir);
    int popup = ui >= 0 && flock(ui, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK;
    g_picture_popup = popup && !flock(ui, LOCK_SH | LOCK_NB);
    char state[512];
    int viewing = running && read_file(g_status, state, sizeof state) > 0 && !strncmp(state, "state=viewing\n", 14);
    int quiet = record_freeze(leaving || waiting || s.ticket || !viewing || popup || !files_missing(g_cmd));
    if (popup && analog_ui_reply(ui, s.grant, analog_fresh(sampled) ? sampled : 0, !leaving && !s.ticket && quiet) && !quiet)
        stock_ui_refuse_later("Stop recording first");
    if (ui >= 0) close(ui);
    if (s.ticket && !quiet && !leaving) {
        if (!tg_rc_update(g_data, &s, TG_RC_CANCEL, s.target, s.ticket))
            stock_ui_refuse_later("Stop recording first");
    } else if (s.ticket) leaving = 1;
    if (leaving) {
        departing = s.grant;
        g_block_convert = 1;
        g_coming = 0;
        if (g_idle) idle_clear("radio release");
    }
    g_guard = (analog_guard){ .grant = s.grant, .sampled = sampled, .quiet = quiet,
                              .leaving = leaving, .release_ticket = leaving ? s.ticket : 0 };
    if (publish_guard(&g_guard)) {
        unlink(GUARD_PATH);
        g_guard.sampled = 0;
    }
    if (g_control >= 0 && send(g_control, &g_guard, sizeof g_guard, MSG_NOSIGNAL) < 0 && errno != EAGAIN && errno != EINTR) {
        close(g_control);
        g_control = -1;
        if (read_file(g_status, state, sizeof state) > 0 && !strncmp(state, "state=unavailable\n", 18))
            stock_ui_refuse_later("Analog unavailable: radio manager missing");
    }
    if (quiet && analog_fresh(g_guard.sampled) && ((g_recovery && !s.recovering && (live || s.draining)) || (!leaving && !s.ticket))) service_step();
    if (!running && !g_recovery && !g_idle && quiet) yield_if_closed(&s, leaving);
    if (!leaving && !waiting && !s.ticket && live && quiet) idle_step();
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
    (void)arg;
    unlink(g_idle_path);
    if (!service_runs()) {
        unlink(g_cmd);
        if (!files_missing(g_conf)) conf_set_mode(g_conf, "0");
    }
    /* The stock service starts the radio itself at this time; taking it away
     * in the middle only costs another start, but there is no hurry either. */
    for (int i = 0; i < START_AFTER_S * 4; i++) {
        if (g_idle_stopping && !service_runs()) g_idle_stopping = 0;
        stock_ui_step();    /* the service outlives a restart of the UI */
        flying_step();
        home_step();
        usleep(POLL_MS * 1000);
    }
    for (;;) {
        flying_step();
        coordinate();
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
    snprintf(g_leave, sizeof g_leave, "%s/" TG_FILE_ANALOG_LEAVE, g_dir);
    snprintf(g_launch, sizeof g_launch, "%s/%s", TG_PATH_RUN, TG_FILE_LAUNCH);
    snprintf(g_lock, sizeof g_lock, "%s/service.lock", g_dir);      /* view/service.h */
    snprintf(g_radio, sizeof g_radio, "%s/radio", g_dir);
    snprintf(g_hold, sizeof g_hold, "%s/" TG_FILE_ANALOG_HOLD_LOCK, g_dir);
    snprintf(g_conv_lockfile, sizeof g_conv_lockfile, "%s/convert.lock", g_dir);
    entry_run_paths(H, g_dir);
    char files[200];
    H->path(TG_PATH_KIND_FILES, NULL, files, sizeof files);
    snprintf(g_view, sizeof g_view, "%s/bin/analog_view", files);
    unlink(GUARD_PATH);
    snprintf(g_flying, sizeof g_flying, "%s/" FILES_FLYING, g_dir);
    snprintf(g_idle_path, sizeof g_idle_path, "%s/" TG_FILE_ANALOG_IDLE, g_dir);
    unlink(g_flying);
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
entry_act_t test_decide(const char *conf, int flying, long age) { return decide_ex(conf, flying, age, 0); }
service_act_t test_service(const char *cmds, int ours, int flying, const char *conf) { char l[96]; last_line(cmds, l, sizeof l); return decide_service(l, ours, flying); }
int test_wants_screen(const char *cmds, int ours, const char *conf) { char l[96]; last_line(cmds, l, sizeof l); return wants_screen(decide_service(l, ours, 0), l); }
int test_works(const char *status) { return works(status); }
int test_clean_exit_ack(const char *status, int changed) { return clean_exit_ack(status, changed); }
int test_set_mode(const char *path, const char *value) { return conf_set_mode(path, value); }
int test_home(char *out, size_t n, const char *conf, const char *status, int running, int coming, int flying, int failed) { return home_text(out, n, "pid=7\nstart=9\n", conf, status, running, coming, flying, failed, 0, NULL); }
int test_home_idle(char *out, size_t n, const char *conf, int idle) { return home_text(out, n, "pid=7\nstart=9\n", conf, "", 0, 0, 0, 0, idle, NULL); }
int test_home_conv(char *out, size_t n, const char *status, const conv_view_t *cv) { return home_text(out, n, "pid=7\nstart=9\n", "", status, 1, 0, 0, 0, 0, cv); }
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
