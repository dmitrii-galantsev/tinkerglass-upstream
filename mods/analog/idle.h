/* idle — low-power idle after a no-signal timeout (entry.c).
 *
 * Pure helpers, so the host test drives the same parsing, detection, timer and wake-key rules as the
 * worker on the goggles. The action itself (marker file, set-mode digital, stock UI) is entry.c. */
#ifndef ANALOG_IDLE_H
#define ANALOG_IDLE_H

#include <linux/input.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* idle_timeout_s from mod.json's config: 0 disables idle mode; a missing, non-numeric or out-of-range
 * value is the default (the loader validates against mod.json too, this is for the file read here). */
static inline int idle_timeout_parse(const char *v, int dflt, int max)
{
    if (!v || !*v) return dflt;
    char *end = NULL;
    const long n = strtol(v, &end, 10);
    if (end == v || !end) return dflt;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (*end || n < 0 || n > max) return dflt;
    return (int)n;
}

static inline const char *idle_kv_find(const char *text, const char *key)
{
    const size_t n = strlen(key);
    for (const char *p = text; p && *p;) {
        const char *eol = strchr(p, '\n');
        const size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > n && !memcmp(p, key, n) && p[n] == '=') return p + n + 1;
        p = eol ? eol + 1 : NULL;
    }
    return NULL;
}

static inline int idle_kv_int(const char *text, const char *key, int dflt)
{
    const char *v = idle_kv_find(text, key);
    return v ? atoi(v) : dflt;
}

/* No picture on air: the same verdict as "No video signal" (view/video.h): state=viewing with both
 * link=0 (no clear fields and fewer than half of the lines' syncs on time) and video=0 (the notice's
 * two seconds). Missing keys mean not known: never idle on them. The recorded no-signal session
 * (analog-lowsignal-20261214) had state=viewing, link=0, video=0 throughout; a weak picture down to
 * -86 dB had lines on time and link=1. */
static inline int idle_no_signal(const char *status)
{
    if (!status || strncmp(status, "state=viewing\n", 14)) return 0;
    const char *link = idle_kv_find(status, "link"), *video = idle_kv_find(status, "video");
    return link && video && atoi(link) == 0 && atoi(video) == 0;
}

/* Monotonic no-signal timer. The timeout starts once the picture's own verdict is "no signal" (after
 * its ~2 s video hysteresis); a further confirm_s lets a returning picture's next status (written once
 * a second) cancel before idle. Any signal, blocker or timeout_s=0 resets the timer at once. */
typedef struct { long long since; } idle_timer_t;

static inline int idle_due(idle_timer_t *t, int timeout_s, int confirm_s, int no_signal, int blocked, long long now_ms)
{
    if (timeout_s <= 0 || !no_signal || blocked) { t->since = 0; return 0; }
    if (!t->since || now_ms < t->since) { t->since = now_ms; return 0; }
    return now_ms - t->since >= (long long)timeout_s * 1000 + (long long)confirm_s * 1000;
}

/* Any button press on the watched input devices wakes analog from idle. Repeats and releases do not. */
static inline int idle_key_wake(const struct input_event *ev, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (ev[i].type == EV_KEY && ev[i].value == 1) return 1;
    return 0;
}

#endif
