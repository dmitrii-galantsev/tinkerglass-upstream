// SPDX-License-Identifier: AGPL-3.0-or-later
#include <math.h>
#include <string.h>
#include "fh_front.h"
#include "../core/fh_math.h"

#define ST_ALPHA 0.005f
#define QS_ALPHA 0.2f

void fh_front_init(fh_front *f, int align_ms) {
    memset(f, 0, sizeof *f);
    f->align_ms = align_ms;
    f->st_qs_var = 0.25f;
}

static int64_t env_push(fh_front_env_s *env, uint64_t t_us, int64_t v) {
    const uint32_t sec = (uint32_t)(t_us / 1000000);
    fh_front_env_s *b = &env[sec % FH_FRONT_ENV_N];
    if (!b->used || b->sec != sec) { b->used = 1; b->sec = sec; b->min_us = v; }
    else if (v < b->min_us) b->min_us = v;
    int64_t m = INT64_MAX;
    for (int i = 0; i < FH_FRONT_ENV_N; i++)
        if (env[i].used && env[i].sec + FH_FRONT_ENV_N > sec && env[i].sec <= sec && env[i].min_us < m) m = env[i].min_us;
    return m;
}

void fh_front_levels(fh_front *f, const fh_s2w_level *v, int n, uint64_t t_read_end_us) {
    uint64_t newest = 0;
    int got = 0;
    for (int i = 0; i < n; i++) {
        uint64_t u;
        if (!f->tick_started) { f->tick_started = 1; f->tick_hi = 0; u = v[i].tick; }
        else {
            if (v[i].tick < f->tick_last && f->tick_last - v[i].tick > 32768) f->tick_hi += 65536;
            else if (v[i].tick > f->tick_last && v[i].tick - f->tick_last > 32768) continue;
            else if (v[i].tick < f->tick_last && f->tick_last - v[i].tick > FH_FRONT_RESTART_TICKS) {
                /* the radio was reloaded (a hold was taken) and its counter starts again: continue the count by wall time
                 * through the old map, so IMU samples from the quiet time still map below the new levels. The read time
                 * of the last levels is no clock for this: the first read of the new file also flushes the old file's
                 * tail. */
                const uint64_t last = f->lvl_n ? f->lvl[(f->lvl_n - 1) % FH_FRONT_LVL_N].tick : f->tick_hi + f->tick_last;
                const int64_t off = f->tick_off_us - (int64_t)f->align_ms * 1000;
                const int64_t now_tick = ((int64_t)t_read_end_us - off) / 1000 - (uint16_t)(v[n - 1].tick - v[i].tick);
                const uint64_t first = now_tick > (int64_t)last ? (uint64_t)now_tick : last + 1;
                f->tick_hi = first - v[i].tick;
                memset(f->tick_env, 0, sizeof f->tick_env);
            }
            u = f->tick_hi + v[i].tick;
            if (f->lvl_n && u <= f->lvl[(f->lvl_n - 1) % FH_FRONT_LVL_N].tick) { f->tick_last = v[i].tick; continue; }
        }
        f->tick_last = v[i].tick;
        fh_front_lvl_s *s = &f->lvl[f->lvl_n++ % FH_FRONT_LVL_N];
        s->tick = u;
        memcpy(s->dbm, v[i].dbm, 4);
        s->mask = (uint8_t)v[i].mask;
        newest = u; got = 1;
    }
    if (got) {
        f->tick_newest = newest;
        f->tick_off_us = env_push(f->tick_env, t_read_end_us, (int64_t)t_read_end_us - (int64_t)(newest * 1000)) +
                         (int64_t)f->align_ms * 1000;
        f->tick_off_ok = 1;
    }
    if (f->tick_off_ok) {
        fh_front_read_s *r = &f->reads[f->reads_n++ % FH_FRONT_READ_N];
        r->t_us = t_read_end_us; r->off_us = f->tick_off_us;
    }
    f->last_read_us = t_read_end_us;
}

void fh_front_channel(fh_front *f, int mhz, uint64_t t_us) {
    if (mhz == f->mhz) return;
    if (f->mhz) { f->mhz_change_us[0] = f->mhz_change_us[1]; f->mhz_change_us[1] = t_us; }
    f->mhz = mhz;
}

