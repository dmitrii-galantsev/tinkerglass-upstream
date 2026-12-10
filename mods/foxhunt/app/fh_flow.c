// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_flow.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "tg_contract.h"
#include "tg_ui.h"

#define LOOK_MS 200
#define SEARCH_MAX_MS 120000

static void sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000 };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

static void look(fh_flow *f) {
    fh_hold_renew(&f->hold);
    fh_hold_status(&f->hold, &f->radio);
    f->armed = fh_hold_armed(&f->hold);
    f->service = fh_hold_service(&f->hold);
    f->busy = fh_hold_busy(&f->hold);
}

static void *lease_main(void *arg) {
    fh_flow *f = arg;
    while (!atomic_load(&f->stop)) {
        pthread_mutex_lock(&f->mu);
        look(f);
        pthread_mutex_unlock(&f->mu);
        sleep_ms(LOOK_MS);
    }
    return NULL;
}

static void note(fh_flow *f, const char *s, int tone) {
    snprintf(f->pick.note, sizeof f->pick.note, "%s", s ? s : "");
    f->pick.tone = s ? tone : FH_TONE_NONE;
}

static void load_scan(fh_flow *f) {
    struct stat st;
    if (stat(f->scan_path, &st) != 0) { f->pick.nchan = 0; f->pick.age_min = -1; f->scan_stamp = 0; return; }
    const time_t now = time(NULL);
    f->pick.age_min = now > st.st_mtime ? (int)((now - st.st_mtime) / 60) : 0;
    const uint64_t stamp = (uint64_t)st.st_ino * 1000003u ^ (uint64_t)st.st_mtim.tv_sec * 1000000000u ^ (uint64_t)st.st_mtim.tv_nsec;
    if (stamp == f->scan_stamp) return;
    f->scan_stamp = stamp;
    static char text[16384];
    FILE *fp = fopen(f->scan_path, "r");
    const size_t n = fp ? fread(text, 1, sizeof text - 1, fp) : 0;
    if (fp) fclose(fp);
    text[n] = 0;
    f->pick.nchan = fh_pick_parse(text, f->pick.chan, FH_PICK_CHANS);
}

/* under mu: asks for the hold and remembers what the status said when it was asked */
static int ask(fh_flow *f, int mhz, int bw) {
    fh_radio r;
    fh_hold_status(&f->hold, &r);
    const int rc = fh_hold_take(&f->hold, mhz, bw);
    if (rc == FH_HOLD_OK) {
        f->sent_stamp = r.stamp;
        f->want_mhz = mhz;
        f->want_bw = bw;
        f->search_ours = 0;
    }
    return rc;
}

static int take(fh_flow *f, int mhz, int bw, uint64_t now) {
    if (!f->analog) { note(f, "Analog off", FH_TONE_AMBER); return 0; }
    if (fh_hold_listed(&f->hold)) { note(f, "Radio busy", FH_TONE_AMBER); return 0; }
    pthread_mutex_lock(&f->mu);
    const int rc = ask(f, mhz, bw);
    pthread_mutex_unlock(&f->mu);
    if (rc != FH_HOLD_OK) {
        note(f, rc == FH_HOLD_ARMED ? "O4 armed" : rc == FH_HOLD_BUSY ? "Radio busy" : "Radio failed",
             rc == FH_HOLD_ARMED || rc == FH_HOLD_BUSY ? FH_TONE_AMBER : FH_TONE_RED);
        return 0;
    }
    note(f, NULL, 0);
    f->screen = FH_FLOW_TAKE;
    f->pick.screen = FH_SCR_TAKE;
    f->pick.take_mhz = mhz;
    f->pick.take_bw = bw;
    f->pick.take_s = 0;
    f->take_t0 = now;
    return 0;
}

static void to_pick(fh_flow *f) {
    f->screen = FH_FLOW_PICK;
    f->pick.screen = FH_SCR_PICK;
    f->pick.editing = 0;
}

