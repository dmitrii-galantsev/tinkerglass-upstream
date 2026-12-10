/*
 * record — the goggles' recorder while the radio is analog (Goggles 3, fw 01.00.1600).
 *
 * DJI's media service encodes what the display shows (the display controller's write-back, 1080p at 30
 * frames a second) and writes the usual DJI_nnnn.MOV; it asks for no aircraft. Only the ways to it do: the
 * shortcut bar's Record (stock_ui.c) and the handler of the buttons, "sdr state is disconnected, override
 * this trigger". While analog, both lead here. The UI shows DJI's own REC sign with the time.
 *
 * The setting "recording" can leave DJI's recorder out: then the press records our own picture at the full field
 * rate (H.264 from the goggles' encoder, or raw fields), and the 30 fps clip of the panel is not made.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include "files_lock.h"
#include "tg_contract.h"

#include "entry.h"
#include "record.h"
#include "stock_ui.h"

enum { BY_QUICK_BAR = RECORD_BY_QUICK_BAR, BY_TOOL_BAR, BY_DEBUG_UI, BY_RC, BY_MOTOR_UP, BY_MOTOR_OFF };
enum { IDLE = 1, STARTING, RECORDING, STOPPING };       /* media_rec_record_status_e */

static const tg_host *H;
static struct { void *(*get)(void); int (*start)(void *), (*stop)(void *), (*state)(void *); } R;
static atomic_uint generation;
/* Our own take's request: "avc=1 <press>\n" or "raw=1 <press>\n", the press in CLOCK_MONOTONIC microseconds: the
 * writer keeps the fields before a press and starts with the one after it. It holds flock on the request while the
 * take runs and drains, and answers in byte 4: 2 once it has a field, 0 when it refused or ended. A '!' appended
 * asks it to stop. */
enum { MODE_DJI, MODE_AVC, MODE_RAW };
enum { ENDING = -1 };
static atomic_int own, confirmed, selected, radio_leased;
static atomic_llong since_ms = -1;      /* the press of our own take */
static int request_fd = -1;
static size_t request_len;

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Whole seconds of our own take at `now`, counted from the press, and how long until the next one; -1 without one */
int record_tick(long long now, long long *wait_ms) {
    const long long at = atomic_load(&since_ms);
    *wait_ms = 50;
    if (at < 0 || !atomic_load(&confirmed) || now < at) return -1;
    *wait_ms = 1000 - (now - at) % 1000;
    return (int)((now - at) / 1000);
}

int record_own_seconds(void) {
    long long wait;
    return record_tick(now_ms(), &wait);
}

/* As DJI's REC sign shows its time: minutes and seconds, hours in front from the first hour */
void record_clock(char *out, size_t n, int seconds) {
    if (seconds < 0) seconds = 0;
    if (seconds >= 3600) snprintf(out, n, "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60, seconds % 60);
    else snprintf(out, n, "%02d:%02d", seconds / 60, seconds % 60);
}

static int mode(void) {
    static const char *const names[] = { [MODE_DJI] = "DJI 30 fps", [MODE_AVC] = "H.264 full rate", [MODE_RAW] = "Raw full rate" };
    char value[24];
    if (!H || H->cfg_get(NULL, "recording", value, sizeof value) <= 0) return MODE_DJI;
    for (int m = MODE_AVC; m <= MODE_RAW; m++) if (!strcmp(value, names[m])) return m;
    return MODE_DJI;
}

static void changed(int running)
{
    unsigned before = atomic_load(&generation);
    while (!atomic_compare_exchange_weak(&generation, &before, ((before + 2) & ~1u) | (unsigned)running)) {}
}

int record_wanted(int trigger, int long_press, int running)
{
    if (long_press) return -1;          /* photo or video: there is only video */
    if (trigger == BY_MOTOR_UP || trigger == BY_MOTOR_OFF) return -1;   /* of no aircraft of ours */
    return !running;
}

static int state(void) { return R.get ? R.state(R.get()) : IDLE; }
int record_runs(void) { int s = state(); return (atomic_load(&own) > 0 && atomic_load(&confirmed)) || s == STARTING || s == RECORDING; }
int record_requested(void) { int s = state(); return atomic_load(&own) > 0 || s == STARTING || s == RECORDING; }
/* without DJI's recorder in sight, never quiet: the converter must not run beside a recording it cannot see */
int record_quiet(void) { return R.get && !atomic_load(&own) && state() == IDLE; }

int record_press(int trigger, int long_press)
{
    convert_hold();
    int was = atomic_load(&own);
    if (!stock_ui_analog() || (atomic_load(&radio_leased) && !was)) return was != 0;
    int s = state(), setting = atomic_load(&selected);
    if (was == ENDING) return 1;
    if (was || (s == IDLE && setting != MODE_DJI)) {
        const int want = record_wanted(trigger, long_press, was != 0);
        if (want < 0) return 1;
        const long long press = now_ms();
        if (!atomic_compare_exchange_strong(&own, &was, want ? 1 + setting : ENDING)) return 1;
        if (want) atomic_store(&since_ms, press);
        changed(want);
        TG_LOG(H, TG_INFO, "recording of our own: %s (trigger %d)", want ? "start" : "stop", trigger);
        return 1;
    }
    if (!R.get) return 0;
    if (s != IDLE && s != STARTING && s != RECORDING) return 1;
    int want = record_wanted(trigger, long_press, s == STARTING || s == RECORDING);
    if (want < 0) return 1;
    int r = want ? R.start(R.get()) : R.stop(R.get());
    if (r == 0) changed(want);
    TG_LOG(H, r ? TG_WARN : TG_INFO, "recording: %s (trigger %d, was %d): %d", want ? "start" : "stop", trigger, s, r);
    return 1;
}

/* GlassCoolie::handleRecordCaptureKeyEvent(bool, unsigned char) */
__attribute__((visibility("default")))
void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger)
{
    static void (*real)(void *, _Bool, unsigned char);
    if (!real) real = (void (*)(void *, _Bool, unsigned char))dlsym(RTLD_NEXT, "_ZN11GlassCoolie27handleRecordCaptureKeyEventEbh");
    if (!record_press(trigger, long_press) && real) real(self, long_press, trigger);
}

