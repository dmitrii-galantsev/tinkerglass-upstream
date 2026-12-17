// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fh_plog.h"
#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "tg_contract.h"
#include "tg_foxhunt_contract.h"
#include "tg_ui.h"

#define STALL_MS 2000                   /* a live file whose seq stands this long: cov4 is not running */


static void say(fh_plog *p, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(fh_plog *p, const char *fmt, ...) {
    if (!p->io.say) return;
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    p->io.say(p->io.ctx, b);
}

static void list3(const char *v, int *o, int n) {
    for (int i = 0; i < n; i++) {
        char *e;
        o[i] = (int)strtol(v, &e, 10);
        v = *e == ',' ? e + 1 : e;
    }
}

int fh_plog_parse_live(const char *text, fh_plog_live *l) {
    memset(l, 0, sizeof *l);
    for (const char *s = text; s && *s;) {
        const char *nl = strchr(s, '\n'), *eq = strchr(s, '=');
        const size_t n = nl ? (size_t)(nl - s) : strlen(s);
        if (eq && (size_t)(eq - s) < n) {
            const size_t k = (size_t)(eq - s);
            const char *v = eq + 1;
            char val[64];
            snprintf(val, sizeof val, "%.*s", (int)(n - k - 1), v);
#define IS(key) (k == strlen(key) && !strncmp(s, key, k))
            if (IS("seq")) l->seq = (uint32_t)strtoul(val, NULL, 10);
            else if (IS("state")) l->state = !strcmp(val, "search") ? FH_LIVE_SEARCH : !strcmp(val, "recording") ? FH_LIVE_REC
                                           : !strcmp(val, "ending") ? FH_LIVE_ENDING : !strcmp(val, "ended") ? FH_LIVE_ENDED : FH_LIVE_NONE;
            else if (IS("pid")) l->pid = atoi(val);
            else if (IS("err")) snprintf(l->err, sizeof l->err, "%.7s", val);
            else if (IS("t_ms")) l->t_ms = strtoull(val, NULL, 10);
            else if (IS("max_ms")) l->max_ms = strtoull(val, NULL, 10);
            else if (IS("gain")) l->gain = atoi(val);
            else if (IS("seg")) l->seg = atoi(val);
            else if (IS("restarts")) l->restarts = atoi(val);
            else if (IS("pauses")) l->pauses = atoi(val);
            else if (IS("flips")) l->flips = atoi(val);
            else if (IS("lost")) l->lost = strtoull(val, NULL, 10);
            else if (IS("written")) l->written = strtoull(val, NULL, 10);
            else if (IS("dropped")) l->dropped = strtoull(val, NULL, 10);
            else if (IS("clip")) l->clip = atoi(val);
            else if (IS("p") && val[0]) { list3(val, l->p, 4); l->have_p = 1; }
            else if (IS("ref")) l->ref = atoi(val) & 3;
            else if (IS("valid")) l->valid = atoi(val) & 63;
            else if (IS("ph01")) l->ph01 = strtof(val, NULL);
            else if (IS("rate")) l->rate = strtof(val, NULL);
            else if (IS("imu_stale")) l->imu_stale = atoi(val) != 0;
            else if (IS("sweep")) l->arrow.sweep = strtof(val, NULL);
            else if (IS("spread01")) l->arrow.spread_high = strtof(val, NULL) > TG_PHASE_SPREAD_DEG;
            else if (IS("split")) {
                float split;
                if (sscanf(val, "%f", &split) == 1 && split >= 0) l->arrow.agreement = split <= TG_PHASE_AGREEMENT_DEG ? 1 : -1;
            }
            else if (IS("bearing")) {
                fh_phase_arrow *a = &l->arrow;
                a->ready = sscanf(val, "%f,%f,%f,%f", &a->best, &a->r, &a->next, &a->next_r) == 4;
            }
            else if (IS("att")) l->aligned = sscanf(val, "%f,%f,%f", &l->att[0], &l->att[1], &l->att[2]) == 3;
            else if (IS("deg")) l->precise = sscanf(val, "%f,%f,%f", &l->deg[0], &l->deg[1], &l->deg[2]) == 3;
            else if (IS("ph") && val[0]) list3(val, l->ph, 3);
            else if (IS("co") && val[0]) list3(val, l->co, 3);
#undef IS
        }
        s = nl ? nl + 1 : NULL;
    }
    return l->seq ? 0 : -1;
}

static int read_text(fh_plog *p, const char *path, char *buf, int n) {
    const int k = p->io.read(p->io.ctx, path, buf, n - 1);
    buf[k > 0 ? k : 0] = 0;
    return k;
}

static void poll_live(fh_plog *p, uint64_t now) {
    char b[1280];
    fh_plog_live l;
    if (read_text(p, p->live_path, b, sizeof b) <= 0 || fh_plog_parse_live(b, &l) < 0) return;
    if (l.seq != p->live.seq) p->t_seq = now;
    if (now - p->t_written >= 1000) {
        if (p->t_written && l.written >= p->written_prev)
            p->card_mbs = (float)((double)(l.written - p->written_prev) / (double)(now - p->t_written) * 1e-3);
        p->written_prev = l.written;
        p->t_written = now;
    }
    p->live = l;
}

static void poll_status(fh_plog *p) {
    char path[400];
    snprintf(path, sizeof path, "%s/STATUS", p->dir);
    char b[sizeof p->status];
    if (read_text(p, path, b, sizeof b) <= 0) return;
    b[strcspn(b, "\n")] = 0;
    if (strcmp(b, p->status)) say(p, "phase log: STATUS %s", b);
    snprintf(p->status, sizeof p->status, "%s", b);
}

static int status_is(const fh_plog *p, const char *prefix) { return !strncmp(p->status, prefix, strlen(prefix)); }
static int status_final(const fh_plog *p) {
    return status_is(p, "done") || status_is(p, "failed") || status_is(p, "interrupted");
}

static void enter(fh_plog *p, int state, int step, uint64_t now) {
    p->state = state;
    p->step = step;
    p->t_state = now;
    p->sel = 0;
}

static int blocked(fh_plog *p, int hunting) {
    if (!hunting) return FH_PLOG_WHY_HOLD;
    if (p->io.permissive(p->io.ctx) != 1) return FH_PLOG_WHY_SELINUX;
    if (p->io.free_mb(p->io.ctx) < TG_LIMIT_FOXHUNT_PHASE_MIN_FREE_MB) return FH_PLOG_WHY_FULL;
    return FH_PLOG_WHY_NONE;
}

void fh_plog_init(fh_plog *p, const fh_plog_io *io, const char *base, const char *run_dir, int max_s) {
    memset(p, 0, sizeof *p);
    p->io = *io;
    snprintf(p->base, sizeof p->base, "%s", base);
    snprintf(p->live_path, sizeof p->live_path, "%s/%s", run_dir, TG_FILE_FOXHUNT_PHASE_LIVE);
    snprintf(p->run_path, sizeof p->run_path, "%s/phase.run", run_dir);
    p->max_s = max_s;
    phase_defaults(&p->options);
}

static void end_run(fh_plog *p, int why, const char *cut, uint64_t now) {
    p->last_t_s = (int)(p->live.t_ms / 1000);
    p->last_mb = (float)(p->live.written * 1e-6);
    enter(p, why ? FH_PLOG_FAILED : FH_PLOG_SAVED, 0, now);
    p->why = why;
    p->io.pause(p->io.ctx, 0);
    p->io.write(p->io.ctx, p->run_path, "");
    const char *head = why ? "failed: " : "saved", *word = fh_plog_why_word(why);
    if (cut) head = "interrupted: ";
    if (cut) word = cut;
    say(p, "phase log: %s%s, %d s, %.1f MB, %d segment(s), %d flips, %llu samples lost, %d marks, %s", head, word,
        p->last_t_s, (double)p->last_mb, p->live.seg + 1, p->live.flips, (unsigned long long)p->live.lost, p->marks,
        p->dir);
}

static void map_leave(fh_plog *p, const char *why);
static void map_feed_live(fh_plog *p, uint64_t now);
static void to_saving(fh_plog *p, uint64_t now) {
    if (p->map.on && p->map.src == FH_AMAP_SRC_PHASE) map_leave(p, "the log ended");
    if (p->live.state < FH_LIVE_ENDING && !status_final(p)) p->io.stop(p->io.ctx, p->dir);
    enter(p, FH_PLOG_STOPPING, 1, now);
}

static void start(fh_plog *p, uint64_t now, int hunting, int mhz, int bw, int auto_s) {
    if (!auto_s && (!p->imu_hz || !isfinite(p->att[0]))) return;
    const int why = blocked(p, hunting);
    p->find.phase = FH_FIND_OFF;
    p->autorun = auto_s > 0;
    phase_options opts = p->options;
    if (auto_s > 0) opts.v[PH_SECONDS] = auto_s;
    if (why) { enter(p, FH_PLOG_BLOCKED, 0, now); p->why = why; return; }
    char name[32];
    const time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(name, sizeof name, "%Y%m%d-%H%M%S", &tm);
    p->io.mkdir(p->io.ctx, p->base);
    snprintf(p->dir, sizeof p->dir, "%s/%s", p->base, name);
    int suffix = 1;
    while (p->io.mkdir(p->io.ctx, p->dir) != 0) {
        if (++suffix > 9) { enter(p, FH_PLOG_FAILED, 0, now); p->why = FH_PLOG_WHY_CARD; return; }
        snprintf(p->dir, sizeof p->dir, "%s/%s-%d", p->base, name, suffix);
    }
    memset(&p->live, 0, sizeof p->live);
    p->status[0] = 0;
    p->marks = p->mark_n = p->mark_kind = 0;
    p->imu_lost = 0;
    p->card_mbs = 0;
    p->written_prev = p->t_written = 0;
    p->max_s = opts.v[PH_SECONDS];
    p->mhz = mhz; p->bw = bw;
    if (p->io.write(p->io.ctx, p->live_path, "")) { enter(p, FH_PLOG_FAILED, 0, now); p->why = FH_PLOG_WHY_CARD; return; }
    char meta[1024], file[400];
    int k = snprintf(meta, sizeof meta, "mhz=%d\nwidth=%d\nphase_align_ms=%d\n", mhz, bw, TG_PHASE_ALIGN_MS);
    if (!p->autorun) k += snprintf(meta + k, sizeof meta - k, "reference_yaw=%.3f\n", remainder(p->att[0] + p->zero_yaw, 360));
    for (int i = 0; i < PH_COUNT && k > 0 && k < (int)sizeof meta; i++)
        k += snprintf(meta + k, sizeof meta - (size_t)k, "%s=%d\n", phase_fields[i].key, opts.v[i]);
    if (k > 0 && k < (int)sizeof meta)
        k += snprintf(meta + k, sizeof meta - (size_t)k, "trigger=%s\n", p->autorun ? "auto" : "manual");
    snprintf(file, sizeof file, "%s/options.txt", p->dir);
    if (k <= 0 || k >= (int)sizeof meta || p->io.write(p->io.ctx, file, meta)) {
        enter(p, FH_PLOG_FAILED, 0, now); p->why = FH_PLOG_WHY_CARD; return;
    }
    char run[400];
    snprintf(run, sizeof run, "dir=%s\nmhz=%d\nbw=%d\n", p->dir, mhz, bw);
    p->io.write(p->io.ctx, p->run_path, run);
    p->io.pause(p->io.ctx, 1);
    say(p, "phase log: start %d MHz, %d s at most, into %s", mhz, p->max_s, p->dir);
    if (p->io.start(p->io.ctx, p->dir, &opts) < 0) {
        say(p, "phase log: receiver request failed");
        p->io.write(p->io.ctx, p->run_path, "");
        p->io.pause(p->io.ctx, 0);
        enter(p, FH_PLOG_FAILED, 0, now);
        p->why = FH_PLOG_WHY_TOOL;
        return;
    }
    p->why = 0;
    enter(p, FH_PLOG_STARTING, 1, now);
    p->t_seq = now;
}

int fh_plog_auto(fh_plog *p, uint64_t now, int hunting, int mhz, int bw) {
    const int s = p->options.v[PH_AUTO];
    if (s <= 0 || fh_plog_busy(p) || p->editing || p->map.on || p->axes.on) return -1;
    say(p, "phase auto: new channel %d MHz, %d MHz wide: one log of %d s", mhz, bw, s);
    start(p, now, hunting, mhz, bw, s);
    if (p->state == FH_PLOG_STARTING) return 0;
    const int why = p->why ? p->why : FH_PLOG_WHY_RUNNER;
    say(p, "phase auto: not started, no retry on this channel: %s", fh_plog_why_word(why));
    return why;
}

void fh_plog_leave(fh_plog *p, uint64_t now) {
    if (!fh_plog_busy(p)) return;
    if (p->map.on && p->map.src == FH_AMAP_SRC_PHASE) map_leave(p, "the log ended");
    end_run(p, FH_PLOG_WHY_RUNNER, "Fox Hunt is closing", now);
}

static const char *status_cut(const fh_plog *p, const char *unknown) {
    if (status_is(p, "failed")) return NULL;
    return status_is(p, "interrupted ") ? p->status + strlen("interrupted ") : unknown;
}

void fh_plog_abort(fh_plog *p, uint64_t now) {
    if (!fh_plog_busy(p)) return;
    if (p->map.on && p->map.src == FH_AMAP_SRC_PHASE) map_leave(p, "the log ended");
    poll_status(p);
    if (!status_final(p)) {
        snprintf(p->open_status, sizeof p->open_status, "%s/STATUS", p->dir);
        p->t_open = now + TG_LIMIT_FOXHUNT_PHASE_QUIT_MS + 1000;
    }
    end_run(p, FH_PLOG_WHY_RADIO, status_cut(p, "the hunt lost the radio"), now);
}

void fh_plog_settle(fh_plog *p, uint64_t now) {
    if (!p->open_status[0] || now < p->t_open) return;
    char b[32];
    const int k = read_text(p, p->open_status, b, sizeof b);
    b[strcspn(b, "\n")] = 0;
    if (k < 0 || (strncmp(b, "done", 4) && strncmp(b, "failed", 6) && strncmp(b, "interrupted", 11))) {
        p->io.write(p->io.ctx, p->open_status, "failed supervisor\n");
        say(p, "phase log: the receiver did not close %s", p->open_status);
    } else say(p, "phase log: STATUS %s", b);
    p->open_status[0] = 0;
}

void fh_plog_tick(fh_plog *p, uint64_t now, int hunting) {
    p->hunting = hunting;
    if (p->editing) return;
    if (p->state == FH_PLOG_READY || p->state == FH_PLOG_BLOCKED) {
        if (now - p->t_poll < 500 && p->t_poll) return;
        p->t_poll = now;
        const int why = blocked(p, hunting), st = why ? FH_PLOG_BLOCKED : FH_PLOG_READY;
        if (st != p->state) p->sel = 0;
        p->state = st;
        p->why = why;
        return;
    }
    if (p->state == FH_PLOG_SAVED || p->state == FH_PLOG_FAILED) return;
    if (now - p->t_poll < TG_PHASE_HUNT_PERIOD_MS) return;
    p->t_poll = now;
    const uint32_t prev = p->live.seq;
    poll_live(p, now);
    poll_status(p);
    if (!p->imu_lost && p->live.imu_stale && p->live.state == FH_LIVE_REC) {
        char path[400], line[64];
        p->imu_lost = 1;
        snprintf(path, sizeof path, "%s/options.txt", p->dir);
        snprintf(line, sizeof line, "imu_lost_ms=%llu\n", (unsigned long long)p->live.t_ms);
        if (p->io.append(p->io.ctx, path, line) < 0) say(p, "phase log: cannot write %s", path);
        say(p, "phase log: no tracker at %llu ms", (unsigned long long)p->live.t_ms);
    }
    if (p->state == FH_PLOG_REC && p->live.seq != prev) map_feed_live(p, now);
    const uint64_t age = now - p->t_state;
    if (p->state == FH_PLOG_STOPPING) {
        if (status_final(p) && hunting) {
            int why = FH_PLOG_WHY_NONE;
            if (!strcmp(p->live.err, "card")) why = FH_PLOG_WHY_CARD;
            else if (!strcmp(p->live.err, "room")) why = FH_PLOG_WHY_FULL;
            else if (p->live.err[0] || !status_is(p, "done ok") || p->live.state != FH_LIVE_ENDED || !p->live.written)
                why = FH_PLOG_WHY_RUNNER;
            end_run(p, why, why ? status_cut(p, NULL) : NULL, now);
        } else if (age > TG_LIMIT_FOXHUNT_PHASE_GRACE_S * 1000u) {
            p->io.stop(p->io.ctx, p->dir);
            end_run(p, FH_PLOG_WHY_RADIO, NULL, now);
        } else if (p->live.state == FH_LIVE_ENDED) p->step = 3;
        return;
    }
    if (status_final(p) || p->live.state >= FH_LIVE_ENDING ||
        (p->state == FH_PLOG_REC && now - p->t_seq > STALL_MS) ||
        (p->state == FH_PLOG_STARTING && age > TG_LIMIT_FOXHUNT_PHASE_GRACE_S * 1000u)) {
        to_saving(p, now);
    } else if (p->state == FH_PLOG_STARTING) {
        if (p->live.state == FH_LIVE_REC && p->live.have_p) enter(p, FH_PLOG_REC, 0, now);
        else if (p->live.state == FH_LIVE_SEARCH) p->step = 3;
        else if (p->status[0]) p->step = 2;
    }
}

void fh_plog_open(fh_plog *p, uint64_t now, int hunting) {
    if (fh_plog_busy(p)) return;
    p->sel = p->editing = p->save_error = 0;
    p->t_poll = 0;
    p->state = FH_PLOG_READY;
    p->t_state = now;
    fh_plog_tick(p, now, hunting);
}

int fh_plog_spots(const char *text, fh_ant_spot *s, int max) {
    static const fh_ant_spot GUESS[6] = { { "Fold_L", -8.5f, 5, -1, 0 }, { "Fold_R", 8.5f, 5, -1, 0 }, { "Brow_L", -3, 3.8f, -1, 0 },
                                          { "Brow_R", 3, 3.8f, -1, 0 }, { "Nose", 0, -2.5f, -1, 0 }, { "Nose", 0, -2.5f, -1, 0 } };
    int n = 0;
    for (const char *l = text; l && *l && n < max;) {
        char label[16], ch[8], kind[8];
        float x, y;
        if (sscanf(l, "spot %15s %f %f %7s %7s", label, &x, &y, ch, kind) == 5 && fabsf(x) <= 20 && fabsf(y) <= 20) {
            fh_ant_spot *t = &s[n++];
            snprintf(t->label, sizeof t->label, "%s", label);
            for (char *c = t->label; *c; c++) if (*c == '_') *c = ' ';
            t->x_cm = x; t->y_cm = y;
            t->chain = ch[0] >= '0' && ch[0] <= '3' && !ch[1] ? ch[0] - '0' : -1;
            t->known = !strcmp(kind, "known");
        }
        l = strchr(l, '\n');
        if (l) l++;
    }
    if (n) return n;
    for (int i = 0; i < 6 && i < max; i++) {
        s[i] = GUESS[i];
        for (char *c = s[i].label; *c; c++) if (*c == '_') *c = ' ';
    }
    return max < 6 ? max : 6;
}

void fh_find_start(fh_find *f, uint64_t now) {
    memset(f, 0, sizeof *f);
    f->phase = FH_FIND_BASE;
    f->t0 = now;
}

void fh_find_feed(fh_find *f, uint64_t now, const float db[4], int ok) {
    if (f->phase == FH_FIND_OFF) return;
    if (!ok) { f->phase = FH_FIND_NOLEVELS; f->n = 0; f->t0 = now; return; }
    if (f->phase == FH_FIND_NOLEVELS) { f->phase = FH_FIND_BASE; f->t0 = now; }
    if (f->phase == FH_FIND_BASE) {
        if (!f->n) memset(f->base, 0, sizeof f->base);
        for (int i = 0; i < 4; i++) f->base[i] += db[i];
        f->n++;
        if (now - f->t0 >= FH_FIND_BASE_MS) {
            for (int i = 0; i < 4; i++) f->cur[i] = f->base[i] /= (float)f->n;
            f->phase = FH_FIND_WATCH;
            f->t = now;
        }
        return;
    }
    const float k = (float)(now - f->t) / 300.0f;
    f->t = now;
    for (int i = 0; i < 4; i++) f->cur[i] += (db[i] - f->cur[i]) * (k > 1 ? 1 : k);
}

int fh_find_result(const fh_find *f, float drop[4], float *margin) {
    int best = -1;
    float top = -1e9f, next = -1e9f;
    for (int i = 0; i < 4; i++) {
        drop[i] = f->phase == FH_FIND_WATCH ? f->base[i] - f->cur[i] : 0;
        if (drop[i] > top) { next = top; top = drop[i]; best = i; }
        else if (drop[i] > next) next = drop[i];
    }
    if (margin) *margin = top - next;
    return f->phase == FH_FIND_WATCH && top >= FH_FIND_DB ? best : -1;
}

int fh_plog_spots_format(const fh_ant_spot *s, int n, char *out, int max) {
    int k = snprintf(out, (size_t)max, "# spot <label> <x_cm> <y_cm> <chain|-> <known|guess>\n");
    for (int i = 0; i < n && k < max; i++) {
        char label[16], ch[4] = "-";
        snprintf(label, sizeof label, "%s", s[i].label);
        for (char *c = label; *c; c++) if (*c == ' ') *c = '_';
        if (s[i].chain >= 0 && s[i].chain <= 3) snprintf(ch, sizeof ch, "%d", s[i].chain);
        k += snprintf(out + k, (size_t)(max - k), "spot %s %.1f %.1f %s %s\n", label, (double)s[i].x_cm, (double)s[i].y_cm, ch,
                      s[i].known ? "known" : "guess");
    }
    return k < max ? k : -1;
}

void fh_plog_map_paths(fh_plog *p, const char *data_dir, const char *sess_dir) {
    snprintf(p->data_dir, sizeof p->data_dir, "%s", data_dir);
    snprintf(p->sess_dir, sizeof p->sess_dir, "%s", sess_dir);
}

static void axes_drain(fh_plog *p) {
    char l[8][256];
    int n;
    while ((n = fh_axes_drain(&p->axes, l, 8)) > 0) for (int i = 0; i < n; i++) say(p, "%s", l[i]);
}

void fh_plog_attitude(fh_plog *p, uint64_t now, float yaw, float pitch, float roll, int imu_hz, float floor_dbm) {
    p->att[0] = yaw; p->att[1] = pitch; p->att[2] = roll;
    p->floor_db = floor_dbm;
    p->imu_hz = imu_hz;
    if (p->axes.on) { fh_axes_feed(&p->axes, now, yaw, pitch, roll, imu_hz); axes_drain(p); }
}

static void axes_start(fh_plog *p, uint64_t now) {
    p->find.phase = FH_FIND_OFF;
    fh_axes_start(&p->axes, now);
    axes_drain(p);
}

static void axes_save(fh_plog *p) {
    static char t[2048];
    char made[32], path[400];
    const time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(made, sizeof made, "%Y-%m-%dT%H:%M:%S", &tm);
    struct timespec bt;
    clock_gettime(CLOCK_BOOTTIME, &bt);
    snprintf(path, sizeof path, "%s/%s", p->data_dir, TG_FILE_FOXHUNT_AXES);
    const int ok = p->data_dir[0] && fh_axes_file(&p->axes, made, (long)bt.tv_sec, t, sizeof t) > 0 && p->io.write(p->io.ctx, path, t) == 0;
    fh_axes_saved(&p->axes, ok);
    if (ok) { p->axes_saves++; say(p, "axes: saved %s", path); }
    axes_drain(p);
    p->sel = 0;
}

static uint64_t mono_us_(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000;
}

static void map_mark(fh_plog *p, const char *line) {
    if (p->mark_n >= TG_LIMIT_FOXHUNT_PHASE_MARKS) return;
    char step[16] = "", ph[16] = "", path[400], out[96];
    if (sscanf(line, "map %15s %15s", step, ph) < 1) return;
    if (!strncmp(ph, "t=", 2)) snprintf(ph, sizeof ph, "end");
    snprintf(path, sizeof path, "%s/marks.txt", p->dir);
    snprintf(out, sizeof out, "mark %d %llu map %s %s\n", ++p->mark_n, (unsigned long long)mono_us_(), step, ph);
    if (p->io.append(p->io.ctx, path, out) < 0) say(p, "phase log: cannot write %s", path);
}

static void map_drain(fh_plog *p) {
    char l[8][320];
    int mk[8], n;
    while ((n = fh_amap_drain(&p->map, l, mk, 8)) > 0)
        for (int i = 0; i < n; i++) {
            say(p, "%s", l[i]);
            if (mk[i] && p->map.src == FH_AMAP_SRC_PHASE && fh_plog_busy(p)) map_mark(p, l[i]);
        }
}

/* the whole table, saved or not, once per run: the session's dir, and the log's when the levels were cov4's */
static void map_table(fh_plog *p) {
    if (p->map_table) return;
    p->map_table = 1;
    static char t[8192];
    if (fh_amap_table(&p->map, t, sizeof t) < 0) return;
    char name[32], path[400];
    const time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(name, sizeof name, "antmap-%H%M%S.txt", &tm);
    const char *dirs[2] = { p->sess_dir, p->map.src == FH_AMAP_SRC_PHASE ? p->dir : "" };
    for (int i = 0; i < 2; i++) {
        if (!dirs[i][0]) continue;
        snprintf(path, sizeof path, "%s/%s", dirs[i], name);
        if (p->io.write(p->io.ctx, path, t) < 0) say(p, "map: cannot write %s", path);
        else say(p, "map: table %s", path);
    }
}

static void map_feed(fh_plog *p, uint64_t now, const fh_amap_in *in) {
    if (!p->map.on) return;
    fh_amap_feed(&p->map, now, in);
    if (p->map.summary) map_table(p);
    map_drain(p);
}

static void map_leave(fh_plog *p, const char *why) {
    if (!p->map.on) return;
    if (why) say(p, "map: %s", why);
    fh_amap_key(&p->map, TG_UI_BACK, 0);
    map_drain(p);
    p->sel = 0;
}

static void map_start(fh_plog *p, uint64_t now) {
    p->find.phase = FH_FIND_OFF;
    p->map_table = 0;
    p->acc_n = p->acc_bad = 0;
    p->t_acc = now;
    fh_amap_start(&p->map, p->state == FH_PLOG_REC ? FH_AMAP_SRC_PHASE : FH_AMAP_SRC_LOG, now);
    map_drain(p);
}

static void map_save(fh_plog *p, int mhz, int bw) {
    static char t[4096];
    char made[32], path[400];
    const time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(made, sizeof made, "%Y-%m-%dT%H:%M:%S", &tm);
    if (p->map.src == FH_AMAP_SRC_PHASE) { mhz = p->mhz; bw = p->bw; }
    snprintf(path, sizeof path, "%s/%s", p->data_dir, p->map.src == FH_AMAP_SRC_PHASE ? TG_FILE_FOXHUNT_ANTENNAS_PHASE : TG_FILE_FOXHUNT_ANTENNAS);
    const int ok = p->data_dir[0] && fh_amap_file(&p->map, made, mhz, bw, t, sizeof t) > 0 && p->io.write(p->io.ctx, path, t) == 0;
    fh_amap_saved(&p->map, ok);
    if (ok) { p->map_saves++; say(p, "map: saved %s", path); }
    map_table(p);
    map_drain(p);
}

void fh_plog_levels(fh_plog *p, uint64_t now, const float db[4], int ok) {
    fh_find_feed(&p->find, now, db, ok);
    if (!p->map.on || p->map.src != FH_AMAP_SRC_LOG) return;
    if (ok) { for (int k = 0; k < 4; k++) p->acc[k] = p->acc_n ? p->acc[k] + db[k] : db[k]; p->acc_n++; }
    else p->acc_bad++;
    if (now - p->t_acc < FH_AMAP_RATE_MS) return;
    p->t_acc = now;
    fh_amap_in in = { { 0 }, p->acc_n > 0, p->att[0], p->att[1], p->att[2], p->floor_db, 1, 0, 0, 0 };
    for (int k = 0; k < 4 && p->acc_n; k++) in.L[k] = p->acc[k] / (float)p->acc_n;
    p->acc_n = p->acc_bad = 0;
    map_feed(p, now, &in);
}

static void map_feed_live(fh_plog *p, uint64_t now) {
    if (!p->map.on || p->map.src != FH_AMAP_SRC_PHASE) return;
    const fh_plog_live *l = &p->live;
    int coh = l->valid != 0;
    for (int i = 0; i < 3; i++) if (l->co[i] >= 50) coh = 1;
    fh_amap_in in = { { 0 }, l->have_p && l->aligned, l->att[0], l->att[1], l->att[2], 0, l->gain < 30 && coh, l->clip, l->ph01, l->valid & 1 };
    for (int k = 0; k < 4; k++) in.L[k] = l->p[k] / 10.0f;
    map_feed(p, now, &in);
}

static void find_start(fh_plog *p, uint64_t now) {
    fh_find_start(&p->find, now);
    p->sel = 0;
}

int fh_plog_busy(const fh_plog *p) {
    return p->state == FH_PLOG_STARTING || p->state == FH_PLOG_REC || p->state == FH_PLOG_STOPPING;
}

static void mark(fh_plog *p) {
    if (p->mark_n >= TG_LIMIT_FOXHUNT_PHASE_MARKS) return;
    char path[400], line[64];
    snprintf(path, sizeof path, "%s/marks.txt", p->dir);
    snprintf(line, sizeof line, "mark %d %llu %s\n", ++p->mark_n, (unsigned long long)mono_us_(), FH_MARK[p->mark_kind]);
    if (p->io.append(p->io.ctx, path, line) < 0) say(p, "phase log: cannot write %s", path);
    else {
        p->marks++;
        if (p->mark_kind > 0 && p->mark_kind < 7) p->mark_kind += p->mark_kind % 2 ? 1 : -1;
    }
}

static int sel_key(fh_plog *p, int key, int n) {
    if (key != TG_UI_LEFT && key != TG_UI_RIGHT && key != TG_UI_UP && key != TG_UI_DOWN) return 0;
    if (key == TG_UI_RIGHT || key == TG_UI_DOWN) { if (p->sel < n - 1) p->sel++; }
    else if (p->sel > 0) p->sel--;
    return 1;
}

int fh_plog_key(fh_plog *p, int key, uint64_t now, int mhz, int bw) {
    if (p->editing) {
        const int i = p->sel;
        const phase_field *f = &phase_fields[i];
        if (key == TG_UI_UP && i > 0) p->sel--;
        if (key == TG_UI_DOWN && i + 1 < PH_COUNT) p->sel++;
        if (key == TG_UI_LEFT || key == TG_UI_RIGHT)
            phase_set(&p->draft, i, p->draft.v[i] + (key == TG_UI_RIGHT ? f->step : -f->step));
        if (key == TG_UI_OK) {
            if (p->io.persist && p->io.persist(p->io.ctx, &p->draft)) { p->save_error = 1; return 0; }
            p->options = p->draft;
        }
        if (key == TG_UI_BACK || key == TG_UI_OK) p->editing = p->sel = p->save_error = 0;
        return 0;
    }
    if (p->axes.on) {
        const int r = fh_axes_key(&p->axes, key, now);
        if (r == 2) axes_save(p);
        else if (r == 1) p->sel = 0;
        axes_drain(p);
        return 0;
    }
    if (p->map.on) {
        const int r = fh_amap_key(&p->map, key, now);
        if (r == 2) map_save(p, mhz, bw);
        else if (r == 1) { map_drain(p); p->sel = 0; }
        else { if (p->map.summary) map_table(p); map_drain(p); }
        return 0;
    }
    if (p->find.phase && (p->state == FH_PLOG_READY || p->state == FH_PLOG_BLOCKED)) {      /* Again, Done */
        if (sel_key(p, key, 2)) return 0;
        if (key == TG_UI_OK && p->sel == 0) find_start(p, now);
        else if (key == TG_UI_OK || key == TG_UI_BACK) { p->find.phase = FH_FIND_OFF; p->sel = 0; }
        return 0;
    }
    switch (p->state) {
    case FH_PLOG_READY:                                                                 /* Start, Find, Map, Axes */
        if (sel_key(p, key, 5)) return 0;
        if (key == TG_UI_OK && p->sel == 4) { p->editing = 1; p->sel = 0; p->draft = p->options; return 0; }
        if (key == TG_UI_OK && p->sel == 1) find_start(p, now);
        else if (key == TG_UI_OK && p->sel == 2) map_start(p, now);
        else if (key == TG_UI_OK && p->sel == 3) axes_start(p, now);
        else if (key == TG_UI_OK) start(p, now, p->hunting, mhz, bw, 0);
        return key == TG_UI_BACK;
    case FH_PLOG_BLOCKED:                                                               /* Find, Map, Axes */
        if (sel_key(p, key, 3)) return 0;
        if (key == TG_UI_OK && p->sel == 1) map_start(p, now);
        else if (key == TG_UI_OK && p->sel == 2) axes_start(p, now);
        else if (key == TG_UI_OK) find_start(p, now);
        return key == TG_UI_BACK;
    case FH_PLOG_REC:
        if (!p->sel && key == TG_UI_UP) {
            static const int next[] = { 1, 3, 2, 5, 4, 7, 6, 0 };
            p->mark_kind = next[p->mark_kind];
            return 0;
        }
        if (sel_key(p, key, 3)) return 0;
        else if (key == TG_UI_OK && p->sel == 0) mark(p);
        else if (key == TG_UI_OK && p->sel == 2) map_start(p, now);
        else if (key == TG_UI_OK) {
            to_saving(p, now);
        }
        return 0;
    case FH_PLOG_SAVED:
    case FH_PLOG_FAILED:
        if (sel_key(p, key, 2)) return 0;
        if (key == TG_UI_OK && p->sel == 0) { start(p, now, p->hunting, mhz, bw, 0); return 0; }
        return key == TG_UI_BACK || key == TG_UI_OK;
    default:
        return 0;
    }
}

void fh_plog_view_of(const fh_plog *p, fh_plog_view *v) {
    memset(v, 0, sizeof *v);
    v->editing = p->editing;
    v->save_error = p->save_error;
    v->autorun = p->autorun && p->state != FH_PLOG_READY && p->state != FH_PLOG_BLOCKED;
    if (p->editing) v->option = p->draft.v[p->sel];
    v->ref = p->live.ref;
    v->rate = p->live.rate;
    v->state = p->state;
    v->why = p->why;
    v->step = p->step;
    v->sel = p->sel;
    v->max_s = p->max_s;
    v->marks = p->marks;
    v->mark_kind = p->mark_kind;
    v->imu_stale = p->live.imu_stale;
    v->imu_hz = p->imu_hz;
    const int run = p->state != FH_PLOG_READY && p->state != FH_PLOG_BLOCKED;
    const fh_plog_live *l = &p->live;
    if (run) {
        v->t_s = p->state == FH_PLOG_SAVED || p->state == FH_PLOG_FAILED ? p->last_t_s : (int)(l->t_ms / 1000);
        if (l->max_ms) v->max_s = (int)(l->max_ms / 1000);
        v->seg = l->seg + 1;
        v->restarts = l->restarts;
        v->pauses = l->pauses;
        v->flips = l->flips;
        v->lost = (long)l->lost;
        v->gain = l->gain;
        v->size_mb = (float)(l->written * 1e-6);
        v->card_mbs = p->card_mbs;
    }
    if (p->state == FH_PLOG_REC) {
        v->no_levels = !l->have_p;
        v->arrow = l->arrow;
        v->arrow.ready &= l->aligned && !l->imu_stale;
        v->arrow.best = remainderf(l->arrow.best - l->att[0], 360);
        v->arrow.next = remainderf(l->arrow.next - l->att[0], 360);
        int coh = l->valid != 0;
        for (int i = 0; i < 4; i++) v->ant_db[i] = l->p[i] / 10.0f;
        for (int i = 0; i < 3; i++) { v->ph[i] = l->precise ? l->deg[i] : (float)l->ph[i]; v->co[i] = l->co[i] / 100.0f; if (l->co[i] >= 50) coh = 1; }
        v->no_signal = l->have_p && l->gain >= 30 && !coh;
    } else {
        v->src_dbm = 1;
        v->no_levels = p->state == FH_PLOG_STARTING || p->state == FH_PLOG_STOPPING;
    }
    v->find = (p->state == FH_PLOG_READY || p->state == FH_PLOG_BLOCKED) ? p->find.phase : FH_FIND_OFF;
    v->find_chain = v->find ? fh_find_result(&p->find, v->drop, NULL) : -1;
    fh_amap_view_of(&p->map, &v->map);
    fh_axes_view_of(&p->axes, &v->axes);
    if (p->last_t_s || p->last_mb > 0)
        snprintf(v->last, sizeof v->last, "%02d:%02d, %.0f MB", p->last_t_s / 60, p->last_t_s % 60, (double)p->last_mb);
}

void fh_plog_panel_text(const fh_plog *p, char *out, int n) {
    if (p->state == FH_PLOG_REC) {
        const int t = (int)(p->live.t_ms / 1000);
        snprintf(out, (size_t)n, "REC %02d:%02d", t / 60, t % 60);
    } else if (p->state == FH_PLOG_STARTING || p->state == FH_PLOG_STOPPING) snprintf(out, (size_t)n, "%s", fh_plog_state_word(p->state));
    else
        snprintf(out, (size_t)n, "%s", fh_auto_word(p->au.state == FH_AUTO_REC ? FH_AUTO_NONE : p->au.state));
}
