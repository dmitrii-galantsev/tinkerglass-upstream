// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef FH_AUTO_H
#define FH_AUTO_H
#include <stdint.h>
#include "tg_foxhunt_contract.h"

enum { FH_AUTO_NONE, FH_AUTO_WAIT, FH_AUTO_REC, FH_AUTO_SAVED, FH_AUTO_FAILED, FH_AUTO_SKIPPED, FH_AUTO_STATES };
typedef struct {
    int mhz, bw, tried, timing, state;
    uint64_t t_quiet;
} fh_auto;
typedef struct {
    int seconds, hunting, quiet, mhz, bw;
} fh_auto_in;

static const char *const FH_AUTO_KEY[FH_AUTO_STATES] = { "off", "wait", "rec", "saved", "failed", "skipped" };
static const char *const FH_AUTO_WORD[FH_AUTO_STATES] = { "Off",        "Auto soon",   "Auto",
                                                          "Auto saved", "Auto failed", "Auto skipped" };

static inline const char *fh_auto_key(int s) { return FH_AUTO_KEY[s >= 0 && s < FH_AUTO_STATES ? s : 0]; }
static inline const char *fh_auto_word(int s) { return FH_AUTO_WORD[s >= 0 && s < FH_AUTO_STATES ? s : 0]; }

static inline int fh_auto_due(fh_auto *a, const fh_auto_in *in, uint64_t now_ms) {
    if (a->state == FH_AUTO_REC) return 0;
    if (!in->hunting) {
        a->timing = 0;
        if (a->state == FH_AUTO_WAIT) a->state = FH_AUTO_NONE;
        return 0;
    }
    if (in->mhz != a->mhz || in->bw != a->bw) {
        a->mhz = in->mhz;
        a->bw = in->bw;
        a->tried = a->timing = 0;
        a->state = FH_AUTO_NONE;
    }
    if (a->tried) return 0;
    if (in->seconds <= 0) {
        a->tried = 1;
        a->state = FH_AUTO_NONE;
        return 0;
    }
    a->state = FH_AUTO_WAIT;
    if (!in->quiet) {
        a->timing = 0;
        return 0;
    }
    if (!a->timing) {
        a->timing = 1;
        a->t_quiet = now_ms;
    }
    if (now_ms - a->t_quiet < TG_LIMIT_FOXHUNT_PHASE_AUTO_SETTLE_S * 1000u) return 0;
    a->tried = 1;
    return 1;
}

static inline void fh_auto_began(fh_auto *a, int started) { a->state = started ? FH_AUTO_REC : FH_AUTO_SKIPPED; }

static inline void fh_auto_ended(fh_auto *a, int saved) {
    if (a->state == FH_AUTO_REC) a->state = saved ? FH_AUTO_SAVED : FH_AUTO_FAILED;
}

#endif
