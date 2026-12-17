#define _GNU_SOURCE
#include <assert.h>
#include <stdarg.h>
#include <string.h>
#include "../guard/aircraft.c"

static int on, type = 1, requests, vrequests, set_calls, set_last, set_source, defer_type, refuse, set_refuse;
static int off_polls;

static int state(void *v) {
    assert(v == &on);
    if (off_polls > 0 && --off_polls == 0) on = 0;
    return on;
}
static int kind(void *v) { assert(v == &on); return type; }
static char logs[8][160];
static int nlogs;
static void fake_log(char level, const char *component, const char *fmt, ...) {
    (void)level; (void)component;
    if (nlogs < 8) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(logs[nlogs], sizeof logs[nlogs], fmt, ap);
        va_end(ap);
        nlogs++;
    }
}
static const tg_host fake_host = { .mod_id = "foxhunt", .log = fake_log };
static int logged(const char *part) {
    for (int i = 0; i < nlogs; i++) if (strstr(logs[i], part)) return 1;
    return 0;
}
static void normal(void *v) { assert(v == &on); requests++; if (!refuse) on = !on; }
static void veto(void *v) { assert(v == &vrequests); vrequests++; if (!refuse) on = !on; }
static int set_type(void *v, int t, int source) {
    assert(v == &on);
    set_calls++;
    set_last = t;
    set_source = source;
    if (set_refuse) return -1;
    if (!defer_type) type = t;
    return 0;
}

