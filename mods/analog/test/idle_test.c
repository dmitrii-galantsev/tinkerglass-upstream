// SPDX-License-Identifier: AGPL-3.0-or-later
/* idle.h on the host: idle_timeout_s parsing, the no-signal verdict from analog.status, the
 * timeout/confirm timer and the wake-key rule. */
#include "../idle.h"
#include <stdio.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    /* idle_timeout_s */
    CHECK(idle_timeout_parse(NULL, 60, 3600) == 60, "missing: default");
    CHECK(idle_timeout_parse("", 60, 3600) == 60, "empty: default");
    CHECK(idle_timeout_parse("0", 60, 3600) == 0, "0 disables");
    CHECK(idle_timeout_parse("15", 60, 3600) == 15, "seconds");
    CHECK(idle_timeout_parse("  90\n", 60, 3600) == 90, "whitespace allowed");
    CHECK(idle_timeout_parse("3600", 60, 3600) == 3600, "upper bound");
    CHECK(idle_timeout_parse("3601", 60, 3600) == 60, "over the bound: default");
    CHECK(idle_timeout_parse("-5", 60, 3600) == 60, "negative: default");
    CHECK(idle_timeout_parse("abc", 60, 3600) == 60, "not a number: default");
    CHECK(idle_timeout_parse("15s", 60, 3600) == 60, "trailing text: default");

    /* the no-signal verdict: the recorded session at R2, 5695 MHz stopped, NTSC */
    static const char off[] =
        "state=viewing\nlink=0\nvideo=0\nnoise=16\nsync=0\nlines=0\nsignal_db=-87\n"
        "channel=R2\nfreq_mhz=5695\nstandard=NTSC\nhud_battery=1\nrecording_s=-1\n";
    CHECK(idle_no_signal(off), "recorded transmitter-off status: no signal");
    CHECK(!idle_no_signal("state=viewing\nlink=1\nvideo=1\nlines=98\n"), "a picture: signal");
    CHECK(!idle_no_signal("state=viewing\nlink=1\nvideo=0\nlines=80\n"), "a weak picture with on-time lines: signal");
    CHECK(!idle_no_signal("state=viewing\nlink=0\nvideo=1\n"), "startup grace (video starts 1): not yet");
    CHECK(!idle_no_signal("state=viewing\nlink=0\n"), "missing video: not sure");
    CHECK(!idle_no_signal("state=viewing\nvideo=0\n"), "missing link: not sure");
    CHECK(!idle_no_signal("state=starting\nlink=0\nvideo=0\n"), "starting: no");
    CHECK(!idle_no_signal("state=paused\nlink=0\nvideo=0\n"), "the channel list: no");
    CHECK(!idle_no_signal("state=holding\nlink=0\nvideo=0\n"), "the radio held: no");
    CHECK(!idle_no_signal("state=digital\nlink=0\nvideo=0\n"), "digital: no");
    CHECK(!idle_no_signal(""), "empty: no");
    CHECK(!idle_no_signal(NULL), "NULL: no");

    /* the timer: timeout plus the confirm second(s); resets on signal, blocker, disabled or clock jump */
    idle_timer_t t = { 0 };
    CHECK(!idle_due(&t, 60, 2, 1, 0, 1000), "first sighting starts the timer");
    CHECK(t.since == 1000, "timer anchored");
    CHECK(!idle_due(&t, 60, 2, 1, 0, 1000 + 61999), "one ms before timeout + confirm");
    CHECK(idle_due(&t, 60, 2, 1, 0, 1000 + 62000), "at timeout + confirm");
    CHECK(idle_due(&t, 60, 2, 1, 0, 1000 + 90000), "still due");
    t.since = 1000;
    CHECK(!idle_due(&t, 60, 2, 0, 0, 1000 + 70000) && t.since == 0, "a signal resets at once");
    t.since = 1000;
    CHECK(!idle_due(&t, 60, 2, 1, 1, 1000 + 70000) && t.since == 0, "a blocker resets at once");
    t.since = 1000;
    CHECK(!idle_due(&t, 0, 2, 1, 0, 1000 + 70000) && t.since == 0, "timeout 0 disables idle");
    t.since = 1000;
    CHECK(!idle_due(&t, 60, 2, 1, 0, 900) && t.since == 900, "a backwards clock restarts the timer");
    t = (idle_timer_t){ 0 };
    CHECK(!idle_due(&t, 15, 2, 1, 0, 5000) && !idle_due(&t, 15, 2, 1, 0, 21999) && idle_due(&t, 15, 2, 1, 0, 22000),
          "a short timeout plus confirm");

    /* wake keys: a fresh press of any key; releases, repeats and other events do not wake */
    const struct input_event none[2] = { { .type = EV_MSC, .code = 4, .value = 1 }, { .type = EV_KEY, .code = KEY_OK, .value = 0 } };
    CHECK(!idle_key_wake(none, 2), "no press");
    const struct input_event rep = { .type = EV_KEY, .code = KEY_OK, .value = 2 };
    CHECK(!idle_key_wake(&rep, 1), "repeat is not a fresh press");
    const struct input_event press[2] = { { .type = EV_KEY, .code = KEY_BACK, .value = 1 }, { .type = EV_KEY, .code = KEY_BACK, .value = 0 } };
    CHECK(idle_key_wake(press, 2), "a button press wakes");

    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    puts("idle_test: OK");
    return 0;
}