void fh_front_imu(fh_front *f, uint32_t seq, uint64_t hub_t_us, uint32_t mcu_us, const float q[4]) {
    if (!f->mcu_started) { f->mcu_started = 1; f->mcu_hi = 0; }
    else if (mcu_us < f->mcu_last && f->mcu_last - mcu_us > 0x80000000u) f->mcu_hi += 0x100000000ull;
    f->mcu_last = mcu_us;
    const uint64_t mcu = f->mcu_hi + mcu_us;
    f->imu_off_us = env_push(f->imu_env, hub_t_us, (int64_t)hub_t_us - (int64_t)mcu);
    f->imu_off_ok = 1;
    if (f->imu_n - f->imu_next >= FH_FRONT_IMU_N) f->imu_next = f->imu_n - FH_FRONT_IMU_N + 1;
    fh_front_imu_s *s = &f->imu[f->imu_n++ % FH_FRONT_IMU_N];
    s->seq = seq; s->hub_t_us = hub_t_us; s->mcu_us = mcu;
    s->t_us = (uint64_t)((int64_t)mcu + f->imu_off_us);
    memcpy(s->q, q, sizeof s->q);
}

static const fh_front_read_s *read_before(const fh_front *f, uint64_t t_us) {
    const uint64_t lo = f->reads_n > FH_FRONT_READ_N ? f->reads_n - FH_FRONT_READ_N : 0;
    uint64_t a = lo, b = f->reads_n;
    while (a < b) {
        const uint64_t m = a + (b - a) / 2;
        if (f->reads[m % FH_FRONT_READ_N].t_us <= t_us) a = m + 1; else b = m;
    }
    return &f->reads[(a > lo ? a - 1 : lo) % FH_FRONT_READ_N];
}

static uint64_t lvl_first(const fh_front *f, uint64_t tick) {
    uint64_t a = f->lvl_n > FH_FRONT_LVL_N ? f->lvl_n - FH_FRONT_LVL_N : 0, b = f->lvl_n;
    while (a < b) {
        const uint64_t m = a + (b - a) / 2;
        if (f->lvl[m % FH_FRONT_LVL_N].tick < tick) a = m + 1; else b = m;
    }
    return a;
}

static void stats(fh_front *f, fh_fblock *o) {
    float mean4 = 0, lin = 0;
    for (int i = 0; i < 4; i++) { mean4 += o->mean_db[i] / 4; lin += fh_db2lin(o->mean_db[i]); }
    if (!f->st_started) {
        f->st_started = 1;
        for (int i = 0; i < 4; i++) { f->st_mean_db[i] = o->mean_db[i] - mean4; f->st_var_db2[i] = f->st_cov1_db2[i] = f->st_prev_db[i] = 0; }
    } else
        for (int i = 0; i < 4; i++) {
            const float d = o->mean_db[i] - mean4;
            f->st_mean_db[i] += ST_ALPHA * (d - f->st_mean_db[i]);
            const float e = d - f->st_mean_db[i];
            f->st_var_db2[i] += ST_ALPHA * (e * e - f->st_var_db2[i]);
            f->st_cov1_db2[i] += ST_ALPHA * (e * f->st_prev_db[i] - f->st_cov1_db2[i]);
            f->st_prev_db[i] = e;
        }
    float var = 0, cov = 0;
    for (int i = 0; i < 4; i++) { var += f->st_var_db2[i]; cov += f->st_cov1_db2[i]; }
    o->r = var > 1e-6f ? fminf(1, fmaxf(-1, cov / var)) : 0;
    o->s = sqrtf(var / 4);
    o->eta_t = o->s > 0.5f ? fminf(1, fmaxf(0, (1 - o->r) / (1 + o->r))) : 0;

    const float level = fh_lin2db(lin);
    if (!f->st_level_tick || o->tick_c < f->st_level_tick || o->tick_c - f->st_level_tick > 2000) {
        f->st_level_tick = o->tick_c; f->st_level_prev_db = level;
    } else if (o->tick_c - f->st_level_tick >= 1000) {
        const float d = level - f->st_level_prev_db;
        f->st_qs_var += QS_ALPHA * (d * d - f->st_qs_var);
        f->st_level_tick = o->tick_c; f->st_level_prev_db = level;
    }
    o->qs = fminf(10, fmaxf(0.01f, f->st_qs_var));
}