static void let_go(fh_flow *f, const char *why, int tone) {
    pthread_mutex_lock(&f->mu);
    fh_hold_release(&f->hold);
    pthread_mutex_unlock(&f->mu);
    f->pick.leased = 0;
    f->hunt_mhz = f->hunt_bw = 0;
    note(f, why, tone);
    to_pick(f);
}

int fh_flow_begin(fh_flow *f, const char *dir, int last_mhz, int width, int analog, uint64_t now_ms) {
    memset(f, 0, sizeof *f);
    pthread_mutex_init(&f->mu, NULL);
    fh_hold_init(&f->hold, dir, "foxhunt");
    fh_pick_init(&f->pick, last_mhz, width);
    snprintf(f->scan_path, sizeof f->scan_path, "%s/%s", f->hold.dir, TG_FILE_ANALOG_SCAN_RESULTS);
    f->analog = analog;
    f->take_ms = TG_LIMIT_FOXHUNT_TAKE_S * 1000;
    look(f);
    load_scan(f);
    fh_pick_home(&f->pick);
    to_pick(f);
    if (!analog) note(f, "Analog off", FH_TONE_AMBER);
    else if (f->busy || (f->radio.state == FH_RADIO_HOLDING && !f->radio.ours && f->service)) {
        f->screen = FH_FLOW_NOTE;
        f->pick.screen = FH_SCR_NOTE;
        note(f, "Radio busy", FH_TONE_AMBER);
        if (f->radio.state == FH_RADIO_HOLDING)
            snprintf(f->pick.detail, sizeof f->pick.detail, "%d  \xc2\xb7  %d", f->radio.freq_mhz, f->radio.bw_mhz);
    } else if (f->service && !strcmp(f->radio.word, "viewing") && f->radio.freq_mhz >= FH_PICK_MIN_MHZ &&
               f->radio.freq_mhz <= FH_PICK_MAX_MHZ) {
        f->over_picture = 1;
        take(f, f->radio.freq_mhz, f->pick.width, now_ms);
    } else if (f->armed) note(f, "O4 armed", FH_TONE_AMBER);
    f->th_on = pthread_create(&f->th, NULL, lease_main, f) == 0;
    return f->over_picture;
}