int main(void) {
    fh_view v = {0};
    assert(view_begin(&v) < 0);

    v = (fh_view){ &on, &vrequests, state, kind, set_type, normal, veto, 0, 0, 0, 0, 0, 0 };
    type = 2;
    on = 1;
    assert(view_begin(&v) < 0 && !v.owned);

    type = 1;
    assert(view_begin(&v) == 1 && !v.owned && !requests && !set_calls && !vrequests);
    view_end(&v);
    assert(!requests && type == 1);
    type = 0;
    assert(view_begin(&v) == 1 && !v.owned);
    view_end(&v);
    assert(!requests);

    /* off, user's type is 1: ask for type 0, toggle once the type is 0, close, restore type 1 */
    on = 0; type = 1; requests = vrequests = set_calls = 0; defer_type = 1;
    assert(view_begin(&v) == 0 && v.owned && v.how == 1 && v.want == 0 && v.changed && v.user_type == 1 && !v.requested);
    assert(set_calls == 1 && set_last == 0 && type == 1 && !requests);
    view_advance(&v);
    assert(!requests && !v.requested);
    type = 0;
    defer_type = 0;
    view_advance(&v);
    assert(requests == 1 && v.requested && on == 1);
    view_advance(&v);
    assert(requests == 1);
    assert(view_on(&v));
    view_end(&v);
    assert(requests == 2 && on == 0 && set_calls == 2 && set_last == 1 && type == 1 && !v.owned && !v.changed);

    /* off, user's type is already 0: normal toggle only, no type change */
    on = 0; type = 0; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) == 0 && v.owned && v.how == 1 && !v.changed && v.user_type == 0 && !v.requested);
    view_advance(&v);
    assert(requests == 1 && on == 1);
    view_advance(&v);
    assert(requests == 1);
    view_end(&v);
    assert(requests == 2 && on == 0 && set_calls == 0 && type == 0);

    /* refusal before ON closes attempts and restores the user's type without another toggle */
    refuse = 1;
    on = 0; type = 1; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) == 0 && v.owned && v.changed && type == 0 && set_source == 0);
    view_advance(&v);
    assert(requests == 1 && on == 0);
    view_end(&v);
    assert(requests == 1 && set_calls == 2 && set_last == 1 && set_source == 0 && type == 1 && !v.owned);
    refuse = 0;

    /* missing type setter on this firmware: open the user's type 1 with the virtual toggle, no type change */
    v.set_type = NULL;
    on = 0; type = 1; requests = vrequests = 0;
    assert(view_begin(&v) == 0 && v.owned && v.how == 2 && v.want == 1 && !v.changed && v.user_type == 1);
    view_advance(&v);
    assert(vrequests == 1 && on == 1 && !requests);
    view_end(&v);
    assert(vrequests == 2 && on == 0 && !requests);

    /* the setter refusing type 0 also opens the user's type 1 with the virtual toggle */
    v.set_type = set_type;
    set_refuse = 1;
    on = 0; type = 1; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) == 0 && v.owned && v.how == 2 && v.want == 1 && !v.changed && set_calls == 1 && set_last == 0);
    view_advance(&v);
    assert(vrequests == 1 && on == 1 && !requests);
    view_end(&v);
    assert(vrequests == 2 && on == 0 && set_calls == 1 && type == 1);
    set_refuse = 0;

    /* missing type setter with the user's type already 0: normal toggle only */
    v.set_type = NULL;
    on = 0; type = 0; requests = vrequests = 0;
    assert(view_begin(&v) == 0 && v.owned && v.how == 1 && v.want == 0 && !v.changed && v.user_type == 0);
    view_advance(&v);
    assert(requests == 1 && on == 1 && !vrequests);
    view_end(&v);
    assert(requests == 2 && on == 0 && !vrequests);
    v.set_type = set_type;

    /* DJI forbids type 0: fall back to type 1 and close with the virtual toggle */
    refuse = 1;
    on = 0; type = 1; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) == 0 && v.how == 1 && type == 0);
    view_advance(&v);
    assert(requests == 1 && on == 0);
    refuse = 0;
    assert(view_fallback(&v) == 0 && v.how == 2 && v.want == 1 && !v.requested && set_last == 1 && type == 1 && !v.changed);
    assert(view_try(&v, 20));
    assert(vrequests == 1 && on == 1 && requests == 1);
    view_end(&v);
    assert(vrequests == 2 && on == 0 && requests == 1 && set_calls == 2 && type == 1 && !v.changed);

    /* user's type was 0, type 0 refused: type 1 is temporary and restored after closing */
    refuse = 1;
    on = 0; type = 0; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) == 0 && v.how == 1 && v.user_type == 0 && !v.changed);
    view_advance(&v);
    assert(requests == 1 && on == 0);
    refuse = 0;
    assert(view_fallback(&v) == 0 && v.how == 2 && v.changed && type == 1 && set_last == 1);
    assert(view_try(&v, 20));
    assert(vrequests == 1 && on == 1);
    view_end(&v);
    assert(vrequests == 2 && on == 0 && set_calls == 2 && set_last == 0 && type == 0 && !v.changed);

    /* close refused: the view stays ON; the user's type is restored and logged when the view goes off later */
    H = &fake_host;
    nlogs = 0;
    refuse = 0;
    on = 0; type = 1; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) == 0 && v.changed && type == 0);
    view_advance(&v);
    assert(requests == 1 && on == 1);
    refuse = 1;
    off_polls = 48;
    view_end(&v);
    assert(requests == 2 && on == 0 && set_calls == 2 && set_last == 1 && type == 1 && !v.changed && !v.owned);
    assert(logged("Real View did not close") && logged("will be restored when it turns off") && logged("restored to 1"));
    refuse = 0;
    off_polls = 0;
    H = NULL;

    /* a successful close restores the type and says so */
    nlogs = 0;
    H = &fake_host;
    on = 0; type = 1; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) == 0 && v.changed && type == 0);
    view_advance(&v);
    assert(requests == 1 && on == 1);
    view_end(&v);
    assert(requests == 2 && on == 0 && set_calls == 2 && set_last == 1 && type == 1 && !v.changed && !v.owned);
    assert(logged("restored to 1") && !logged("did not close"));
    H = NULL;

    /* no normal toggle or no virtual toggle for the fallback refuses without touching anything */
    v.normal = NULL;
    on = 0; type = 0; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) < 0 && !v.owned && !requests && !on);
    v.normal = normal;
    v.virtual_toggle = NULL;
    on = 0; type = 0; requests = vrequests = set_calls = 0;
    assert(view_begin(&v) == 0 && v.owned && !requests);
    assert(view_fallback(&v) < 0 && v.how == 1);
    view_advance(&v);
    assert(requests == 1 && on == 1);
    view_end(&v);
    assert(requests == 2 && on == 0);
    return 0;
}