void record_lease(int held) { atomic_store(&radio_leased, held); }

void record_step(int analog)
{
    if (analog) atomic_store(&selected, mode());
    static unsigned handled = ~0u;
    unsigned take = atomic_load(&generation);
    if (!analog && (take & 1)) {
        if (!atomic_compare_exchange_strong(&generation, &take, take & ~1u)) return;
        take &= ~1u;
        const int ours = atomic_load(&own);
        if (ours > 0) atomic_store(&own, ENDING);
        if (!ours && record_runs()) TG_LOG(H, TG_INFO, "recording: stopped with analog: %d", R.stop(R.get()));
    }
    if (!(take & 1) && atomic_load(&own) == ENDING) {
        if (request_fd >= 0 && pwrite(request_fd, "!", 1, (off_t)request_len) != 1) return;
        if (request_fd >= 0 && flock(request_fd, LOCK_EX | LOCK_NB) < 0) return;
        if (unlink(TG_PATH_ANALOG_RECORD) < 0 && errno != ENOENT) return;
        if (request_fd >= 0) { close(request_fd); request_fd = -1; }
        atomic_store(&confirmed, 0);
        atomic_store(&since_ms, -1);
        atomic_store(&own, 0);
    }
    if (request_fd >= 0 && (take & 1) && atomic_load(&own) > 0) {
        char c = 0;
        if (pread(request_fd, &c, 1, 4) != 1 || c == '0') {
            int before = atomic_load(&own);
            if (before > 0 && atomic_compare_exchange_strong(&own, &before, ENDING)) changed(0);
            atomic_store(&confirmed, 0);
            return;
        }
        if (c == '2') atomic_store(&confirmed, 1);
    }
    if (handled == take) return;
    handled = take;
    static const char *const requests[] = { [MODE_DJI] = "fields", [MODE_AVC] = "avc", [MODE_RAW] = "raw" };
    const int ours = atomic_load(&own);
    if (ours == ENDING) return;
    char value[8];
    if (!(take & 1) || (!ours && (H->cfg_get(NULL, "record_fields", value, sizeof value) <= 0 || strcmp(value, "1")))) {
        unlink(TG_PATH_ANALOG_RECORD);
        return;
    }
    char request[48];
    const long long press = atomic_load(&since_ms);
    if (ours) snprintf(request, sizeof request, "%s=1 %lld\n", requests[ours - 1], press * 1000);
    else snprintf(request, sizeof request, "%s=1\n", requests[MODE_DJI]);
    request_len = strlen(request);
    if (files_replace(TG_PATH_ANALOG_RECORD, request, request_len) < 0 ||
        (ours && (request_fd = open(TG_PATH_ANALOG_RECORD, O_RDWR | O_CLOEXEC | O_NOFOLLOW)) < 0)) {
        unlink(TG_PATH_ANALOG_RECORD);
        if (ours) { atomic_store(&own, ENDING); changed(0); }
        TG_LOG(H, TG_WARN, "could not request full-rate recording");
    }
}

void record_start(const tg_host *host)
{
    H = host;
    atomic_store(&selected, mode());
    int fd = open(TG_PATH_ANALOG_RECORD, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        char line[8];
        if (read(fd, line, sizeof line) >= 6 && (!memcmp(line, "avc=", 4) || !memcmp(line, "raw=", 4))) {
            request_fd = fd;
            atomic_store(&own, ENDING);
        } else close(fd);
    }
    void *get = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11getInstanceEv");
    *(void **)&R.start = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11startRecordEv");
    *(void **)&R.stop = dlsym(RTLD_DEFAULT, "_ZN13RecordManager10stopRecordEv");
    *(void **)&R.state = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11getRecStateEv");
    if (get && R.start && R.stop && R.state) *(void **)&R.get = get;
    else TG_LOG(H, TG_WARN, "no recording while analog: missing symbols");
}