int fh_flow_tick(fh_flow *f, uint64_t now) {
    fh_radio r;
    int armed, service, held, ev = 0;
    pthread_mutex_lock(&f->mu);
    if (!f->th_on) look(f);
    r = f->radio;
    armed = f->armed;
    service = f->service;
    held = fh_hold_held(&f->hold);
    pthread_mutex_unlock(&f->mu);
    const int fresh = r.stamp != f->sent_stamp;
    switch (f->screen) {
    case FH_FLOW_TAKE:
        f->pick.take_s = (int)((now - f->take_t0) / 1000);
        if (r.ours && r.freq_mhz == f->want_mhz && r.bw_mhz == f->want_bw) {
            f->screen = FH_FLOW_HUNT;
            f->hunt_mhz = r.freq_mhz;
            f->hunt_bw = r.bw_mhz;
            f->pick.leased = 1;
            f->starting_t0 = 0;
            ev |= FH_FLOW_EV_HUNT | FH_FLOW_EV_TOOK;
        } else if (fresh && r.state == FH_RADIO_FAILED) {
            let_go(f, "Radio failed", FH_TONE_RED);
            ev |= FH_FLOW_EV_LOST;
        } else if (fresh && r.state == FH_RADIO_DIGITAL) {
            let_go(f, armed ? "O4 armed" : "Radio failed", armed ? FH_TONE_AMBER : FH_TONE_RED);
            ev |= FH_FLOW_EV_LOST;
        } else if (now - f->take_t0 > (uint64_t)f->take_ms) {
            let_go(f, "Radio failed", FH_TONE_RED);
            ev |= FH_FLOW_EV_LOST;
        }
        break;
    case FH_FLOW_HUNT:
    case FH_FLOW_PICK:
        if (f->screen == FH_FLOW_PICK && !f->pick.leased) break;
        if (f->lent == 1) break;
        if (f->lent == 2) {
            if (r.ours && r.state == FH_RADIO_HOLDING) f->lent = 0;
            else if (now - f->lent_t0 > (uint64_t)f->take_ms) { f->lent = 0; let_go(f, "Radio failed", FH_TONE_RED); ev |= FH_FLOW_EV_LOST; }
            break;
        }
        if (r.ours && r.state == FH_RADIO_HOLDING) {
            f->hunt_mhz = r.freq_mhz;
            f->hunt_bw = r.bw_mhz;
            f->starting_t0 = 0;
        } else if (r.state == FH_RADIO_STARTING && held) {
            if (!f->starting_t0) f->starting_t0 = now;
            if (now - f->starting_t0 > (uint64_t)f->take_ms) { let_go(f, "Radio failed", FH_TONE_RED); ev |= FH_FLOW_EV_LOST; }
        } else {
            let_go(f, r.state == FH_RADIO_FAILED ? "Radio failed" : "Radio lost", FH_TONE_RED);
            ev |= FH_FLOW_EV_LOST;
        }
        break;
    default: break;
    }
    if (f->screen == FH_FLOW_PICK) {
        load_scan(f);
        if (f->search_t0) {
            f->pick.search_s = (int)((now - f->search_t0) / 1000);
            const int done = fresh && !strcmp(r.word, "searched");
            if (done || (fresh && r.state != FH_RADIO_OTHER && r.state != FH_RADIO_STARTING) || now - f->search_t0 > SEARCH_MAX_MS) {
                if (!done && fresh && r.state == FH_RADIO_FAILED) note(f, "Radio failed", FH_TONE_RED);
                else if (!done && fresh && r.state == FH_RADIO_DIGITAL && armed) note(f, "O4 armed", FH_TONE_AMBER);
                f->search_t0 = 0;
                f->pick.search_s = -1;
                f->scan_stamp = 0;
                load_scan(f);
            }
        }
        const int analog_busy = service && (!strcmp(r.word, "viewing") || !strcmp(r.word, "paused") || r.state == FH_RADIO_HOLDING);
        f->pick.search_off = held || !f->analog || armed || analog_busy;
        if (armed && !f->pick.note[0]) note(f, "O4 armed", FH_TONE_AMBER);
        else if (!armed && !strcmp(f->pick.note, "O4 armed")) note(f, NULL, 0);
    }
    return ev;
}

int fh_flow_key(fh_flow *f, int key, uint64_t now) {
    if (f->screen == FH_FLOW_NOTE) {
        if (key == TG_UI_BACK || key == TG_UI_OK || key == TG_UI_EXIT) f->screen = FH_FLOW_QUIT;
        return 0;
    }
    if (f->screen == FH_FLOW_TAKE) {
        if (key == TG_UI_EXIT) f->screen = FH_FLOW_QUIT;
        else if (key == TG_UI_BACK) {
            let_go(f, NULL, 0);
            if (f->over_picture) f->screen = FH_FLOW_QUIT;
            return FH_FLOW_EV_LOST;
        }
        return 0;
    }
    if (f->screen != FH_FLOW_PICK) return 0;
    int mhz = 0;
    switch (fh_pick_key(&f->pick, key, &mhz)) {
    case FH_PICK_TAKE: return take(f, mhz, f->pick.width, now);
    case FH_PICK_SEARCH: {
        pthread_mutex_lock(&f->mu);
        fh_radio r;
        fh_hold_status(&f->hold, &r);
        const int ok = !fh_hold_held(&f->hold) && fh_hold_append(&f->hold, "search all") == 0;
        pthread_mutex_unlock(&f->mu);
        if (!ok) { note(f, "Radio failed", FH_TONE_RED); return 0; }
        f->sent_stamp = r.stamp;
        f->search_t0 = now;
        f->search_ours = 1;
        f->pick.search_s = 0;
        note(f, NULL, 0);
        return 0;
    }
    case FH_PICK_WIDTH: return fh_flow_width(f, f->pick.width);
    case FH_PICK_BACK:
        if (f->pick.leased) { f->screen = FH_FLOW_HUNT; return FH_FLOW_EV_HUNT; }
        f->screen = FH_FLOW_QUIT;
        return 0;
    case FH_PICK_EXIT: f->screen = FH_FLOW_QUIT; return 0;
    default: return 0;
    }
}