static void cut(fh_front *f, fh_fblock *o, uint64_t tick_c) {
    o->tick_c = tick_c;
    o->mhz = f->mhz;
    const uint64_t lo = tick_c >= 5 ? tick_c - 5 : 0, hi = tick_c + 4;
    int n = 0, cnt[4] = { 0 }, dead[4] = { 0 }, sum[4] = { 0 }, sq[4] = { 0 };
    int8_t mn[4] = { 127, 127, 127, 127 }, mx[4] = { -128, -128, -128, -128 };
    int mask_set = 0, mixed = 0; uint8_t mask = 0;
    for (uint64_t k = lvl_first(f, lo); k < f->lvl_n; k++) {
        const fh_front_lvl_s *s = &f->lvl[k % FH_FRONT_LVL_N];
        if (s->tick > hi) break;
        n++;
        if (!mask_set) { mask = s->mask; mask_set = 1; }
        else if (s->mask != mask) mixed = 1;
        for (int i = 0; i < 4; i++) {
            const int8_t d = s->dbm[i];
            if (d <= -127) { dead[i]++; continue; }
            cnt[i]++; sum[i] += d; sq[i] += d * d;
            if (d < mn[i]) mn[i] = d;
            if (d > mx[i]) mx[i] = d;
        }
    }
    for (int i = 0; i < 4; i++) {
        o->mean_db[i] = cnt[i] ? (float)sum[i] / cnt[i] : -127;
        o->sd_db[i] = cnt[i] ? sqrtf(fmaxf(0, (float)sq[i] / cnt[i] - o->mean_db[i] * o->mean_db[i])) : 0;
        o->mn[i] = cnt[i] ? mn[i] : -127; o->mx[i] = cnt[i] ? mx[i] : -127;
    }
    o->mask = mixed ? 0xff : mask;
    o->eta_t = 0; o->r = 0; o->s = 0; o->qs = fminf(10, fmaxf(0.01f, f->st_qs_var));
    if (o->valid & FH_FB_LATE) return;
    if (!n) { o->valid |= FH_FB_GAP; return; }
    for (int i = 0; i < 4; i++) if (2 * dead[i] > n) { o->valid |= FH_FB_NOCHAN; return; }
    if (f->mhz_change_us[0] && f->mhz_change_us[1] - f->mhz_change_us[0] < 2000000 &&
        o->t_us + 500000 >= f->mhz_change_us[0] && o->t_us < f->mhz_change_us[1] + 2000000) { o->valid |= FH_FB_NOCHAN; return; }
    for (int i = 0; i < 4; i++) if (cnt[i] < FH_FRONT_BLOCK_MS / 2) { o->valid |= FH_FB_GAP; return; }
    o->valid |= FH_FB_LVL;
    stats(f, o);
}

int fh_front_next(fh_front *f, fh_fblock *o) {
    while (f->imu_next < f->imu_n) {
        const fh_front_imu_s *s = &f->imu[f->imu_next % FH_FRONT_IMU_N];
        const fh_front_imu_s *newest = &f->imu[(f->imu_n - 1) % FH_FRONT_IMU_N];
        memset(o, 0, sizeof *o);
        o->t_us = s->t_us; o->imu_seq = s->seq; memcpy(o->q, s->q, sizeof o->q);
        if (!f->reads_n) {
            if (newest->hub_t_us > s->hub_t_us + FH_FRONT_LATE_US) {
                f->imu_next++;
                o->tick_c = 0; o->mhz = f->mhz; o->valid = FH_FB_LATE;
                for (int i = 0; i < 4; i++) { o->mean_db[i] = -127; o->mn[i] = o->mx[i] = -127; }
                return 1;
            }
            return 0;
        }
        const fh_front_read_s *last = &f->reads[(f->reads_n - 1) % FH_FRONT_READ_N];
        const int64_t tc = ((int64_t)s->t_us - read_before(f, s->hub_t_us)->off_us + 500) / 1000;
        const uint64_t tick_c = tc > 0 ? (uint64_t)tc : 0;
        const int ready = last->t_us > s->hub_t_us && f->tick_newest >= tick_c + 4;
        const int late = last->t_us > s->hub_t_us + FH_FRONT_LATE_US || newest->hub_t_us > s->hub_t_us + FH_FRONT_LATE_US + 1000000;
        if (!ready && !late) return 0;
        f->imu_next++;
        if (!ready) o->valid = FH_FB_LATE;
        cut(f, o, tick_c);
        if (tick_c + FH_FRONT_BLOCK_MS > f->grid_tick) f->grid_tick = tick_c + FH_FRONT_BLOCK_MS;
        return 1;
    }
    if (!f->tick_off_ok) return 0;
    const fh_front_imu_s *newest = f->imu_n ? &f->imu[(f->imu_n - 1) % FH_FRONT_IMU_N] : NULL;
    if (newest && f->last_read_us < newest->hub_t_us + FH_FRONT_NOIMU_US) return 0;
    const uint64_t first = f->lvl[(f->lvl_n > FH_FRONT_LVL_N ? f->lvl_n - FH_FRONT_LVL_N : 0) % FH_FRONT_LVL_N].tick;
    if (f->grid_tick < first + 5) f->grid_tick = first + 5;
    if (f->grid_tick + 4 > f->tick_newest) return 0;
    memset(o, 0, sizeof *o);
    o->q[0] = 1;
    o->valid = FH_FB_NOIMU;
    o->t_us = (uint64_t)((int64_t)f->grid_tick * 1000 + f->tick_off_us);
    cut(f, o, f->grid_tick);
    f->grid_tick += FH_FRONT_BLOCK_MS;
    return 1;
}
