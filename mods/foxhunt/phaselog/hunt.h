#ifndef FH_PHASE_HUNT_H
#define FH_PHASE_HUNT_H
#include "bearing.h"
#include "hunt_sample.h"
#include "../engine/fh_engine.h"
#include "../radio/fh_meter.h"

typedef struct {
    phase_history history;
    phase_batch batch;
    phase_scan scan[2];
    phase_bearing fit;
    uint64_t start, next, last, observed, steady_since, checked;
    double anchor;
    int current, mhz, bw, min_coh;
} hunt_phase;

static inline void hunt_reset(hunt_phase *h) {
    h->start = h->last = h->observed = h->steady_since = 0;
    h->batch.n = 0;
    h->scan[0].initialized = h->scan[1].initialized = 0;
    h->fit = (phase_bearing){ .split = -1, .spread = -1 };
}

static inline void hunt_push(hunt_phase *h, const fh_meter_rec *r) {
    if ((r->flags & FH_SAMPLE_RESET) || h->mhz != r->mhz || h->bw != r->bw || h->batch.gain != r->gain ||
        r->t_mono_us > h->last + TG_PHASE_HUNT_GAP_MS * 1000u || r->t_mono_us < h->last) hunt_reset(h);
    if (!(r->flags & FH_SAMPLE_PHASE)) return;
    h->last = r->t_mono_us;
    h->mhz = r->mhz;
    h->bw = r->bw;
    h->batch.gain = r->gain;
    hunt_sample_add(&h->batch, r->reserved, r->p, r->t_mono_us - 500);
}

static inline int hunt_quality(const phase_bearing *fit) {
    const int spread = fit->spread > TG_PHASE_SPREAD_DEG;
    if (!fit->ready || fit->split < 0 || fit->split > TG_PHASE_AGREEMENT_DEG) return spread ? FH_PHASE_SPREAD : FH_LEVELS;
    if (fit->sweep < TG_PHASE_HUNT_SWEEP_DEG || fit->width > TG_PHASE_HUNT_WIDTH_DEG ||
        fit->best.r < TG_PHASE_HUNT_MIN_R || fit->best.r - fit->next.r < TG_PHASE_HUNT_MARGIN)
        return spread ? FH_PHASE_SPREAD : FH_PHASE_ROUGH;
    return FH_PHASE_FIX;
}

static inline void hunt_select(hunt_phase *h, phase_bearing recent, const phase_bearing *prior, uint64_t now) {
    h->fit = prior && recent.split < 0 ? *prior : recent;
    if (hunt_quality(&h->fit) != FH_PHASE_FIX) h->steady_since = 0;
    else {
        if (!h->steady_since || now > h->checked + 2 * TG_PHASE_HUNT_PERIOD_MS * 1000u ||
            fabs(remainder(h->fit.best.yaw - h->anchor, 360)) > TG_PHASE_HUNT_SETTLE_DEG) {
            h->steady_since = now;
            h->anchor = h->fit.best.yaw;
        }
        h->fit.settling = now - h->steady_since < TG_PHASE_HUNT_SETTLE_MS * 1000u;
        h->checked = now;
    }
}

static inline void hunt_fit(hunt_phase *h, uint64_t now, int min_coh) {
    phase_options o;
    phase_defaults(&o);
    o.v[PH_MIN_COH] = min_coh;
    h->next = now + TG_PHASE_HUNT_PERIOD_MS * 1000;
    if (!h->batch.n) return;
    if (!h->start) h->start = now;
    if (now - h->start >= TG_PHASE_HUNT_HALF_S * 1000000u) {
        h->current ^= 1;
        h->scan[h->current].initialized = 0;
        h->start = now;
    }
    phase_scan *recent = &h->scan[h->current], *prior = &h->scan[!h->current];
    unsigned n = recent->initialized ? recent->count : 0;
    phase_bearing fit = phase_fit(recent, &h->batch, &h->history, &o, h->mhz);
    if (recent->count > n) h->observed = now;
    if (prior->initialized) {
        phase_bearing older = phase_fit(prior, &h->batch, &h->history, &o, h->mhz);
        hunt_select(h, fit, &older, now);
    } else hunt_select(h, fit, NULL, now);
    h->batch.n = 0;
}

static inline void hunt_fuse(fh_hud_in *in, const phase_bearing *fit) {
    if (!in->hub_ok || in->src_state != FH_SRC_ST_OK || in->cal.active || in->cal.shown ||
        (in->state != FH_ST_NOCAL && in->state != FH_ST_TURN && in->state != FH_ST_FIX &&
         in->state != FH_ST_NEAR && in->state != FH_ST_STALE)) return;
    int quality = hunt_quality(fit);
    if (quality != FH_PHASE_FIX || fit->settling) {
        in->bearing_source = quality == FH_PHASE_FIX ? FH_PHASE_ROUGH : quality;
        return;
    }
    const double rad = M_PI / 180, az = fit->best.yaw * rad;
    const int calibrated = in->has_cal && in->state != FH_ST_TURN;
    const double level = calibrated ? in->conf / 100 : 0;
    const double a = calibrated ? atan2(in->fix_u[1], in->fix_u[0]) : az;
    if (calibrated && in->level_swept && !in->ambiguous && in->conf > TG_PHASE_HUNT_LEVEL_CONF &&
        fabs(remainder(a - az, 2 * M_PI)) > TG_PHASE_HUNT_LEVEL_GAP_DEG * rad) {
        in->level_veto = 1;
        in->bearing_source = FH_PHASE_ROUGH;
        return;
    }
    const double w = .2 * fmin(1, fmax(0, level));
    const double fused = az + atan2(w * sin(a - az), 1 + w * cos(a - az));
    const double z = calibrated ? in->fix_u[2] : 0;
    const double xy = sqrt(fmax(0, 1 - z*z));
    in->fix_u[0] = xy * cos(fused);
    in->fix_u[1] = xy * sin(fused);
    in->fix_u[2] = z;
    in->bearing_source = FH_PHASE_FIX;
    if (in->state != FH_ST_NEAR) in->state = FH_ST_FIX;
    in->ambiguous = 0;
    in->sigma_deg = fmax(TG_PHASE_AGREEMENT_DEG, fit->width);
    in->conf = 100 * fit->best.r * TG_PHASE_AGREEMENT_DEG / in->sigma_deg;
    for (int i = 0; i < 72; i++) {
        double d = remainder(i * 5 - fused / rad, 360) / in->sigma_deg;
        in->heat_az[i] = exp(-.5 * d*d);
    }
}
#endif