void fh_flow_repick(fh_flow *f) {
    to_pick(f);
    note(f, NULL, 0);
    fh_pick_home(&f->pick);
}

int fh_flow_width(fh_flow *f, int bw) {
    f->pick.width = bw == 20 ? 20 : 10;
    pthread_mutex_lock(&f->mu);
    const int held = fh_hold_held(&f->hold);
    const int rc = held ? ask(f, f->hunt_mhz ? f->hunt_mhz : f->want_mhz, f->pick.width) : FH_HOLD_OK;
    pthread_mutex_unlock(&f->mu);
    if (rc != FH_HOLD_OK) note(f, "Radio failed", FH_TONE_RED);
    return FH_FLOW_EV_WIDTH;
}

void fh_flow_lend(fh_flow *f) {
    pthread_mutex_lock(&f->mu);
    fh_hold_release(&f->hold);
    f->lent = 1;
    pthread_mutex_unlock(&f->mu);
}

void fh_flow_retake(fh_flow *f, uint64_t now) {
    pthread_mutex_lock(&f->mu);
    const int rc = ask(f, f->hunt_mhz ? f->hunt_mhz : f->want_mhz, f->hunt_bw ? f->hunt_bw : f->want_bw);
    pthread_mutex_unlock(&f->mu);
    f->lent = 2;
    f->lent_t0 = now;
    if (rc != FH_HOLD_OK) f->lent_t0 = 0;       /* fails at the next tick */
}

int fh_flow_ours(fh_flow *f) {
    if (f->lent || f->screen != FH_FLOW_HUNT) return 0;
    pthread_mutex_lock(&f->mu);
    const int ours = f->radio.ours && f->radio.state == FH_RADIO_HOLDING;
    pthread_mutex_unlock(&f->mu);
    return ours;
}

void fh_flow_begin_lent(fh_flow *f, const char *dir, int mhz, int width, uint64_t now) {
    memset(f, 0, sizeof *f);
    pthread_mutex_init(&f->mu, NULL);
    fh_hold_init(&f->hold, dir, "foxhunt");
    fh_pick_init(&f->pick, mhz, width);
    snprintf(f->scan_path, sizeof f->scan_path, "%s/%s", f->hold.dir, TG_FILE_ANALOG_SCAN_RESULTS);
    f->analog = 1;
    f->take_ms = TG_LIMIT_FOXHUNT_TAKE_S * 1000;
    look(f);
    f->over_picture = 1;
    f->screen = FH_FLOW_HUNT;
    f->pick.leased = 1;
    f->want_mhz = f->hunt_mhz = mhz;
    f->want_bw = f->hunt_bw = width;
    f->lent = 1;
    f->lent_t0 = now;
    f->th_on = pthread_create(&f->th, NULL, lease_main, f) == 0;
}

void fh_flow_end(fh_flow *f) {
    atomic_store(&f->stop, 1);
    if (f->th_on) pthread_join(f->th, NULL);
    f->th_on = 0;
    fh_radio r;
    fh_hold_status(&f->hold, &r);
    if (f->search_ours && !fh_hold_held(&f->hold) && (!strcmp(r.word, "searching") || !strcmp(r.word, "searched") || !strcmp(r.word, "starting")))
        fh_hold_append(&f->hold, "set-mode digital");
    fh_hold_release(&f->hold);
    pthread_mutex_destroy(&f->mu);
}
