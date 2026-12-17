// SPDX-License-Identifier: AGPL-3.0-or-later
/* Fox Hunt: threads, keys, status file and exit (app-plan 2.3 to 2.5), plus --replay and, on the host, --sim.
 * The engine thread writes the LVL, CHAN, IMU and command records in the order it feeds them to the front end, and
 * drains blocks after each one, so a replay that feeds the records in file order cuts the same blocks. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "tg_contract.h"
#include "tg_foxhunt_contract.h"
#include "tg_hub.h"
#include "tg_status.h"
#include "tg_request.h"
#include "../radio/fh_coord.h"
#include "tg_ui.h"
#include "tgc.h"
#include "../radio/fh_s2w.h"
#include "../radio/fh_tail.h"
#include "../radio/fh_meter.h"
#include "../log/fh_log.h"
#include "../log/fh_logread.h"
#include "../engine/fh_cfg.h"
#include "../engine/fh_engine.h"
#include "../engine/fh_front.h"
#include "../hud/fh_hud.h"
#include "../hud/fh_panel.h"
#include "../hud/fh_screens.h"
#include "fh_flow.h"
#include "fh_gfx.h"
#include "fh_plog.h"
#include "../phaselog/hunt.h"
#include "fh_report.h"
#ifdef TG_HOST
#include "../sim/fh_sim.h"
#endif

#ifndef TG_BUILD_VERSION
#define TG_BUILD_VERSION "dev"
#endif

void fh_log_wait_idle(fh_log *l);

#define KEY_CMD 0x80                /* KEY.key with this bit: an engine command, applied at this point of the inputs */
#define READ_MAX (24 * (FH_REC_LVL_MAX - 1))
#define POLL_MS 20
#define LOG_STOPPED_US 15000000             /* a retune reloads the radio: about 11 s without levels */
#define RQ_N 64
#define IQ_N 1024
#define CQ_N 32
#define LOG_MAX (256 << 10)

enum { MODE_HUNT, MODE_PANEL, MODE_CAL, MODE_PLOG };
enum { HUB_OK, HUB_NONE, HUB_UNAVAILABLE, HUB_FAILED };
enum { CPU_TAIL, CPU_HUB, CPU_ENGINE, CPU_MAIN };

static uint64_t now_ns(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static uint64_t mono_us(void) { return now_ns(CLOCK_MONOTONIC) / 1000; }
static uint32_t thread_cpu_ms(void) { return (uint32_t)(now_ns(CLOCK_THREAD_CPUTIME_ID) / 1000000); }

static void sleep_us(uint64_t us) {
    struct timespec ts = { (time_t)(us / 1000000), (long)(us % 1000000) * 1000 };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

/* ---- the app's own log (run/foxhunt/foxhunt.log) and tinkerglass.log --------------------------------------- */

static char g_log_path[TGC_PATH_MAX];
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;

static void say(char level, const char *fmt, ...) {
    char s[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_log_mu);
    tgc_log(level, "foxhunt", "%s", s);
    struct stat st;
    if (!g_log_path[0]) { pthread_mutex_unlock(&g_log_mu); return; }
    if (stat(g_log_path, &st) == 0 && st.st_size > LOG_MAX) {
        char old[TGC_PATH_MAX + 8];
        snprintf(old, sizeof old, "%s.1", g_log_path);
        rename(g_log_path, old);
    }
    FILE *f = fopen(g_log_path, "a");
    if (f) {
        char ts[40];
        tgc_iso_time(ts, sizeof ts, tgc_now_ms());
        fprintf(f, "%s %c %s\n", ts, level, s);
        fclose(f);
    }
    pthread_mutex_unlock(&g_log_mu);
}

static void put_txt(fh_log *l, const char *fmt, ...) {
    char s[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    fh_log_put(l, FH_REC_TXT, s, n < (int)sizeof s ? n : (int)sizeof s - 1);
}

/* ---- settings ---------------------------------------------------------------------------------------------- */

static int cfg_format(const fh_cfg *c, char *out, int max) {
    static const char *const arrow[] = { "3D", "Flat", "Off" }, *const map[] = { "Heading up", "North up", "Off" },
                             *const target[] = { "Still", "Moving" }, *const env[] = { "Open", "Trees", "Indoor" },
                             *const units[] = { "m", "ft" };
    char peak[8], power[8], profile[12];
    if (c->peak_hold_s) snprintf(peak, sizeof peak, "%d s", c->peak_hold_s); else snprintf(peak, sizeof peak, "Off");
    if (c->tx_power_mw) snprintf(power, sizeof power, "%d", c->tx_power_mw); else snprintf(power, sizeof power, "?");
    if (c->profile > 1) snprintf(profile, sizeof profile, "%d", c->profile); else snprintf(profile, sizeof profile, "Default");
#define PICK(a, i) a[(i) < 0 || (i) >= (int)(sizeof a / sizeof *a) ? 0 : (i)]
    const int n = snprintf(out, (size_t)max,
                           "arrow=%s\nminimap=%s\npeak_hold=%s\nbars=%d\ntarget=%s\nenvironment=%s\ntx_power=%s\nunits=%s\n"
                           "profile=%s\nexpert=%d\nlog=%d\nlog_raw=%d\nlog_cap_gb=%d\nalign_ms=%d\nnoise_dbm=%d\nhorizon=%d\nfps=%d\n"
                           "width=%d\nfreq_mhz=%d\n",
                           PICK(arrow, c->arrow), PICK(map, c->minimap), peak, c->bars, PICK(target, c->target),
                           PICK(env, c->environment), power, PICK(units, c->units), profile, c->expert, c->log,
                           c->log_raw, c->log_cap_gb, c->align_ms, c->noise_dbm, c->horizon, c->fps, c->width, c->freq_mhz);
#undef PICK
    return n < max ? n : max - 1;
}

static void cfg_persist(const fh_cfg *c, int row) {
    char text[1024], key[24] = "", val[24] = "";
    cfg_format(c, text, sizeof text);
    const char *k = row == FH_ROW_ARROW ? "arrow=" : row == FH_ROW_MINIMAP ? "minimap=" : row == FH_ROW_TARGET ? "target="
                  : row == FH_ROW_LOGGING ? "log=" : row == FH_ROW_WIDTH ? "width=" : NULL;
    const char *p = k ? strstr(text, k) : NULL;
    if (!p) return;
    snprintf(key, sizeof key, "%.*s", (int)(strlen(k) - 1), k);
    const char *v = p + strlen(k), *e = strchr(v, '\n');
    snprintf(val, sizeof val, "%.*s", (int)(e ? e - v : (long)strlen(v)), v);
    const char *keys[1] = { key }, *vals[1] = { val };
    int reload = 0;
    char bad[64];
    if (tgc_cfg_set("foxhunt", 1, keys, vals, &reload, bad, sizeof bad) < 0) say('W', "cannot store %s=%s", key, val);
}

/* the channel and width taken, for Last */
static void cfg_store_take(int mhz, int bw) {
    char f[16], w[8], bad[64];
    snprintf(f, sizeof f, "%d", mhz);
    snprintf(w, sizeof w, "%d", bw);
    const char *keys[2] = { "freq_mhz", "width" }, *vals[2] = { f, w };
    int reload = 0;
    if (tgc_cfg_set("foxhunt", 2, keys, vals, &reload, bad, sizeof bad) < 0) say('W', "cannot store the channel %d, %d MHz", mhz, bw);
}

typedef struct { char path[TGC_PATH_MAX]; struct timespec mtime; off_t size; int seen; } cfg_watch;

static int cfg_load(cfg_watch *w, fh_cfg *out, int force) {
    struct stat st;
    const int have = stat(w->path, &st) == 0;
    if (!force && w->seen && have == (w->seen == 2) &&
        (!have || (st.st_mtim.tv_sec == w->mtime.tv_sec && st.st_mtim.tv_nsec == w->mtime.tv_nsec && st.st_size == w->size)))
        return 0;
    w->seen = have ? 2 : 1;
    if (have) { w->mtime = st.st_mtim; w->size = st.st_size; }
    static char text[4096];
    if (!have || tgc_read(w->path, text, sizeof text) < 0) text[0] = 0;
    fh_cfg_parse(text, out);
    return 1;
}

/* ---- queues ------------------------------------------------------------------------------------------------ */

typedef struct {
    uint64_t t0, t1, off;
    uint32_t file_id;
    int chan, mhz;
    uint16_t mhz_tick;
    int n;
    fh_s2w_level v[FH_REC_LVL_MAX];
} readmsg;

typedef struct { uint32_t seq, mcu_us; uint64_t hub_t_us, recv_us; float q[4]; } imumsg;
typedef struct { int cmd; fh_cfg cfg; } cmdmsg;

typedef struct {
    pthread_mutex_t mu;
    uint32_t head, n, cap, size, hw;
    uint32_t drops;
    uint8_t *buf;
} queue;

static void q_init(queue *q, void *buf, uint32_t size, uint32_t cap) {
    pthread_mutex_init(&q->mu, NULL);
    q->buf = buf; q->size = size; q->cap = cap;
}

static void *q_slot(queue *q) {             /* lock held by the caller; NULL when full */
    if (q->n == q->cap) { q->drops++; return NULL; }
    return q->buf + (size_t)((q->head + q->n) % q->cap) * q->size;
}

static void q_commit(queue *q) { if (++q->n > q->hw) q->hw = q->n; }

static int q_pop(queue *q, void *out) {
    pthread_mutex_lock(&q->mu);
    const int ok = q->n > 0;
    if (ok) {
        memcpy(out, q->buf + (size_t)q->head * q->size, q->size);
        q->head = (q->head + 1) % q->cap;
        q->n--;
    }
    pthread_mutex_unlock(&q->mu);
    return ok;
}

static int q_peek_t(queue *q, size_t off, uint64_t *t) {
    pthread_mutex_lock(&q->mu);
    const int ok = q->n > 0;
    if (ok) memcpy(t, q->buf + (size_t)q->head * q->size + off, sizeof *t);
    pthread_mutex_unlock(&q->mu);
    return ok;
}

static int q_push(queue *q, const void *m) {
    pthread_mutex_lock(&q->mu);
    void *s = q_slot(q);
    if (s) { memcpy(s, m, q->size); q_commit(q); }
    pthread_mutex_unlock(&q->mu);
    return s != NULL;
}

/* ---- ingest: the one path from inputs to the engine, live, simulated and replayed ------------------------- */

typedef struct {
    fh_front f;
    fh_engine *e;
    fh_log *log;
    uint8_t imu[1 + FH_REC_IMU_MAX * sizeof(fh_rec_imu_s)];
    int imu_n;
    uint64_t imu_t;
    uint32_t blocks, last_seq, last_mcu;
    uint64_t last_imu_t, est_ns, est_n, chan_hi;
    uint16_t chan_last;
    uint32_t file_id;
    float q[4];
} ingest;

static void ing_init(ingest *g, fh_engine *e, fh_log *log, const fh_cfg *c, const char *cal_path) {
    fh_engine *keep = e;
    memset(g, 0, sizeof *g);
    g->e = keep; g->log = log;
    g->q[0] = 1;
    char text[1024];
    fh_log_put(log, FH_REC_CFG, text, cfg_format(c, text, sizeof text));
    fh_front_init(&g->f, c->align_ms);
    fh_engine_init(g->e, c, cal_path);
    fh_engine_set_log(g->e, log);
}

static void ing_blocks(ingest *g) {
    fh_fblock b;
    while (fh_front_next(&g->f, &b)) {
        const uint64_t t0 = now_ns(CLOCK_MONOTONIC);
        fh_engine_block(g->e, &b);
        g->est_ns += now_ns(CLOCK_MONOTONIC) - t0;
        g->est_n++;
        g->blocks++;
    }
}

static void ing_flush_imu(ingest *g) {
    if (!g->imu_n) return;
    g->imu[0] = (uint8_t)g->imu_n;
    fh_log_put_at(g->log, FH_REC_IMU, g->imu_t, g->imu, 1 + g->imu_n * (int)sizeof(fh_rec_imu_s));
    g->imu_n = 0;
}

static void ing_imu(ingest *g, const imumsg *m) {
    fh_rec_imu_s s = { m->seq, m->hub_t_us, m->mcu_us, { m->q[0], m->q[1], m->q[2], m->q[3] }, m->recv_us };
    memcpy(g->imu + 1 + (size_t)g->imu_n * sizeof s, &s, sizeof s);
    g->imu_t = m->recv_us;
    if (++g->imu_n == FH_REC_IMU_MAX) ing_flush_imu(g);
    fh_front_imu(&g->f, m->seq, m->hub_t_us, m->mcu_us, m->q);
    g->last_seq = m->seq; g->last_mcu = m->mcu_us; g->last_imu_t = m->hub_t_us;
    memcpy(g->q, m->q, sizeof g->q);
    ing_blocks(g);
}

static void ing_chan(ingest *g, int mhz, uint16_t msg, uint64_t tick_unwrapped, uint64_t t_us) {
    ing_flush_imu(g);
    const fh_rec_chan c = { (uint16_t)mhz, msg, tick_unwrapped };
    fh_log_put_at(g->log, FH_REC_CHAN, t_us, &c, sizeof c);
    fh_front_channel(&g->f, mhz, t_us);
}

static void ing_lvl(ingest *g, const fh_rec_lvl *h, const fh_s2w_level *v) {
    static _Thread_local uint8_t buf[sizeof(fh_rec_lvl) + FH_REC_LVL_MAX * sizeof(fh_rec_lvl_s)];
    ing_flush_imu(g);
    memcpy(buf, h, sizeof *h);
    for (int i = 0; i < h->n; i++) {
        fh_rec_lvl_s s = { v[i].tick, { v[i].dbm[0], v[i].dbm[1], v[i].dbm[2], v[i].dbm[3] } };
        memcpy(buf + sizeof *h + (size_t)i * sizeof s, &s, sizeof s);
    }
    fh_log_put_at(g->log, FH_REC_LVL, h->t_read1_us, buf, (int)(sizeof *h + h->n * sizeof(fh_rec_lvl_s)));
    fh_front_levels(&g->f, v, h->n, h->t_read1_us);
    g->file_id = h->file_id;
    ing_blocks(g);
}

static void ing_read(ingest *g, const readmsg *m) {
    if (m->chan) {
        if (m->mhz_tick < g->chan_last && g->chan_last - m->mhz_tick > 32768) g->chan_hi += 65536;
        g->chan_last = m->mhz_tick;
        ing_chan(g, m->mhz, 0, g->chan_hi + m->mhz_tick, m->t1);
    }
    fh_rec_lvl h = { m->t0, m->t1, m->file_id, m->off, (uint16_t)m->n };
    ing_lvl(g, &h, m->v);
}

static void ing_cmd(ingest *g, int cmd, const fh_cfg *c, uint64_t t_us) {
    ing_flush_imu(g);
    static fh_hud_in a, b;
    fh_engine_snapshot(g->e, &a);
    if (cmd == FH_CMD_CONFIG) {
        char text[1024];
        fh_log_put_at(g->log, FH_REC_CFG, t_us, text, cfg_format(c, text, sizeof text));
        fh_engine_config(g->e, c);
        g->f.align_ms = c->align_ms;
    }
    fh_engine_cmd(g->e, cmd, 0);
    fh_engine_snapshot(g->e, &b);
    const fh_rec_key k = { (uint8_t)(KEY_CMD | cmd), a.state, b.state };
    fh_log_put_at(g->log, FH_REC_KEY, t_us, &k, sizeof k);
}

static void ing_sync(ingest *g, uint64_t file_size, uint64_t t_us) {
    fh_rec_sync s;
    memset(&s, 0, sizeof s);
    s.realtime_ns = now_ns(CLOCK_REALTIME); s.mono_ns = now_ns(CLOCK_MONOTONIC); s.boot_ns = now_ns(CLOCK_BOOTTIME);
    s.tick_unwrapped = g->f.tick_newest; s.tick_read_us = g->f.last_read_us; s.tick_raw = g->f.tick_last;
    s.imu_seq = g->last_seq; s.mcu_us = g->last_mcu; s.imu_t_us = g->last_imu_t;
    s.file_id = g->file_id; s.file_size = file_size;
    s.behind = g->f.last_read_us && g->last_imu_t > g->f.last_read_us ? g->last_imu_t - g->f.last_read_us : 0;
    fh_log_put_at(g->log, FH_REC_SYNC, t_us, &s, sizeof s);
}

/* ---- the live app ------------------------------------------------------------------------------------------ */

typedef struct {
    fh_cfg cfg;
    fh_log *log;
    ingest ing;
    char blackbox[TGC_PATH_MAX], data_dir[TGC_PATH_MAX], run_dir[TGC_PATH_MAX], status_path[TGC_PATH_MAX];
    char cal_path[TGC_PATH_MAX], sess_dir[TGC_PATH_MAX], analog_dir[TGC_PATH_MAX];
    int picture_mhz, picture_bw;

    queue rq, iq, cq, pq;
    hunt_phase phase;
    int logged_source, logged_veto;
    uint64_t next_bearing_log;
    atomic_int min_coh;
    atomic_int fallback;
    atomic_int stop;
    atomic_int src;                         /* FH_SRC_ST_OK, NOFILE, DENIED or FULL: the tail's view */
    atomic_uint_fast64_t src_grew_us;       /* when the radio log last gave bytes */
    atomic_uint_fast64_t held_us;           /* since when the lease has held the radio without a break; 0 not held */
    atomic_int stopped;
    atomic_int hub;                         /* HUB_* */
    atomic_uint_fast64_t hub_last_us, file_off;
    atomic_uint s2w_skipped, file_id;
    atomic_uint cpu[4];
    atomic_int paused;                      /* a Phase log has the radio: no radio log, no engine */
    atomic_int meter_mhz;                  /* our hold owns the radio: read the hold's level FIFO */
    atomic_uint imu_n;                      /* hub samples taken, for the Phase log's rate */

    pthread_mutex_t mu;                     /* guards in, q_now */
    fh_hud_in in;
    float q_now[4];
} app_t;

static readmsg g_rq_buf[RQ_N];
static imumsg g_iq_buf[IQ_N];
static cmdmsg g_cq_buf[CQ_N];
static fh_meter_rec g_pq_buf[128];

static int push_meter(app_t *a, const fh_meter_rec *recs, int n, uint16_t *cur_mhz, uint64_t now) {
    static readmsg m;
    int samples = 0;
    m.n = 0; m.chan = 0; m.mhz = *cur_mhz; m.mhz_tick = 0;
    m.file_id = 0; m.off = 0; m.t0 = 0; m.t1 = 0;
    for (int i = 0; i < n; i++) {
        const fh_meter_rec *r = &recs[i];
        if (a->picture_mhz && (r->mhz != a->picture_mhz || r->bw != a->picture_bw || r->flags != FH_METER_FLAG_CP ||
                               r->t_mono_us > now || now - r->t_mono_us > TG_LIMIT_FOXHUNT_PICTURE_SAMPLE_MS * 1000ull)) continue;
        if (r->t_mono_us + 2000000ull < now) continue;
        const uint16_t tick = (uint16_t)((r->t_mono_us / 1000u) & 0xffffu);
        if (r->mhz && r->mhz != *cur_mhz) {
            if (m.n) { q_push(&a->rq, &m); m.n = 0; m.chan = 0; m.t0 = 0; }
            *cur_mhz = r->mhz;
            m.chan = 1; m.mhz = r->mhz; m.mhz_tick = tick;
        }
        if (!m.n) { m.t0 = r->t_mono_us; if (!m.chan) { m.mhz = *cur_mhz; m.mhz_tick = tick; } }
        if (m.n >= FH_REC_LVL_MAX) {
            q_push(&a->rq, &m);
            m.n = 0; m.chan = 0; m.t0 = r->t_mono_us; m.mhz = *cur_mhz; m.mhz_tick = tick;
        }
        if (r->flags & (FH_SAMPLE_PHASE | FH_SAMPLE_RESET)) q_push(&a->pq, r);
        m.v[m.n++] = fh_meter_level(r);
        m.t1 = r->t_mono_us;
        samples++;
    }
    if (m.n) q_push(&a->rq, &m);
    return samples;
}

static void *tail_main(void *arg) {
    app_t *a = arg;
    fh_tail *t = NULL;
    static fh_s2w p;
    static uint8_t buf[READ_MAX];
    static readmsg m;
    static fh_meter_rec recs[256];
    fh_meter meter;
    char levels[TGC_PATH_MAX + 32];
    if (a->picture_mhz) tgc_path(levels, sizeof levels, TG_PATH_ANALOG_PEER "/" TG_FILE_ANALOG_PICTURE_LEVELS);
    else snprintf(levels, sizeof levels, "%s/%s", a->analog_dir, TG_FILE_ANALOG_LEVELS);
    fh_meter_init(&meter, levels);
    fh_s2w_init(&p);
    int last = -100, meter_on = 0, meter_logged = 0;
    uint32_t fid = 0;
    uint16_t cur_mhz = 0;
    if (!a->picture_mhz && !atomic_load(&a->paused)) t = fh_tail_open(a->blackbox);
    while (!atomic_load(&a->stop)) {
        if (atomic_load(&a->paused)) {
            if (t) { fh_tail_close(t); t = NULL; }
            if (meter_on || fh_meter_is_open(&meter)) {
                fh_meter_close(&meter);
                meter_on = meter_logged = 0;
                cur_mhz = 0;
            }
            while (atomic_load(&a->paused) && !atomic_load(&a->stop)) sleep_us(50000);
            if (atomic_load(&a->stop)) break;
            t = fh_tail_open(a->blackbox);
            fh_s2w_init(&p);
            last = -100; fid = 0; cur_mhz = 0;
            continue;
        }
        const uint64_t next = mono_us() + POLL_MS * 1000;
        const int want_meter = atomic_load(&a->meter_mhz);
        if (!want_meter) {
            if (meter_on || fh_meter_is_open(&meter)) {
                fh_meter_close(&meter);
                if (meter_on) say('I', "radio levels back to DJI's log");
                meter_on = meter_logged = 0;
                cur_mhz = 0;
            }
            if (!t) { t = fh_tail_open(a->blackbox); fh_s2w_init(&p); last = -100; fid = 0; }
        } else {
            if (!fh_meter_is_open(&meter)) fh_meter_open(&meter);
            int n = 0;
            if (fh_meter_is_open(&meter)) n = fh_meter_read(&meter, recs, (int)(sizeof recs / sizeof recs[0]));
            const int got = n > 0 ? push_meter(a, recs, n, &cur_mhz, mono_us()) : 0;
            if (got > 0) {
                if (!meter_on) {
                    if (t) { fh_tail_close(t); t = NULL; }
                    fh_s2w_init(&p); last = -100;
                    meter_on = 1;
                    if (!meter_logged) {
                        const fh_rec_src s = { FH_SRC_METER, 0, 0, "fox hunt receiver" };
                        fh_log_put(a->log, FH_REC_SRC, &s, sizeof s);
                        say('I', "radio levels from %s", a->picture_mhz ? "Analog picture" : "Fox Hunt's receiver");
                        meter_logged = 1;
                    }
                }
                const uint64_t now = mono_us();
                atomic_store(&a->src, FH_SRC_ST_OK);
                atomic_store(&a->src_grew_us, now);
                atomic_store(&a->file_id, 0);
                atomic_store(&a->file_off, 0);
                atomic_store(&a->s2w_skipped, (unsigned)meter.skipped);
            }
            if (meter_on || a->picture_mhz) {
                atomic_store(&a->cpu[CPU_TAIL], thread_cpu_ms());
                const uint64_t now = mono_us();
                if (next > now) sleep_us(next - now);
                continue;
            }
            if (!t) { t = fh_tail_open(a->blackbox); fh_s2w_init(&p); last = -100; fid = 0; }
        }
        if (t) for (int k = 0; k < 16; k++) {
            int sw = 0;
            m.t0 = mono_us();
            const int r = fh_tail_poll(t, buf, sizeof buf, &sw);
            const int err = errno;
            m.t1 = mono_us();
            if (r < 0) {
                const int st = r == FH_TAIL_DENIED ? FH_SRC_ST_DENIED : FH_SRC_ST_NOFILE;
                atomic_store(&a->src, st);
                if (r != last) {
                    fh_rec_src s = { (uint8_t)(r == FH_TAIL_DENIED ? FH_SRC_DENIED : r == FH_TAIL_IO ? FH_SRC_IO : FH_SRC_NOFILE),
                                     r == FH_TAIL_NOFILE ? 0 : err, 0, "" };
                    fh_log_put(a->log, FH_REC_SRC, &s, sizeof s);
                    put_txt(a->log, "No radio log (%s)", r == FH_TAIL_NOFILE ? "no file" : strerror(err));
                    say('W', "No radio log (%s) under %s", r == FH_TAIL_NOFILE ? "no file" : strerror(err), a->blackbox);
                }
                last = r;
                break;
            }
            if (last != 0 || sw) {
                fh_rec_src s = { (uint8_t)(last == 0 ? FH_SRC_SWITCH : FH_SRC_OPEN), 0, fh_tail_file_id(t), "" };
                snprintf(s.name, sizeof s.name, "%s", fh_tail_name(t) ? fh_tail_name(t) : "");
                fh_log_put(a->log, FH_REC_SRC, &s, sizeof s);
                say('I', "reading %s", s.name);
            }
            last = 0;
            const int full = fh_tail_full(t);
            if (full && atomic_load(&a->src) != FH_SRC_ST_FULL) {
                fh_rec_src s = { FH_SRC_FULL, 0, fh_tail_file_id(t), "" };
                snprintf(s.name, sizeof s.name, "%s", fh_tail_name(t) ? fh_tail_name(t) : "");
                fh_log_put(a->log, FH_REC_SRC, &s, sizeof s);
                put_txt(a->log, "Radio log full: %s ended at %llu bytes", s.name, (unsigned long long)fh_tail_offset(t));
                say('W', "Radio log full: %s ended at %llu bytes and DJI writes no file after it until the goggles restart", s.name,
                    (unsigned long long)fh_tail_offset(t));
            }
            atomic_store(&a->src, full ? FH_SRC_ST_FULL : FH_SRC_ST_OK);
            if (r > 0 || sw) atomic_store(&a->src_grew_us, m.t1);
            if (sw) {
                m.n = fh_s2w_end(&p, m.v, FH_REC_LVL_MAX);
                m.chan = 0; m.file_id = fid; m.off = 0;
                if (m.n) q_push(&a->rq, &m);
            }
            fid = fh_tail_file_id(t);
            if (r > 0) fh_log_raw(a->log, buf, r);
            int ch = 0;
            m.n = fh_s2w_feed(&p, buf, r, m.v, FH_REC_LVL_MAX, &ch);
            m.chan = ch; m.mhz = p.mhz; m.mhz_tick = p.mhz_tick;
            m.file_id = fid;
            m.off = fh_tail_offset(t) - (uint64_t)r;
            q_push(&a->rq, &m);
            atomic_store(&a->s2w_skipped, (unsigned)p.skipped);
            atomic_store(&a->file_id, fid);
            atomic_store(&a->file_off, fh_tail_offset(t));
            if (r < (int)sizeof buf) break;
        }
        atomic_store(&a->cpu[CPU_TAIL], thread_cpu_ms());
        const uint64_t now = mono_us();
        if (next > now) sleep_us(next - now);
    }
    fh_tail_close(t);
    fh_meter_close(&meter);
    return NULL;
}

static void hub_wait(app_t *a, int ms) {
    for (int i = 0; i < ms / 100 && !atomic_load(&a->stop); i++) sleep_us(100000);
}

static void *hub_main(void *arg) {
    app_t *a = arg;
    int said = 0;
    while (!atomic_load(&a->stop)) {
        int st;
        tg_hub_welcome w;
        const int fd = tg_hub_open("foxhunt", &w, &st);
        if (fd >= 0 && (st = tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU)) != TG_HUB_OK) { tg_hub_close(fd); goto retry; }
        if (fd < 0) goto retry;
        said = 0;
        atomic_store(&a->hub, HUB_OK);
        put_txt(a->log, "head tracker connected");
        say('I', "head tracker connected");
        tg_hub_msg msg;
        int r;
        while (!atomic_load(&a->stop) && (r = tg_hub_recv(fd, &msg, 100)) >= 0) {
            atomic_store(&a->cpu[CPU_HUB], thread_cpu_ms());
            if (!r) continue;
            if (msg.hdr.type == TG_HUB_SAMPLE && msg.hdr.topic == TG_HUB_TOPIC_IMU) {
                const tg_hub_imu *s = &msg.u.imu;
                const imumsg m = { msg.hdr.seq, s->mcu_t_us, s->t_us, mono_us(), { s->w, s->x, s->y, s->z } };
                q_push(&a->iq, &m);
                atomic_fetch_add(&a->imu_n, 1);
                pthread_mutex_lock(&a->mu);
                memcpy(a->q_now, m.q, sizeof a->q_now);
                pthread_mutex_unlock(&a->mu);
                atomic_store(&a->hub_last_us, m.recv_us);
                atomic_store(&a->hub, HUB_OK);
            } else if (msg.hdr.type == TG_HUB_EVENT) {
                const int h = msg.hdr.status == TG_HUB_E_FAILED ? HUB_FAILED : msg.hdr.status == TG_HUB_E_UNAVAILABLE ? HUB_UNAVAILABLE : HUB_OK;
                atomic_store(&a->hub, h);
                put_txt(a->log, "head tracker: %s", tg_hub_strerror(msg.hdr.status));
            }
        }
        tg_hub_close(fd);
        if (atomic_load(&a->stop)) break;
        put_txt(a->log, "head tracker lost, retrying");
        say('W', "head tracker lost, retrying");
retry:
        atomic_store(&a->hub, HUB_NONE);
        if (!said) { say('W', "no head tracker: %s", tg_hub_strerror(st)); said = 1; }
        hub_wait(a, 1000);
    }
    return NULL;
}

static uint32_t free_mb_of(const char *dir) {
    struct statvfs v;
    if (!dir[0] || statvfs(dir, &v) < 0) return 0;
    const uint64_t mb = (uint64_t)v.f_bavail * v.f_frsize >> 20;
    return mb > UINT32_MAX ? UINT32_MAX : (uint32_t)mb;
}

static void engine_drain(app_t *a) {
    static readmsg r;
    imumsg im;
    cmdmsg c;
    fh_engine_held(a->ing.e, atomic_load(&a->meter_mhz));
    if (atomic_load(&a->paused)) {         /* nothing reaches the engine or the session while a Phase log runs */
        while (q_pop(&a->rq, &r)) {}
        while (q_pop(&a->iq, &im)) {}
    }
    for (;;) {
        uint64_t tr, ti;
        const int hr = q_peek_t(&a->rq, offsetof(readmsg, t1), &tr), hi = q_peek_t(&a->iq, offsetof(imumsg, recv_us), &ti);
        if (!hr && !hi) break;
        if (hr && (!hi || tr <= ti)) { q_pop(&a->rq, &r); ing_read(&a->ing, &r); }
        else {
            q_pop(&a->iq, &im);
            ing_imu(&a->ing, &im);
            phase_history *history = &a->phase.history;
            cov4_imu *pose = &history->samples[history->n++ % PH_HISTORY];
            pose->hub_t_us = im.hub_t_us;
            memcpy(pose->q, im.q, sizeof pose->q);
        }
    }
    while (q_pop(&a->cq, &c)) {
        if (c.cmd == FH_CMD_REZERO) hunt_reset(&a->phase);
        ing_cmd(&a->ing, c.cmd, &c.cfg, mono_us());
    }
}

static void no_levels_yet(fh_hud_in *in) {
    if (in->level_db > -127) return;
    for (int i = 0; i < 4; i++) in->ant_db[i] = -127;
}

static void hunt_update(app_t *a, fh_hud_in *in, uint64_t now) {
    hunt_phase *h = &a->phase;
    const int mhz = atomic_load(&a->meter_mhz), min_coh = atomic_load(&a->min_coh);
    fh_meter_rec r;
    if (mhz && atomic_load(&a->fallback)) in->bearing_source = FH_CP_FALLBACK;
    if (!mhz || in->bearing_source == FH_CP_FALLBACK || mhz != in->mhz || !in->hub_ok || in->cal.active || in->cal.shown ||
        in->src_state != FH_SRC_ST_OK) {
        while (q_pop(&a->pq, &r)) {}
        hunt_reset(h);
        return;
    }
    if (min_coh != h->min_coh || h->mhz != mhz) {
        hunt_reset(h);
        h->min_coh = min_coh;
    }
    if (h->observed && now > h->observed + TG_PHASE_HUNT_GAP_MS * 1000u) hunt_reset(h);
    if (in->state == FH_ST_LOST || in->state == FH_ST_SEARCH) {
        while (q_pop(&a->pq, &r)) if (r.flags & FH_SAMPLE_RESET) hunt_reset(h);
        return;
    }
    if (now >= h->next) {
        uint64_t t;
        while (q_peek_t(&a->pq, offsetof(fh_meter_rec, t_mono_us), &t) && t + TG_PHASE_HUNT_PERIOD_MS * 1000 <= now) {
            q_pop(&a->pq, &r);
            if (r.mhz != mhz || t + FH_FRONT_GAP_US < now) continue;
            if (!h->last) r.flags |= FH_SAMPLE_RESET;
            hunt_push(h, &r);
            if (a->log) {
                fh_rec_ph s = { .sample_us = t, .mhz = mhz, .bw = r.bw, .gain = r.gain, .flags = r.flags, .min_coh = min_coh };
                memcpy(s.p, r.p, sizeof s.p);
                memcpy(s.packet, r.reserved, sizeof s.packet);
                fh_log_put_at(a->log, FH_REC_PH, now, &s, sizeof s);
            }
        }
        if (h->batch.n) hunt_fit(h, now, min_coh);
    }
    if (h->observed && now <= h->observed + FH_FRONT_GAP_US) hunt_fuse(in, &h->fit);
}

static void publish(app_t *a, uint32_t free_mb) {
    static fh_hud_in in;
    fh_engine_snapshot(a->ing.e, &in);
    no_levels_yet(&in);
    const int src = atomic_load(&a->src);
    const uint64_t now = mono_us(), held = atomic_load(&a->held_us), grew = atomic_load(&a->src_grew_us);
    /* a held radio listens, and DJI logs what it hears: a log that stands still then is dead, whatever its number */
    const int stopped = src == FH_SRC_ST_OK && held && now > held + LOG_STOPPED_US && now > grew + LOG_STOPPED_US;
    if (stopped && !atomic_exchange(&a->stopped, 1)) {
        const fh_rec_src s = { FH_SRC_STOPPED, 0, atomic_load(&a->file_id), "" };
        fh_log_put(a->log, FH_REC_SRC, &s, sizeof s);
        put_txt(a->log, "Radio log stopped: nothing for %d s with the radio held", (int)((now - grew) / 1000000));
        say('W', "Radio log stopped: nothing for %d s with the radio held", (int)((now - grew) / 1000000));
    } else if (!stopped) atomic_store(&a->stopped, 0);
    if (src != FH_SRC_ST_OK) in.src_state = (uint8_t)src;
    else if (stopped) in.src_state = FH_SRC_ST_STOPPED;
    in.hub_ok = atomic_load(&a->hub) == HUB_OK && mono_us() < atomic_load(&a->hub_last_us) + FH_FRONT_NOIMU_US;
    hunt_update(a, &in, now);
    if (a->log && in.level_veto && !a->logged_veto)
        put_txt(a->log, "hunt level veto level=%.2f conf=%.1f phase=%.2f",
                atan2(in.fix_u[1], in.fix_u[0]) * 180 / M_PI, in.conf, a->phase.fit.best.yaw);
    a->logged_veto = in.level_veto;
    if (a->log && (in.bearing_source != a->logged_source || (in.bearing_source == FH_PHASE_FIX && now >= a->next_bearing_log))) {
        const phase_bearing *f = &a->phase.fit;
        if (in.bearing_source != FH_CP_FALLBACK) put_txt(a->log, "hunt source=%s best=%.2f,%.3f next=%.2f,%.3f split=%.2f spread=%.2f sweep=%.2f width=%.2f ready=%d settling=%d",
                fh_bearing_source(in.bearing_source), f->best.yaw, f->best.r, f->next.yaw, f->next.r, f->split, f->spread, f->sweep, f->width, f->ready, f->settling);
        a->logged_source = in.bearing_source;
        a->next_bearing_log = now + 1000000;
    }
    uint64_t bytes = 0;
    uint32_t drops[FH_REC_DROP_N];
    int level = 0;
    if (a->log) fh_log_stats(a->log, &bytes, drops, &level);
    in.log_mb = (uint32_t)(bytes >> 20); in.free_mb = free_mb; in.log_level = (uint8_t)(a->log ? level : FH_LOG_OFF);
    pthread_mutex_lock(&a->mu);
    a->in = in;
    pthread_mutex_unlock(&a->mu);
}

static void *engine_main(void *arg) {
    app_t *a = arg;
    uint64_t next = mono_us(), t_svc = 0, t_stat = next + 10000000, t_sync = next + 10000000;
    uint32_t free_mb = free_mb_of(a->sess_dir);
    ing_sync(&a->ing, atomic_load(&a->file_off), mono_us());
    for (;;) {
        const int stopping = atomic_load(&a->stop);
        engine_drain(a);
        const uint64_t now = mono_us();
        if (now >= t_svc) {
            free_mb = free_mb_of(a->sess_dir);
            const fh_rec_svc s = { (uint8_t)atomic_load(&a->hub), 0xff, free_mb };
            fh_log_put(a->log, FH_REC_SVC, &s, sizeof s);
            t_svc = now + 5000000;
        }
        if (now >= t_stat) {
            fh_rec_stat s;
            memset(&s, 0, sizeof s);
            pthread_mutex_lock(&a->rq.mu); s.q_lvl = (uint16_t)a->rq.hw; a->rq.hw = 0; pthread_mutex_unlock(&a->rq.mu);
            pthread_mutex_lock(&a->iq.mu); s.q_imu = (uint16_t)a->iq.hw; a->iq.hw = 0; pthread_mutex_unlock(&a->iq.mu);
            uint64_t bytes;
            uint32_t drops[FH_REC_DROP_N] = { 0 };
            int level;
            if (a->log) fh_log_stats(a->log, &bytes, drops, &level);
            memcpy(s.drop, drops, sizeof drops);
            atomic_store(&a->cpu[CPU_ENGINE], thread_cpu_ms());
            for (int i = 0; i < 4; i++) s.cpu_ms[i] = atomic_load(&a->cpu[i]);
            s.cpu_ms[4] = (uint32_t)(now_ns(CLOCK_PROCESS_CPUTIME_ID) / 1000000);
            const double us = a->ing.est_n ? a->ing.est_ns / 1000.0 / a->ing.est_n : 0;
            s.est_us_d10 = (uint16_t)fmin(65535, us * 10);
            a->ing.est_ns = a->ing.est_n = 0;
            s.s2w_skipped = atomic_load(&a->s2w_skipped);
            fh_log_put(a->log, FH_REC_STAT, &s, sizeof s);
            t_stat = now + 10000000;
        }
        if (now >= t_sync) { ing_sync(&a->ing, atomic_load(&a->file_off), mono_us()); t_sync = now + 10000000; }
        publish(a, free_mb);
        if (stopping) break;
        next += 10000;
        const uint64_t n2 = mono_us();
        if (next > n2) sleep_us(next - n2); else next = n2;
    }
    ing_flush_imu(&a->ing);
    ing_sync(&a->ing, atomic_load(&a->file_off), mono_us());
    return NULL;
}

static void send_cmd(app_t *a, int cmd, const fh_cfg *c) {
    cmdmsg m = { cmd, c ? *c : a->cfg };
    if (!q_push(&a->cq, &m)) say('W', "command %d dropped", cmd);
}

static const char *state_word(const fh_hud_in *in) { return fh_state_word(in); }

#define DOT "  \xc2\xb7  "

/* Home's row while the radio is not hunting yet (design 4): PICK grey, TAKE amber with seconds, a note in its tone */
static int flow_home(const fh_flow *f, int last_mhz, int width, char *value, char *detail, size_t n, const char **shortv) {
    const fh_pick *p = &f->pick;
    if (f->screen == FH_FLOW_TAKE) {
        snprintf(value, n, "Radio");
        snprintf(detail, n, "%d s", p->take_s);
        *shortv = "Radio";
        return TG_TONE_AMBER;
    }
    snprintf(value, n, "%s", f->screen == FH_FLOW_NOTE ? p->note : "Pick");
    if (f->screen != FH_FLOW_NOTE && p->note[0]) snprintf(detail, n, "%s", p->note);
    else if (last_mhz) snprintf(detail, n, "%d" DOT "%d", last_mhz, width);
    else snprintf(detail, n, "No channel");
    *shortv = "Pick";
    return p->tone == FH_TONE_RED ? TG_TONE_RED : p->tone == FH_TONE_AMBER ? TG_TONE_AMBER : TG_TONE_GREY;
}

static void status_write(app_t *a, const fh_flow *f, const fh_hud_in *in, char *last, size_t lastn) {
    if (!a->status_path[0]) return;
    char text[640];
    int n = tg_status_self(text, sizeof text);
    int tone = in->state == FH_ST_CAL ? TG_TONE_BLUE
             : in->src_state != FH_SRC_ST_OK ? TG_TONE_AMBER
             : in->state == FH_ST_FIX || in->state == FH_ST_NEAR ? TG_TONE_GREEN : TG_TONE_AMBER;
    static const char *const tones[] = { "grey", "green", "amber", "red", "blue" };
    char value[96], detail[96];
    const char *shortv = "Hunt";
    snprintf(value, sizeof value, "%s", state_word(in));
    snprintf(detail, sizeof detail, "%s", a->log ? "Searching, recording" : "Searching");
    if (f && f->screen != FH_FLOW_HUNT) tone = flow_home(f, a->cfg.freq_mhz, a->cfg.width, value, detail, sizeof detail, &shortv);
    else if (f || a->picture_mhz) {
        snprintf(value, sizeof value, "%d" DOT "%d", f ? f->hunt_mhz : a->picture_mhz, f ? f->hunt_bw : a->picture_bw);
        if (in->src_state == FH_SRC_ST_OK && in->level_db > -127) snprintf(detail, sizeof detail, "%d dBm", (int)lrintf(in->level_db));
        else snprintf(detail, sizeof detail, "%s", state_word(in));
        if (tone != TG_TONE_BLUE) tone = in->src_state == FH_SRC_ST_OK ? TG_TONE_GREEN : TG_TONE_AMBER;
    }
    snprintf(text + n, sizeof text - (size_t)n, "tone=%s\nvalue=%s\ndetail=%s\nshort=%s\n", tones[tone], value, detail, shortv);
    if (!strcmp(text, last)) return;
    snprintf(last, lastn, "%s", text);
    tg_status_store(a->status_path, text);
}

static int g_plog_on;

static int mode_of(const fh_hud *h, const fh_hud_in *in, uint64_t cal_pending) {
    if (g_plog_on) return MODE_PLOG;
    if (cal_pending || in->cal.active || in->cal.shown || in->state == FH_ST_CAL) return MODE_CAL;
    return h->panel.open ? MODE_PANEL : MODE_HUNT;
}

static void env_path(char *out, size_t n, const char *env, const char *dflt_abs, const char *sub) {
    const char *e = getenv(env);
    if (e && *e) snprintf(out, n, "%s", e);
    else if (sub) { char d[TGC_PATH_MAX]; tgc_join(out, n, tgc_path(d, sizeof d, dflt_abs), sub); }
    else tgc_path(out, n, dflt_abs);
}

static fh_log *open_log(const fh_cfg *c, const char *data_dir, int raw) {
    char sd[TGC_PATH_MAX], dir[TGC_PATH_MAX];
    tgc_path(sd, sizeof sd, TG_PATH_SD_ROOT);
    fh_log_opt o = { dir, raw, 0, 0, c->log_cap_gb * 1024, 0 };
    if (tgc_is_dir(sd)) tgc_join(dir, sizeof dir, sd, TG_FILE_FOXHUNT_SESSIONS);
    else {
        tgc_join(dir, sizeof dir, data_dir, "sessions");
        o.cap_total_mb = o.cap_session_mb = TG_LIMIT_FOXHUNT_NOCARD_MAX_MB;
        o.cap_raw_mb = TG_LIMIT_FOXHUNT_NOCARD_MAX_MB / 4;
    }
    fh_log *l = fh_log_open(&o, TG_BUILD_VERSION, "01.00.1600");
    if (!l) say('W', "recording off: cannot create a session under %s", dir);
    else say('I', "recording to %s", fh_log_session_dir(l));
    return l;
}

static void setup_paths(app_t *a, cfg_watch *cw) {
    env_path(a->data_dir, sizeof a->data_dir, "TG_DATA_DIR", TG_PATH_DATA, "foxhunt");
    env_path(a->run_dir, sizeof a->run_dir, "TG_RUN_DIR", TG_PATH_RUN, "foxhunt");
    env_path(cw->path, sizeof cw->path, "TG_CONFIG_FILE", TG_PATH_CONFIG, "foxhunt.conf");
    tgc_path(a->blackbox, sizeof a->blackbox, TG_PATH_BLACKBOX_ROOT);
    tgc_path(a->analog_dir, sizeof a->analog_dir, TG_PATH_ANALOG_DIR);
    tgc_mkdirs(a->data_dir, 0755);
    tgc_mkdirs(a->run_dir, 0755);
    tgc_join(g_log_path, sizeof g_log_path, a->run_dir, "foxhunt.log");
    tgc_join(a->status_path, sizeof a->status_path, a->run_dir, "status");
}

static void cal_path_of(char *out, size_t n, const char *data_dir, int profile) {
    char name[32];
    snprintf(name, sizeof name, "cal-%d.txt", profile < 1 ? 1 : profile);
    tgc_join(out, n, data_dir, name);
}

static int g_overlay, g_hunt_only, g_ui_overlay;


/* ---- the Phase log's ways into the world (app/fh_plog.h) ------------------------------------------------------- */

typedef struct {
    app_t *a;
    fh_flow *f;
    char sd[TGC_PATH_MAX];
} plog_ctx;

static int pl_read(void *c, const char *path, char *buf, int n) {
    (void)c;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t k = read(fd, buf, (size_t)n);
    close(fd);
    return (int)k;
}

static int pl_permissive(void *c) {
    (void)c;
    char p[TGC_PATH_MAX], b[8] = "";
    tgc_path(p, sizeof p, "/sys/fs/selinux/enforce");
    if (tgc_read(p, b, sizeof b) <= 0) return -1;
    return b[0] == '0' ? 1 : b[0] == '1' ? 0 : -1;
}

static long pl_free_mb(void *c) {
    const plog_ctx *x = c;
    struct statvfs v;
    if (!tgc_is_dir(x->sd) || statvfs(x->sd, &v) < 0) return 0;
    return (long)((uint64_t)v.f_bavail * v.f_frsize >> 20);
}

static int pl_start(void *c, const char *dir, const phase_options *opts) {
    plog_ctx *x = c;
    char line[200], settings[128];
    const char *name = strrchr(dir, '/');
    if (!name || phase_encode(opts, settings, sizeof settings) || !fh_flow_ours(x->f)) return -1;
    snprintf(line, sizeof line, "phase %s %s", name + 1, settings);
    return fh_hold_append(&x->f->hold, line);
}

static int pl_stop(void *c, const char *dir) {
    plog_ctx *x = c;
    char line[96];
    const char *name = strrchr(dir, '/');
    if (!name) return -1;
    snprintf(line, sizeof line, "stop %s", name + 1);
    return fh_hold_append(&x->f->hold, line);
}

static int pl_persist(void *c, const phase_options *opts) {
    (void)c;
    char values[PH_COUNT][16], bad[64];
    const char *keys[PH_COUNT], *vals[PH_COUNT];
    int reload = 0;
    for (int i = 0; i < PH_COUNT; i++) {
        keys[i] = phase_fields[i].key;
        snprintf(values[i], sizeof values[i], "%d", opts->v[i]);
        vals[i] = values[i];
    }
    return tgc_cfg_set("foxhunt", PH_COUNT, keys, vals, &reload, bad, sizeof bad);
}

static void pl_config(fh_plog *p, const char *path) {
    char text[4096];
    phase_defaults(&p->options);
    if (tgc_read(path, text, sizeof text) <= 0) return;
    for (char *save = NULL, *line = strtok_r(text, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = 0;
        char *end;
        long v = strtol(eq, &end, 10);
        if (eq == end || *end) continue;
        for (int i = 0; i < PH_COUNT; i++) if (!strcmp(line, phase_fields[i].key)) phase_set(&p->options, i, v);
    }
    p->max_s = p->options.v[PH_SECONDS];
}

static int pl_mkdir(void *c, const char *path) {
    (void)c;
    char parent[TGC_PATH_MAX];
    snprintf(parent, sizeof parent, "%s", path);
    char *sl = strrchr(parent, '/');
    if (sl) { *sl = 0; tgc_mkdirs(parent, 0755); }
    return mkdir(path, 0755) == 0 ? 0 : -1;
}

static int pl_append(void *c, const char *path, const char *line) {
    (void)c;
    const int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const ssize_t n = (ssize_t)strlen(line), w = write(fd, line, (size_t)n);
    close(fd);
    return w == n ? 0 : -1;
}

static int pl_write(void *c, const char *path, const char *text) {
    (void)c;
    char tmp[TGC_PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const ssize_t n = (ssize_t)strlen(text), w = write(fd, text, (size_t)n);
    close(fd);
    if (w != n || rename(tmp, path) < 0) { unlink(tmp); return -1; }
    return 0;
}

static void pl_pause(void *c, int on) { atomic_store(&((plog_ctx *)c)->a->paused, on); }

static void pl_say(void *c, const char *line) {
    say('I', "%s", line);
    put_txt(((plog_ctx *)c)->a->log, "%s", line);
}

static void plog_setup(plog_ctx *x, fh_plog *p, app_t *a, fh_flow *f) {
    x->a = a;
    x->f = f;
    tgc_path(x->sd, sizeof x->sd, TG_PATH_SD_ROOT);
    const fh_plog_io io = { x, pl_read, pl_permissive, pl_free_mb, pl_start, pl_stop, pl_persist, pl_mkdir, pl_append, pl_write, pl_pause, pl_say };
    char base[TGC_PATH_MAX];
    tgc_join(base, sizeof base, x->sd, TG_FILE_FOXHUNT_PHASE);
    fh_plog_init(p, &io, base, a->run_dir, TG_LIMIT_FOXHUNT_PHASE_MAX_S);
}

/* What the screen shows: the log's numbers, or outside a run the radio log's levels in dBm; the head as it is */
static fh_ant_spot g_spots[2][FH_SPOTS];     /* antennas.txt (the radio log's chains), antennas-phase.txt (cov4's) */
static int g_nspots[2];

static void spots_load(const app_t *a) {
    static const char *const NAME[2] = { TG_FILE_FOXHUNT_ANTENNAS, TG_FILE_FOXHUNT_ANTENNAS_PHASE };
    char p[TGC_PATH_MAX];
    static char text[4096];
    for (int i = 0; i < 2; i++) {
        tgc_join(p, sizeof p, a->data_dir, NAME[i]);
        if (tgc_read(p, text, sizeof text) < 0) text[0] = 0;
        g_nspots[i] = fh_plog_spots(text, g_spots[i], FH_SPOTS);
    }
}

static void plog_view(const fh_plog *p, const fh_hud_in *in, const float q[4], float zero, int imu_hz, long free_mb, fh_plog_view *v) {
    fh_plog_view_of(p, v);
    if (v->src_dbm) {
        for (int i = 0; i < 4; i++) v->ant_db[i] = in->ant_db[i];
        if (in->level_db <= -127 || in->src_state != FH_SRC_ST_OK) v->no_levels = 1;
    }
    if (v->map.on) {
        v->nspots = fh_plog_spots("", v->spot, FH_SPOTS);
        for (int i = 0; i < v->nspots && i < FH_SPOT_N; i++) { v->spot[i].chain = v->map.place[i]; v->spot[i].known = v->map.conf[i] == FH_MV_SURE; }
    } else {
        const int f = v->src_dbm ? 0 : 1;
        v->nspots = g_nspots[f];
        memcpy(v->spot, g_spots[f], sizeof v->spot);
    }
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    double yaw = atan2(2 * (w * z + x * y), 1 - 2 * (y * y + z * z)) * 180 / M_PI - zero;
    yaw = fmod(yaw + 540, 360) - 180;
    const double sp = 2 * (w * y - z * x);
    v->yaw = (float)yaw;
    v->pitch = (float)(asin(sp < -1 ? -1 : sp > 1 ? 1 : sp) * 180 / M_PI);
    v->roll = (float)(atan2(2 * (w * x + y * z), 1 - 2 * (x * x + y * y)) * 180 / M_PI);
    v->imu_hz = imu_hz;
    if (v->state == FH_PLOG_REC) {
        if (!p->live.aligned) v->imu_hz = 0;
        else {
            v->yaw = remainderf(p->live.att[0] - zero, 360);
            v->pitch = p->live.att[1];
            v->roll = p->live.att[2];
        }
    }
    v->free_gb = free_mb / 1024.0f;
    if (v->axes.mark) {
        const float wy = (v->axes.mark_yaw + zero) * (float)M_PI / 180, u[3] = { cosf(wy), sinf(wy), 0 };
        fh_hud_rel(q, u, &v->mark_az, &v->mark_el);
    }
}

static void plog_auto(fh_plog *p, app_t *a, const fh_flow *fl, fh_hud *hud, int hunting, int quiet, uint64_t now_ms,
                      float *zero) {
    static int was;
    const int busy = fh_plog_busy(p);
    if (was && !busy) fh_log_flush(a->log);
    was = busy;
    if (p->au.state == FH_AUTO_REC) {
        if (busy) return;
        fh_auto_ended(&p->au, p->state == FH_PLOG_SAVED);
        if (p->state == FH_PLOG_SAVED && p->autorun) {
            g_plog_on = 0;
            hud->plog = NULL;
        }
        return;
    }
    const fh_auto_in in = { p->options.v[PH_AUTO], hunting, quiet && !busy, fl ? fl->hunt_mhz : 0,
                            fl ? fl->hunt_bw : 0 };
    if (!fh_auto_due(&p->au, &in, now_ms)) return;
    const int why = fh_plog_auto(p, now_ms, hunting, in.mhz, in.bw);
    fh_auto_began(&p->au, !why);
    if (why) {
        fh_log_flush(a->log);
        return;
    }
    spots_load(a);
    g_plog_on = was = 1;
    *zero = hud->zero_yaw_deg;
}

static int hal_loaded, graphics_first;
static int view_fd = -1;
static uint64_t view_until;

static tg_ui *ui_full(tg_ui *ui, fh_hud *hud) {
    if (!g_ui_overlay || g_overlay || graphics_first || (fh_planes() & FH_PROJECTED)) return ui;
    const uint64_t t0 = mono_us();
    tg_ui_close(ui);
    hal_loaded = 1;
    tg_ui *n = tg_ui_open("foxhunt");
    if (n) g_ui_overlay = 0;
    else n = tg_ui_open_overlay("foxhunt");
    const unsigned ms = (unsigned)((mono_us() - t0) / 1000);
    if (!n) say('E', "the screen is gone after the overlay");
    else if (g_ui_overlay) say('W', "full screen refused after %u ms: the overlay stays", ms);
    else say('I', "full screen in %u ms", ms);
    if (n) fh_hud_rebind(hud, n);
    return n;
}

static void view_stop(fh_hud *hud) {
    if (fh_gfx_close()) say('E', "Real View: GFX1 release failed");
    if (view_fd >= 0) close(view_fd);
    view_fd = -1;
    hud->panel.view = FH_VIEW_OFF;
    fh_hud_invalidate(hud);
}

static void view_fallback(tg_ui **ui, fh_hud *hud) {
    view_stop(hud);
    if (*ui) *ui = ui_full(*ui, hud);
    hud->panel.view = FH_VIEW_FAILED;
    view_until = mono_us() + TG_VIEW_NOTICE_MS * 1000ull;
    say('W', "Real View unavailable");
}

static void view_request(tg_ui **ui, fh_hud *hud, int held) {
    if (!held || !(fh_planes() & FH_GFX_FREE)) goto fail;
    if (!g_ui_overlay) {
        tg_ui_close(*ui);
        *ui = tg_ui_open_overlay("foxhunt");
        g_ui_overlay = 1;
        if (!*ui) {
            *ui = tg_ui_open("foxhunt");
            g_ui_overlay = 0;
            if (*ui) fh_hud_rebind(hud, *ui);
            goto fail;
        }
        fh_hud_rebind(hud, *ui);
    } else {
        memset(tg_ui_pixels(*ui), 0, TG_UI_W * TG_UI_H * 4);
        if (tg_ui_present(*ui)) goto fail;
    }
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    tgc_path(addr.sun_path, sizeof addr.sun_path, TG_PATH_RUN "/" TG_VIEW_SOCKET);
    view_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (view_fd < 0 || connect(view_fd, (struct sockaddr *)&addr, sizeof addr)) goto fail;
    hud->panel.view = FH_VIEW_START;
    view_until = mono_us() + (TG_VIEW_START_MS + TG_VIEW_STALL_MS) * 1000ull;
    return;
fail:
    view_fallback(ui, hud);
}

static void view_tick(tg_ui **ui, fh_hud *hud, uint64_t now) {
    char reply;
    ssize_t n = recv(view_fd, &reply, 1, MSG_PEEK | MSG_DONTWAIT);
    if (!n || (n < 0 && errno != EAGAIN && errno != EINTR)) goto fail;
    if (hud->panel.view == FH_VIEW_ON) return;
    if (now >= view_until) goto fail;
    if (n < 0 || !(fh_planes() & FH_PROJECTED)) return;
    if (recv(view_fd, &reply, 1, MSG_DONTWAIT) != 1 || reply != '1') goto fail;
    graphics_first = !hal_loaded;
    if (fh_gfx_open(hal_loaded)) goto fail;
    hud->panel.view = FH_VIEW_ON;
    fh_hud_invalidate(hud);
    say('I', "Real View: GFX1 active");
    return;
fail:
    view_fallback(ui, hud);
}

static void flow_events(app_t *a, fh_flow *f, tg_ui **ui, fh_hud *hud, fh_cfg *hcfg, int ev) {
    if (ev & (FH_FLOW_EV_TOOK | FH_FLOW_EV_WIDTH)) {
        if (ev & FH_FLOW_EV_TOOK) a->cfg.freq_mhz = f->pick.last_mhz = f->want_mhz;
        a->cfg.width = hcfg->width = f->pick.width;
        hcfg->freq_mhz = a->cfg.freq_mhz;
        fh_hud_config(hud, hcfg);
        if (a->cfg.freq_mhz) cfg_store_take(a->cfg.freq_mhz, a->cfg.width);
    }
    if (ev & FH_FLOW_EV_HUNT) {
        put_txt(a->log, "radio held on %d MHz, %d MHz wide", f->hunt_mhz, f->hunt_bw);
        say('I', "radio held on %d MHz, %d MHz wide", f->hunt_mhz, f->hunt_bw);
        if (*ui) *ui = ui_full(*ui, hud);
        fh_hud_invalidate(hud);
    }
    if (ev & FH_FLOW_EV_LOST) {
        put_txt(a->log, "radio given back: %s", f->pick.note[0] ? f->pick.note : "cancelled");
        say(f->pick.tone == FH_TONE_RED ? 'W' : 'I', "radio given back: %s", f->pick.note[0] ? f->pick.note : "cancelled");
        g_plog_on = 0;
        hud->plog = NULL;
        hud->radio_mhz = hud->radio_bw = 0;
    }
}

/* the app's frame rate: the overlay is shown by core.display, which takes a new frame at most every 20 ms */
static int ui_fps(const app_t *a) {
    if (a->picture_mhz) return TG_LIMIT_FOXHUNT_PICTURE_FPS;
    return g_ui_overlay || a->cfg.fps < 60 ? 30 : 60;
}

/* A round of PICK, TAKE or the note (app/fh_flow.c); 0 when the hunt has the screen */
static int flow_round(app_t *a, fh_flow *f, tg_ui **ui, fh_hud *hud, fh_cfg *hcfg, const fh_hud_in *in, char *last_status,
                      uint32_t *drawn, uint64_t *next_frame, int *quit) {
    static uint8_t icon_buf[FH_ICON_BUF * FH_ICON_BUF];
    static uint64_t t_tick;
    const uint64_t now = mono_us();
    if (f->screen == FH_FLOW_HUNT && !*drawn && now < t_tick) return 0;    /* the hunt looks at the lease 4 times a second */
    t_tick = now + 250000;
    flow_events(a, f, ui, hud, hcfg, fh_flow_tick(f, now / 1000));
    if (view_fd >= 0 && f->screen != FH_FLOW_HUNT) view_stop(hud);
    if (!*ui || f->screen == FH_FLOW_QUIT) { *quit = 1; return 1; }
    if (f->screen == FH_FLOW_HUNT) {
        hud->radio_mhz = f->hunt_mhz;
        hud->radio_bw = f->hunt_bw;
        if (*drawn) { *drawn = 0; *next_frame = mono_us(); fh_hud_invalidate(hud); }
        return 0;
    }
    status_write(a, f, in, last_status, 640);
    const uint32_t k = fh_pick_hash(&f->pick);
    if (k != *drawn) {
        fh_canvas cv;
        fh_cv_init(&cv, tg_ui_pixels(*ui), TG_UI_W, TG_UI_H, NULL);
        fh_pick_draw(&f->pick, &cv, *ui, icon_buf);
        if (tg_ui_present(*ui) == 0) *drawn = k ? k : 1;
    }
    fh_report(*ui, f, hud, in, hcfg, ui_fps(a), NULL, NULL);
    const int key = tg_ui_key(*ui, 100);
    if (key != TG_UI_NONE) {
        const int before = f->screen;
        flow_events(a, f, ui, hud, hcfg, fh_flow_key(f, key, mono_us() / 1000));
        const fh_rec_key kr = { (uint8_t)key, (uint8_t)(16 + before), (uint8_t)(16 + f->screen) };
        fh_log_put(a->log, FH_REC_KEY, &kr, sizeof kr);
        if (f->screen == FH_FLOW_QUIT) *quit = 1;
    }
    return 1;
}

/* FH_PROF=1: every 2 s, the frame times (draw plus present: p50, p95, max), the interval between frames, the draw time
 * per element and where the present's time went, as TXT records and lines in foxhunt.log. */
#define PROF_MAX 256
typedef struct {
    int on, n;
    uint32_t frame_us[PROF_MAX], gap_us[PROF_MAX], shown_us[PROF_MAX];
    uint64_t last_us, shown_last;
    uint32_t shown, nshown, shown0;
    uint64_t t_win;
    tg_ui_present_stat sum, max;
    uint32_t presents;
} prof_t;

static int cmp_u32(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static void prof_frame(prof_t *p, tg_ui *ui, uint32_t frame_us, uint64_t now, const tg_ui_present_stat *ps) {
    if (!p->on) return;
    uint64_t t;
    const uint32_t shown = tg_ui_frames_shown(ui, &t);
    if (shown == p->shown + 1 && p->shown_last && p->nshown < PROF_MAX) p->shown_us[p->nshown++] = (uint32_t)(t - p->shown_last);
    if (shown != p->shown) { p->shown = shown; p->shown_last = t; }
    if (p->n < PROF_MAX) {
        p->frame_us[p->n] = frame_us;
        p->gap_us[p->n] = p->last_us ? (uint32_t)(now - p->last_us) : 0;
        p->n++;
    }
    p->last_us = now;
    if (!ps->px) return;
    p->presents++;
#define S(f) p->sum.f += ps->f; if (ps->f > p->max.f) p->max.f = ps->f
    S(conv_us); S(wait_us); S(copy_us); S(push_us); S(px);
#undef S
}

/* FH_PROF=2: a hunt with a fix that moves, for measuring the arrow and the minimap without a transmitter */
static void prof_demo(fh_hud_in *in, const float q[4], double t) {
    const double yaw = atan2(2 * (q[0] * q[3] + q[1] * q[2]), 1 - 2 * (q[2] * q[2] + q[3] * q[3]));
    const double az = yaw + 50 * M_PI / 180 * sin(0.4 * t), el = 10 * M_PI / 180 * sin(0.23 * t), alt = az + 2.6;
    in->state = FH_ST_FIX; in->has_cal = 1; in->src_state = FH_SRC_ST_OK; in->ambiguous = 1;
    in->fix_u[0] = (float)(cos(el) * cos(az)); in->fix_u[1] = (float)(cos(el) * sin(az)); in->fix_u[2] = (float)-sin(el);
    in->alt_u[0] = (float)cos(alt); in->alt_u[1] = (float)sin(alt); in->alt_u[2] = 0;
    in->sigma_deg = 12; in->conf = (float)(65 + 20 * sin(0.3 * t));
    for (int i = 0; i < 4; i++) in->ant_db[i] = (float)(-60 + 8 * sin(0.7 * t + i));
    in->level_db = (float)(-55 + 6 * sin(0.5 * t)); in->peak_db = -50;
    const double azd = fmod(az * 180 / M_PI + 720, 360);
    for (int b = 0; b < 72; b++) {
        double d = fabs(b * 5 - azd);
        if (d > 180) d = 360 - d;
        in->heat_az[b] = (float)exp(-d * d / 800);
        in->ring_db[b] = (float)(-70 + 14 * exp(-d * d / 1800));
        in->ring_seen[b] = 1;
    }
    in->ring_az_deg = (float)azd; in->ring_quality = 0.5f;
    in->dist_m = 120; in->dist_f = 2; in->trend = -1; in->mhz = 5695;
}

static void prof_flush(prof_t *p, fh_hud *hud, fh_log *log) {
    static const char *const EL[FH_PROF_N] = { "chan", "state", "notes", "stage", "msg", "dist", "level", "map", "bars",
                                               "lvltxt", "ladder", "expert", "panel", "cal", "plog", "text", "arrow", "mapdraw", "diff", "mapage" };
    if (!p->on || !p->n) return;
    uint32_t f[PROF_MAX], g[PROF_MAX];
    memcpy(f, p->frame_us, sizeof f[0] * p->n);
    memcpy(g, p->gap_us, sizeof g[0] * p->n);
    qsort(f, (size_t)p->n, sizeof f[0], cmp_u32);
    qsort(g, (size_t)p->n, sizeof g[0], cmp_u32);
    const int n = p->n, d = p->presents ? (int)p->presents : 1;
    char line[256];
    snprintf(line, sizeof line, "prof frames %d frame_us p50 %u p95 %u max %u gap_us p50 %u p95 %u max %u", n, f[n / 2],
             f[n * 95 / 100], f[n - 1], g[n / 2], g[n * 95 / 100], g[n - 1]);
    put_txt(log, "%s", line);
    say('I', "%s", line);
    if (p->nshown) {
        uint32_t s[PROF_MAX];
        const int m = (int)p->nshown;
        memcpy(s, p->shown_us, sizeof s[0] * (size_t)m);
        qsort(s, (size_t)m, sizeof s[0], cmp_u32);
        const uint64_t tw = p->last_us - p->t_win;
        snprintf(line, sizeof line, "prof shown %.1f fps gap_us min %u p50 %u p95 %u max %u", p->t_win && tw ? (p->shown - p->shown0) * 1e6 / (double)tw : 0,
                 s[0], s[m / 2], s[m * 95 / 100], s[m - 1]);
        put_txt(log, "%s", line);
        say('I', "%s", line);
        p->nshown = 0;
    }
    p->shown0 = p->shown;
    p->t_win = p->last_us;
    snprintf(line, sizeof line, "prof present %u conv %u/%u wait %u/%u copy %u/%u push %u/%u px %u/%u (mean/max)", p->presents,
             p->sum.conv_us / d, p->max.conv_us, p->sum.wait_us / d, p->max.wait_us, p->sum.copy_us / d, p->max.copy_us,
             p->sum.push_us / d, p->max.push_us, p->sum.px / d, p->max.px);
    put_txt(log, "%s", line);
    say('I', "%s", line);
    int k = 0;
    for (int i = 0; i <= FH_PROF_N; i++) {
        if (k > 180 || (i == FH_PROF_N && k)) {
            put_txt(log, "%s", line);
            say('I', "%s (count/mean/max us)", line);
            k = 0;
        }
        if (i == FH_PROF_N || !hud->prof.n[i]) continue;
        if (!k) k = snprintf(line, sizeof line, "prof draw");
        k += snprintf(line + k, sizeof line - (size_t)k, " %s %u/%u/%u", EL[i], hud->prof.n[i],
                      hud->prof.sum_us[i] / hud->prof.n[i], hud->prof.max_us[i]);
    }
    memset(&hud->prof, 0, sizeof hud->prof);
    p->n = 0;
    p->presents = 0;
    p->sum = p->max = (tg_ui_present_stat){ 0 };
}

static int foreground(int dir, uint64_t grant) {
    tg_rc_state s;
    return !tg_rc_read(dir, &s) && s.front == TG_RC_FOXHUNT && s.grant == grant &&
           !s.draining && !s.ticket && tg_rc_live(&s);
}

static int picture_current(int dir, uint64_t grant, uint64_t lease) {
    tg_rc_state s;
    return !tg_rc_read(dir, &s) && s.front == TG_RC_ANALOG && s.owner == TG_RC_ANALOG &&
           s.grant == grant && s.lease == lease && !s.recovering && !s.draining && !s.ticket && tg_rc_live(&s);
}

static int live_ui(int dir, uint64_t grant, uint64_t picture_lease, int mhz, int bw) {
    static app_t a;
    static cfg_watch cw;
    setup_paths(&a, &cw);
    a.picture_mhz = mhz;
    a.picture_bw = bw;
    cfg_load(&cw, &a.cfg, 1);
    say('I', "%s starting (%s)", TG_BUILD_VERSION, getenv("TG_LAUNCHED_BY") ? getenv("TG_LAUNCHED_BY") : "by hand");
    cal_path_of(a.cal_path, sizeof a.cal_path, a.data_dir, a.cfg.profile);
    a.log = a.cfg.log && !picture_lease ? open_log(&a.cfg, a.data_dir, a.cfg.log_raw) : NULL;
    if (a.log) snprintf(a.sess_dir, sizeof a.sess_dir, "%s", fh_log_session_dir(a.log));
    fh_engine *e = fh_engine_new();
    if (!e) { say('E', "no memory for the engine"); fh_log_close(a.log); return 1; }
    ing_init(&a.ing, e, a.log, &a.cfg, a.cal_path);
    q_init(&a.rq, g_rq_buf, sizeof(readmsg), RQ_N);
    q_init(&a.iq, g_iq_buf, sizeof(imumsg), IQ_N);
    q_init(&a.cq, g_cq_buf, sizeof(cmdmsg), CQ_N);
    q_init(&a.pq, g_pq_buf, sizeof(fh_meter_rec), 128);
    pthread_mutex_init(&a.mu, NULL);
    a.q_now[0] = 1;
    atomic_store(&a.src, FH_SRC_ST_NOFILE);
    atomic_store(&a.hub, HUB_NONE);
    atomic_store(&a.meter_mhz, mhz);
    fh_engine_snapshot(e, &a.in);
    no_levels_yet(&a.in);
    if (!a.log) a.in.log_level = FH_LOG_OFF;
    a.in.src_state = FH_SRC_ST_NOFILE;

    static fh_flow flow;
    fh_flow *fl = g_hunt_only || picture_lease ? NULL : &flow;
    char analog_dir[TGC_PATH_MAX];
    tgc_path(analog_dir, sizeof analog_dir, TG_PATH_ANALOG_DIR);
    static fh_plog plog;
    static plog_ctx px;
    plog_setup(&px, &plog, &a, &flow);
    pl_config(&plog, cw.path);
    fh_plog_map_paths(&plog, a.data_dir, a.sess_dir);
    int pl_saves = 0;
    if (fl) {
        fh_hold_start_service(grant);
        fh_flow_begin(fl, analog_dir, a.cfg.freq_mhz, a.cfg.width);
        fh_flow_headband(fl, a.cfg.headband);
    }
    hal_loaded = !g_overlay && !picture_lease && !(fh_planes() & FH_PROJECTED);
    tg_ui *ui = hal_loaded ? tg_ui_open("foxhunt") : NULL;
    if (!ui) { ui = tg_ui_open_overlay("foxhunt"); g_ui_overlay = 1; }
    if (!ui) {
        say('E', "cannot take the screen");
        if (fl) fh_flow_end(fl);
        fh_log_close(a.log);
        fh_engine_free(e);
        return 1;
    }
    static fh_hud hud;
    fh_cfg hcfg = a.cfg;
    int expert = a.cfg.expert;
    fh_hud_init(&hud, ui, &hcfg);
    hud.picture = picture_lease != 0;
    hud.radio_mhz = mhz;
    hud.radio_bw = bw;
    char peer[TGC_PATH_MAX];
    tgc_path(peer, sizeof peer, TG_PATH_CURRENT "/mods/analog");
    hud.panel.analog = access(peer, F_OK) == 0;
    fh_hud_async(&hud, 1);

    pthread_t th[3];
    int started[3] = { 0 };
    started[0] = pthread_create(&th[0], NULL, tail_main, &a) == 0;
    started[1] = pthread_create(&th[1], NULL, hub_main, &a) == 0;
    started[2] = pthread_create(&th[2], NULL, engine_main, &a) == 0;
    if (!started[2]) say('E', "cannot start the engine thread");

    const uint64_t t0 = mono_us();
    uint64_t next_frame = t0, t_cfg = t0, t_status = t0, t_hud = t0 + 2000000;
    uint64_t cal_pending = 0;
    int present_fail = 0, mode = MODE_HUNT, quit = 0, rc = 0;
    uint32_t dropped = 0, hud_frames = 0, draw_sum = 0, conv_sum = 0, px_sum = 0, boxes_max = 0, flow_drawn = 0;
    char last_status[640] = "";
    static fh_hud_in in;
    static prof_t prof;
    static fh_plog_view pv;
    float pl_zero = 0;
    int imu_hz = 0;
    unsigned imu_prev = 0;
    long pl_free = 0;
    uint64_t t_imu = t0, t_free = t0;
    prof.on = getenv("FH_PROF") ? atoi(getenv("FH_PROF")) : 0;
    uint64_t next_check = 0;
    while (!quit && started[2]) {
        uint64_t now = mono_us();
        if (now >= next_check) {
            if (picture_lease) {
                if (!picture_current(dir, grant, picture_lease)) break;
                uint64_t last = atomic_load(&a.src_grew_us);
                if (now > (last ? last : t0) + TG_LIMIT_FOXHUNT_PICTURE_TIMEOUT_MS * 1000ull) {
                    say('W', "Analog levels stopped; closing overlay");
                    break;
                }
            } else if (!foreground(dir, grant)) break;
            next_check = now + 100000;
        }
        float q[4];
        pthread_mutex_lock(&a.mu);
        in = a.in;
        memcpy(q, a.q_now, sizeof q);
        pthread_mutex_unlock(&a.mu);
        if (prof.on == 2 && !in.cal.active) prof_demo(&in, q, (now - t0) / 1e6);
        if (cal_pending && (in.cal.active || now > cal_pending + 1000000)) cal_pending = 0;
        if (fl) fl->hold.phase_hunt = plog.options.v[PH_HUNT];
        atomic_store(&a.min_coh, plog.options.v[PH_MIN_COH]);
        if (!atomic_exchange(&a.fallback, fl && fl->fallback) && fl && fl->fallback && a.log) {
            unsigned frames, overruns, restarts;
            if (sscanf(fl->raw, "%u %u %u", &frames, &overruns, &restarts) == 3)
                put_txt(a.log, "hunt source=CP fallback mhz=%d frames=%u overruns=%u restarts=%u", fl->hunt_mhz, frames, overruns, restarts);
            else put_txt(a.log, "hunt source=CP fallback mhz=%d counters unavailable", fl->hunt_mhz);
        }
        if (!picture_lease) atomic_store(&a.meter_mhz, fl && fh_flow_ours(fl) && !atomic_load(&a.paused) ? fl->hunt_mhz : 0);
        if (fl && fl->screen == FH_FLOW_HUNT && !fh_plog_busy(&plog)) { if (!atomic_load(&a.held_us)) atomic_store(&a.held_us, now); }
        else atomic_store(&a.held_us, 0);
        if (fl && fh_plog_busy(&plog) && fl->screen != FH_FLOW_HUNT) { fh_plog_abort(&plog, now / 1000); g_plog_on = 0; }
        fh_plog_settle(&plog, now / 1000);
        if (fl && flow_round(&a, fl, &ui, &hud, &hcfg, &in, last_status, &flow_drawn, &next_frame, &quit)) continue;
        const int hunting = fl && fl->screen == FH_FLOW_HUNT && fh_flow_ours(fl);
        if (hud.panel.view == FH_VIEW_FAILED && now >= view_until) hud.panel.view = FH_VIEW_OFF;
        if (view_fd >= 0) {
            view_tick(&ui, &hud, now);
            if (!ui) { rc = 1; break; }
            if (hud.panel.view == FH_VIEW_START) {
                fh_report(ui, fl, &hud, &in, &hcfg, ui_fps(&a), NULL, NULL);
                int key = tg_ui_key(ui, TG_VIEW_POLL_MS);
                if (key == TG_UI_BACK || key == TG_UI_EXIT) quit = 1;
                continue;
            }
        }
        plog_auto(&plog, &a, fl, &hud, hunting, mode_of(&hud, &in, cal_pending) == MODE_HUNT, now / 1000, &pl_zero);
        if (now >= t_imu + 1000000) {
            const unsigned n = atomic_load(&a.imu_n);
            imu_hz = (int)lround((n - imu_prev) * 1e6 / (double)(now - t_imu));
            imu_prev = n;
            t_imu = now;
        }
        if (g_plog_on) {
            if (now >= t_free) { pl_free = pl_free_mb(&px); t_free = now + 2000000; }
            fh_plog_tick(&plog, now / 1000, hunting);
            fh_plog_levels(&plog, now / 1000, in.ant_db, in.level_db > -127 && in.src_state == FH_SRC_ST_OK);
            const int fresh = atomic_load(&a.hub) == HUB_OK && now < atomic_load(&a.hub_last_us) + FH_FRONT_NOIMU_US;
            plog_view(&plog, &in, q, pl_zero, fresh ? imu_hz : 0, pl_free, &pv);
            plog.zero_yaw = pl_zero;
            fh_plog_attitude(&plog, now / 1000, pv.yaw, pv.pitch, pv.roll, pv.imu_hz, (float)a.cfg.noise_dbm);
            if (plog.map_saves != pl_saves) { pl_saves = plog.map_saves; spots_load(&a); }
            hud.plog = &pv;
        } else hud.plog = NULL;
        fh_plog_panel_text(&plog, hud.panel.plog, sizeof hud.panel.plog);
        mode = mode_of(&hud, &in, cal_pending);
        const uint64_t frame_us = 1000000 / (view_fd >= 0 ? TG_VIEW_FPS : ui_fps(&a));
        if (now >= next_frame) {
            fh_hud_out out;
            fh_hud_frame(&hud, &in, q, (now - t0) / 1e6, &out);
            const uint64_t tp = mono_us();
            int r = 0;
            if (view_fd >= 0) {
                r = fh_gfx_present(tg_ui_pixels(ui), out.boxes, out.nboxes, now / 1000);
                if (r < 0) {
                    view_fallback(&ui, &hud);
                    if (!ui) { rc = 1; break; }
                    continue;
                }
                if (!r) dropped++;
            } else if (out.nboxes < 0) r = tg_ui_present_rects(ui, NULL, 0);
            else if (out.nboxes > 0) r = tg_ui_present_rects(ui, out.boxes, out.nboxes);
            const uint64_t te = mono_us();
            const uint32_t conv = (uint32_t)(te - tp);
            tg_ui_present_stat ps = { 0 };
            if (out.nboxes && view_fd < 0) tg_ui_present_stats(ui, &ps);
            prof_frame(&prof, ui, out.draw_us + conv, te, &ps);
            if (r < 0) {
                fh_hud_invalidate(&hud);
                if (++present_fail >= 3) { say('E', "the screen is gone (present failed three times)"); rc = 1; break; }
            } else present_fail = 0;
            hud_frames++; draw_sum += out.draw_us; conv_sum += conv; px_sum += out.px;
            if ((uint32_t)out.nboxes > boxes_max && out.nboxes > 0) boxes_max = (uint32_t)out.nboxes;
            next_frame += frame_us;
            if (next_frame + frame_us < now) { dropped += (uint32_t)((now - next_frame) / frame_us); next_frame = now + frame_us; }
            if (now >= t_hud && hud_frames) {
                const fh_rec_hud h = { hud.frame_no, (uint16_t)fmin(65535, draw_sum / hud_frames / 10.0),
                                       (uint16_t)fmin(65535, conv_sum / hud_frames / 10.0),
                                       (uint16_t)fmin(65535, (draw_sum + conv_sum) / hud_frames / 10.0), px_sum / hud_frames,
                                       (uint8_t)boxes_max, (uint8_t)(dropped > 255 ? 255 : dropped) };
                fh_log_put(a.log, FH_REC_HUD, &h, sizeof h);
                hud_frames = draw_sum = conv_sum = px_sum = boxes_max = dropped = 0;
                prof_flush(&prof, &hud, a.log);
                t_hud = now + 2000000;
            }
        }
        fh_report(ui, fl, &hud, &in, &hcfg, ui_fps(&a), g_plog_on ? &plog : NULL, &pv);
        if (now >= t_cfg) {
            fh_cfg c;
            if (cfg_load(&cw, &c, 0)) {
                if (!fh_plog_busy(&plog) && !plog.editing) pl_config(&plog, cw.path);
                a.cfg = c;
                hcfg = c; hcfg.expert = expert;
                fh_hud_config(&hud, &hcfg);
                if (fl) fh_flow_headband(fl, c.headband);
                send_cmd(&a, FH_CMD_CONFIG, &c);
                say('I', "settings changed");
            }
            t_cfg = now + 500000;
        }
        if (now >= t_status) { status_write(&a, fl, &in, last_status, sizeof last_status); t_status = now + 1000000; }
        atomic_store(&a.cpu[CPU_MAIN], thread_cpu_ms());

        now = mono_us();
        const int wait = next_frame > now ? (int)((next_frame - now + 999) / 1000) : 0;
        const int k = tg_ui_key(ui, wait);
        if (k == TG_UI_NONE) continue;
        /* a held UP or DOWN marks or re-zeroes once */
        if (mode == MODE_HUNT && (k == TG_UI_UP || k == TG_UI_DOWN) && tg_ui_key_repeat(ui)) continue;
        const int before = mode;
        switch (mode) {
        case MODE_PLOG: {
            if (k == TG_UI_EXIT) {
                quit = 1;
                break;
            }
            const int was = plog.state;
            if (k == TG_UI_OK && !plog.editing && !fh_plog_busy(&plog)) pl_config(&plog, cw.path);
            if (fh_plog_key(&plog, k, now / 1000, fl ? fl->hunt_mhz : 0, fl ? fl->hunt_bw : 0)) {
                g_plog_on = 0;
                hud.plog = NULL;
            } else if (plog.state == FH_PLOG_STARTING && was != FH_PLOG_STARTING) {
                fh_hud_rezero(&hud, q);
                pl_zero = hud.zero_yaw_deg;
            }
            break;
        }
        case MODE_CAL: {
            /* ready: OK starts where the head points, Left and Right pick Quick or Full; turning: OK ends early;
             * the result: OK hunts, or tries again after a failure */
            const int start = in.cal.mode == FH_CAL_FULL ? FH_CMD_CAL_FULL : FH_CMD_CAL_START;
            const int ready = in.cal.active && in.cal.phase == FH_CAL_READY;
            if (k == TG_UI_EXIT) { send_cmd(&a, FH_CMD_CAL_CANCEL, NULL); quit = 1; }
            else if (k == TG_UI_BACK) { send_cmd(&a, in.cal.shown ? FH_CMD_CAL_CLOSE : FH_CMD_CAL_CANCEL, NULL); cal_pending = 0; }
            else if (in.cal.shown && k == TG_UI_OK) {
                send_cmd(&a, in.cal.verdict > 0 ? FH_CMD_CAL_CLOSE : start, NULL);
                if (in.cal.verdict <= 0) cal_pending = mono_us();
            } else if (ready && k == TG_UI_OK) send_cmd(&a, FH_CMD_CAL_AIM, NULL);
            else if (ready && (k == TG_UI_LEFT || k == TG_UI_RIGHT)) send_cmd(&a, k == TG_UI_RIGHT ? FH_CMD_CAL_FULL : FH_CMD_CAL_START, NULL);
            else if (in.cal.active && k == TG_UI_OK) send_cmd(&a, FH_CMD_CAL_END, NULL);
            break;
        }
        case MODE_PANEL: {
            int row = FH_ROW_CLOSE;
            const int res = fh_hud_panel_key(&hud, k, &row);
            if (res == FH_PANEL_EXIT) quit = 1;
            else if (res == FH_PANEL_RUN) {
                if (row == FH_ROW_VIEW) {
                    if (view_fd < 0) {
                        status_write(&a, fl, &in, last_status, sizeof last_status);
                        view_request(&ui, &hud, hunting);
                        if (!ui) { rc = 1; quit = 1; }
                    }
                } else if (row == FH_ROW_ANALOG) {
                    char prefix[TGC_PATH_MAX], request[TG_REQUEST_PATH];
                    tgc_path(prefix, sizeof prefix, TG_PATH_RUN "/" TG_FILE_LAUNCH);
                    if (!foreground(dir, grant) || tg_request_put(prefix, "foxhunt", "analog\n", 7, request, sizeof request))
                        say('W', "cannot request Analog FPV");
                } else if (row == FH_ROW_LEARN) {
                    send_cmd(&a, FH_CMD_CAL_START, NULL);
                    cal_pending = mono_us();
                } else if (row == FH_ROW_PLOG) {
                    g_plog_on = 1;
                    spots_load(&a);
                    pl_config(&plog, cw.path);
                    fh_plog_open(&plog, mono_us() / 1000, hunting);
                    fh_hud_rezero(&hud, q);
                    pl_zero = hud.zero_yaw_deg;
                } else if (row == FH_ROW_CHANNEL) {
                    if (fl) fh_flow_repick(fl);
                } else send_cmd(&a, FH_CMD_LAGCHECK, NULL);
            } else if (res == FH_PANEL_CHANGED) {
                fh_cfg c = hud.cfg;
                c.expert = a.cfg.expert;
                a.cfg = c;
                hcfg = hud.cfg;
                fh_hud_config(&hud, &hcfg);
                send_cmd(&a, FH_CMD_CONFIG, &c);
                cfg_persist(&c, row);
                cfg_load(&cw, &c, 0);
                if (row == FH_ROW_LOGGING) say('I', "recording %s from the next start", c.log ? "on" : "off");
                if (row == FH_ROW_WIDTH && fl) fh_flow_width(fl, c.width);
            }
            break;
        }
        default:
            if (k == TG_UI_UP) send_cmd(&a, FH_CMD_MARK, NULL);
            else if (k == TG_UI_DOWN) { send_cmd(&a, FH_CMD_REZERO, NULL); fh_hud_rezero(&hud, q); }
            else if (k == TG_UI_LEFT || k == TG_UI_RIGHT) {
                expert = k == TG_UI_RIGHT;
                hcfg.expert = expert;
                fh_hud_config(&hud, &hcfg);
            } else if (k == TG_UI_OK && !picture_lease) fh_panel_open(&hud.panel);
            else if (k == TG_UI_BACK || k == TG_UI_EXIT) quit = 1;
        }
        const int after = mode_of(&hud, &in, cal_pending);
        const fh_rec_key kr = { (uint8_t)k, (uint8_t)before, (uint8_t)after };
        fh_log_put(a.log, FH_REC_KEY, &kr, sizeof kr);
        next_frame = mono_us();
    }
    if (view_fd >= 0) view_stop(&hud);
    fh_plog_leave(&plog, mono_us() / 1000);

    if (fl) fh_flow_end(fl);
    tg_ui_close(ui);
    atomic_store(&a.stop, 1);
    fh_hud_async(&hud, 0);
    for (int i = 0; i < 3; i++) if (started[i]) pthread_join(th[i], NULL);
    put_txt(a.log, "leaving");
    fh_log_close(a.log);
    if (fl && a.cfg.freq_mhz) {                     /* Home's grey row keeps the channel; no pid: it outlives us */
        char text[128];
        snprintf(text, sizeof text, "tone=grey\nvalue=Off\ndetail=%d" DOT "%d\nshort=Off\n", a.cfg.freq_mhz, a.cfg.width);
        tg_status_store(a.status_path, text);
    } else unlink(a.status_path);
    say('I', "left, session %s", a.sess_dir[0] ? a.sess_dir : "not recorded");
    fh_engine_free(e);
    return rc;
}

/* ---- replay ------------------------------------------------------------------------------------------------ */

static int is_input(const fh_rec *r) {
    return r->type == FH_REC_LVL || r->type == FH_REC_IMU || r->type == FH_REC_CHAN ||
           (r->type == FH_REC_KEY && r->len >= 1 && (r->payload[0] & KEY_CMD));
}

static int compare_type(const char *a_dir, const char *b_dir, int type, int *count) {
    fh_logread *a = fh_logread_open(a_dir), *b = fh_logread_open(b_dir);
    int bad = 0;
    *count = 0;
    if (!a || !b) { fh_logread_close(a); fh_logread_close(b); return -1; }
    static uint8_t keep[FH_REC_PAYLOAD_MAX];
    for (;;) {
        fh_rec x, y;
        int hx, hy;
        while ((hx = fh_logread_next(a, &x)) && x.type != type) {}
        int lx = hx ? x.len : 0;
        if (hx) memcpy(keep, x.payload, (size_t)x.len);
        while ((hy = fh_logread_next(b, &y)) && y.type != type) {}
        if (!hx && !hy) break;
        if (!hx || !hy) { bad++; continue; }
        (*count)++;
        if (lx != y.len || memcmp(keep, y.payload, (size_t)lx)) bad++;
    }
    fh_logread_close(a);
    fh_logread_close(b);
    return bad;
}

static int run_replay(const char *dir, double fps, const char *out_dir) {
    fh_logread *r = fh_logread_open(dir);
    if (!r) { fprintf(stderr, "foxhunt: cannot read the session %s\n", dir); return 2; }
    char outd[TGC_PATH_MAX];
    if (out_dir) snprintf(outd, sizeof outd, "%s", out_dir);
    else {
        const char *t = getenv("TG_RUN_DIR");
        if (!t || !*t) t = getenv("TMPDIR");
        snprintf(outd, sizeof outd, "%s/foxhunt-replay", t && *t ? t : "/tmp");
    }
    fh_cfg cfg;
    fh_cfg_defaults(&cfg);
    static char cal_text[16384];
    int cal_n = -1, started = 0;
    static fh_cfg pending;
    fh_log *log = NULL;
    fh_engine *e = fh_engine_new();
    static ingest g;
    char cal_path[TGC_PATH_MAX + 32] = "";
    tg_ui *ui = NULL;
    static fh_hud hud;
    static fh_hud_in in;
#ifdef TG_HOST
    const int poll_keys = getenv("TG_UI_KEYS") != NULL;
#else
    const int poll_keys = 1;
#endif
    uint64_t t_first = 0, next_frame = 0, nrec = 0, frames = 0;
    int quit = 0;
    fh_rec rec;
    static fh_s2w_level v[FH_REC_LVL_MAX];
    while (!quit && fh_logread_next(r, &rec)) {
        if (!started && !is_input(&rec)) {
            if (rec.type == FH_REC_CFG) {
                static char t[4096];
                const int n = rec.len < (int)sizeof t - 1 ? rec.len : (int)sizeof t - 1;
                memcpy(t, rec.payload, (size_t)n); t[n] = 0;
                fh_cfg_parse(t, &cfg);
            } else if (rec.type == FH_REC_CAL && cal_n < 0 && rec.len <= (int)sizeof cal_text) {
                memcpy(cal_text, rec.payload, (size_t)rec.len); cal_n = rec.len;
            }
            continue;
        }
        if (!started) {
            started = 1;
            fh_log_opt o = { outd, 0, 256, 0, 256, 0 };
            log = fh_log_open(&o, TG_BUILD_VERSION, "replay");
            if (!log || !e) { fprintf(stderr, "foxhunt: cannot write the replay under %s\n", outd); fh_logread_close(r); fh_engine_free(e); return 2; }
            if (cal_n >= 0) {
                snprintf(cal_path, sizeof cal_path, "%s/cal.txt", fh_log_session_dir(log));
                FILE *f = fopen(cal_path, "wb");
                if (f) { fwrite(cal_text, 1, (size_t)cal_n, f); fclose(f); }
            }
            ing_init(&g, e, log, &cfg, cal_path[0] ? cal_path : NULL);
            pending = cfg;
            t_first = next_frame = rec.t_us;
            if (fps > 0) {
                ui = tg_ui_open("foxhunt");
                if (!ui) { fprintf(stderr, "foxhunt: cannot take the screen\n"); quit = 1; break; }
                fh_hud_init(&hud, ui, &cfg);
            }
        }
        switch (rec.type) {
        case FH_REC_LVL: {
            fh_rec_lvl h;
            if (rec.len < (int)sizeof h) break;
            memcpy(&h, rec.payload, sizeof h);
            if (h.n > FH_REC_LVL_MAX || rec.len != (int)(sizeof h + h.n * sizeof(fh_rec_lvl_s))) break;
            for (int i = 0; i < h.n; i++) {
                fh_rec_lvl_s s;
                memcpy(&s, rec.payload + sizeof h + (size_t)i * sizeof s, sizeof s);
                v[i].tick = s.tick; memcpy(v[i].dbm, s.dbm, 4);
            }
            ing_lvl(&g, &h, v);
            break;
        }
        case FH_REC_CHAN: {
            fh_rec_chan c;
            if (rec.len != (int)sizeof c) break;
            memcpy(&c, rec.payload, sizeof c);
            ing_chan(&g, c.mhz, c.msg, c.tick_unwrapped, rec.t_us);
            break;
        }
        case FH_REC_IMU:
            for (int i = 0; i < rec.payload[0] && rec.len >= 1 + (i + 1) * (int)sizeof(fh_rec_imu_s); i++) {
                fh_rec_imu_s s;
                memcpy(&s, rec.payload + 1 + (size_t)i * sizeof s, sizeof s);
                const imumsg m = { s.seq, s.mcu_us, s.hub_t_us, s.recv_us, { s.q[0], s.q[1], s.q[2], s.q[3] } };
                ing_imu(&g, &m);
            }
            break;
        case FH_REC_CFG: {
            static char t[4096];
            const int n = rec.len < (int)sizeof t - 1 ? rec.len : (int)sizeof t - 1;
            memcpy(t, rec.payload, (size_t)n); t[n] = 0;
            fh_cfg_parse(t, &pending);
            break;
        }
        case FH_REC_KEY:
            if (rec.len == (int)sizeof(fh_rec_key) && (rec.payload[0] & KEY_CMD)) {
                const int cmd = rec.payload[0] & ~KEY_CMD;
                ing_cmd(&g, cmd, &pending, rec.t_us);
                if (cmd == FH_CMD_CONFIG && ui) fh_hud_config(&hud, &pending);
            }
            break;
        default: break;
        }
        if (++nrec % 4096 == 0) fh_log_wait_idle(log);
        const int timed = rec.type == FH_REC_LVL || rec.type == FH_REC_IMU;
        if (timed && rec.t_us > next_frame + 2000000) next_frame = rec.t_us;
        while (ui && timed && rec.t_us >= next_frame && !quit) {
            fh_engine_snapshot(e, &in);
            no_levels_yet(&in);
            in.hub_ok = 1;
            fh_hud_out out;
            fh_hud_frame(&hud, &in, g.q, (next_frame - t_first) / 1e6, &out);
            int pr = 0;
            if (out.nboxes < 0) pr = tg_ui_present_rects(ui, NULL, 0);
            else if (out.nboxes > 0) pr = tg_ui_present_rects(ui, out.boxes, out.nboxes);
            if (pr < 0) fh_hud_invalidate(&hud);
            frames++;
            next_frame += (uint64_t)(1e6 / fps);
            if (poll_keys) {
                const int k = tg_ui_key(ui, 0);
                if (k == TG_UI_EXIT || k == TG_UI_BACK) quit = 1;
            }
        }
    }
    fh_logread_close(r);
    if (!started) { fprintf(stderr, "foxhunt: no inputs in %s\n", dir); fh_engine_free(e); return 2; }
    ing_flush_imu(&g);
    char outs[TGC_PATH_MAX];
    snprintf(outs, sizeof outs, "%s", fh_log_session_dir(log));
    fh_log_close(log);
    if (ui) tg_ui_close(ui);
    int nb = 0, ne = 0;
    const int mb = compare_type(dir, outs, FH_REC_BLK, &nb), me = compare_type(dir, outs, FH_REC_EST, &ne);
    printf("replay: %u blocks, %d mismatches (%d BLK and %d EST records compared, %d and %d differ, %llu frames)%s\n", g.blocks,
           mb < 0 || me < 0 ? -1 : mb + me, nb, ne, mb, me, (unsigned long long)frames, quit ? ", stopped early" : "");
    printf("replay session: %s\n", outs);
    fh_engine_free(e);
    return 0;
}

/* ---- simulated session (host) ------------------------------------------------------------------------------ */

#ifdef TG_HOST
typedef struct { ingest *g; } sim_ctx;

static void sim_put(void *c, int type, uint64_t t, const void *p, int len) {
    ingest *g = ((sim_ctx *)c)->g;
    const uint8_t *pl = p;
    if (type == FH_REC_CHAN) {
        fh_rec_chan ch;
        memcpy(&ch, pl, sizeof ch);
        ing_chan(g, ch.mhz, ch.msg, ch.tick_unwrapped, t);
    } else if (type == FH_REC_LVL) {
        static fh_s2w_level v[FH_REC_LVL_MAX];
        fh_rec_lvl h;
        memcpy(&h, pl, sizeof h);
        for (int i = 0; i < h.n; i++) {
            fh_rec_lvl_s s;
            memcpy(&s, pl + sizeof h + (size_t)i * sizeof s, sizeof s);
            v[i].tick = s.tick; memcpy(v[i].dbm, s.dbm, 4);
        }
        ing_lvl(g, &h, v);
    } else if (type == FH_REC_IMU) {
        for (int i = 0; i < pl[0]; i++) {
            fh_rec_imu_s s;
            memcpy(&s, pl + 1 + (size_t)i * sizeof s, sizeof s);
            const imumsg m = { s.seq, s.mcu_us, s.hub_t_us, s.recv_us, { s.q[0], s.q[1], s.q[2], s.q[3] } };
            ing_imu(g, &m);
        }
    }
    (void)len;
}

static int run_sim(double hunt_s, uint64_t seed) {
    static app_t a;
    static cfg_watch cw;
    setup_paths(&a, &cw);
    cfg_load(&cw, &a.cfg, 1);
    a.cfg.noise_dbm = -96;
    a.cfg.align_ms = 0;
    cal_path_of(a.cal_path, sizeof a.cal_path, a.data_dir, a.cfg.profile);
    fh_log *log = open_log(&a.cfg, a.data_dir, 0);
    if (!log) return 2;
    fh_engine *e = fh_engine_new();
    static ingest g;
    ing_init(&g, e, log, &a.cfg, a.cal_path);
    sim_ctx x = { &g };
    static sim_t head, w;
    static sim_session ss;
    sim_truth tr;
    sim_make_head(&head, seed, 1);
    sim_session_init(&ss, seed, 5695);
#define NOW (ss.t0_us + (uint64_t)ss.ms * 1000)
#define STEP() do { sim_session_step(&ss, &w, sim_put, &x, &tr); if (ss.ms % 2000 == 0) fh_log_wait_idle(log); } while (0)
    ing_sync(&g, 0, NOW);
    w = head;
    sim_scene(&w, seed * 31 + 5, SIM_STATIC, SIM_HEAD_STILL);
    for (int t = 0; t < 2000; t++) STEP();
    ing_cmd(&g, FH_CMD_CAL_FULL, &a.cfg, NOW);
    w = head;
    sim_scene(&w, seed * 31 + 5, SIM_STATIC, SIM_HEAD_CAL);
    const uint64_t cal_t0 = NOW;
    int aimed = 0;
    static fh_hud_in hi;
    for (int t = 0; t < 52000; t++) {
        STEP();
        if (!aimed) {
            fh_engine_snapshot(e, &hi);
            if (hi.t_us >= cal_t0) { ing_cmd(&g, FH_CMD_CAL_AIM, &a.cfg, NOW); aimed = 1; }
        }
    }
    fh_engine_snapshot(e, &hi);
    const int verdict = hi.cal.verdict;
    ing_cmd(&g, FH_CMD_CAL_CLOSE, &a.cfg, NOW);
    w = head;
    sim_scene(&w, seed * 17 + 3, SIM_STATIC, SIM_HEAD_SCAN);
    const int total = (int)(hunt_s * 1000);
    for (int t = 0; t < total; t++) {
        if (t % 5000 == 0) ing_cmd(&g, FH_CMD_MARK, &a.cfg, NOW);
        STEP();
    }
    ing_flush_imu(&g);
    ing_sync(&g, 0, NOW);
#undef STEP
#undef NOW
    fh_engine_snapshot(e, &hi);
    printf("sim: %u blocks, state %d, calibration verdict %d, %u marks\n", g.blocks, hi.state, verdict, hi.mark_no);
    printf("session: %s\n", fh_log_session_dir(log));
    fh_log_close(log);
    fh_engine_free(e);
    return 0;
}
#endif

static int analog_picture(const tg_rc_state *s, char *status, size_t n) {
    char path[TGC_PATH_MAX];
    tgc_path(path, sizeof path, TG_PATH_ANALOG_PEER "/" TG_FILE_ANALOG_STATUS);
    return s->front == TG_RC_ANALOG && s->owner == TG_RC_ANALOG && !s->recovering && !s->ticket &&
           !s->draining && tg_rc_live(s) && tgc_read(path, status, n) > 0 && !strncmp(status, "state=viewing\n", 14);
}

static void return_picture(int dir, uint64_t grant) {
    tg_rc_state s;
    fh_hold hold;
    char path[TGC_PATH_MAX];
    tgc_path(path, sizeof path, TG_PATH_ANALOG_DIR);
    fh_hold_init(&hold, path, "foxhunt");
    uint64_t end = mono_us() + TG_LIMIT_RADIO_HANDOFF_MS * 1000ull;
    for (;;) {
        if (tg_rc_read(dir, &s) || s.front != TG_RC_FOXHUNT || s.grant != grant || s.ticket ||
            s.draining || s.recovering || !tg_rc_live(&s)) return;
        if (!s.owner) break;
        if (!fh_hold_service(&hold) || mono_us() >= end) { say('W', "Analog return blocked: stock unconfirmed"); return; }
        sleep_us(50000);
    }
    if (tg_rc_update(dir, &s, TG_RC_YIELD, TG_RC_FOXHUNT, grant)) return;
    char peer[TGC_PATH_MAX], prefix[TGC_PATH_MAX], request[TG_REQUEST_PATH], line[80];
    tgc_path(peer, sizeof peer, TG_PATH_CURRENT "/mods/analog");
    tgc_path(prefix, sizeof prefix, TG_PATH_RUN "/" TG_FILE_LAUNCH);
    int len = snprintf(line, sizeof line, "analog --remember %" PRIu64 "\n", s.revision);
    if (access(peer, F_OK) || tg_request_put(prefix, "foxhunt", line, len, request, sizeof request)) {
        say('W', "Analog return failed: launch unavailable, left on stock");
        return;
    }
    end = mono_us() + TG_LIMIT_FOXHUNT_RETURN_MS * 1000ull;
    uint64_t revision = s.revision;
    while (mono_us() < end && !tg_rc_read(dir, &s) && tg_rc_live(&s)) {
        if (s.front == TG_RC_ANALOG && s.grant == revision + 1 && !s.ticket && !s.draining) {
            if (s.owner == TG_RC_ANALOG) { say('I', "Analog accepted return"); return; }
            sleep_us(50000);
            continue;
        }
        if (s.revision != revision && s.ticket != revision + 1) break;
        sleep_us(50000);
    }
    unlink(request);
    say('W', "Analog return failed: launch not accepted");
}

static int run_live(void) {
    int dir = fh_data();
    if (dir < 0) return 1;
    int ui = openat(dir, "foxhunt", O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    uint64_t grant;
    int rc = 1;
    tg_rc_state s;
    char status[512];
    if (ui >= 0 && !flock(ui, LOCK_EX | LOCK_NB) && !tg_rc_read(dir, &s)) {
        int resume = analog_picture(&s, status, sizeof status);
        const char *width = resume ? strstr(status, "\nhunt_bw=") : NULL;
        if (width && !g_hunt_only) {
            char path[TGC_PATH_MAX];
            tgc_path(path, sizeof path, TG_PATH_ANALOG_PEER "/" TG_FILE_ANALOG_UI_LOCK);
            int popup = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            const char *freq = strstr(status, "\nfreq_mhz=");
            int mhz = freq ? atoi(freq + strlen("\nfreq_mhz=")) : 0, bw = atoi(width + strlen("\nhunt_bw="));
            if (popup >= 0 && !flock(popup, LOCK_SH | LOCK_NB) && mhz > 0 &&
                (bw == 10 || bw == 20) && picture_current(dir, s.grant, s.lease))
                rc = live_ui(dir, s.grant, s.lease, mhz, bw);
            else say('W', "Analog overlay unavailable: check picture, four antennas and CP offload");
            if (popup >= 0) close(popup);
            close(ui);
            close(dir);
            return rc;
        }
        if (fh_select_from(dir, &grant, s)) { close(ui); close(dir); return 1; }
        if ((!unlinkat(ui, TG_FILE_ANALOG_CMD, 0) || errno == ENOENT) && foreground(dir, grant))
            rc = live_ui(dir, grant, 0, 0, 0);
        if (resume && !rc) return_picture(dir, grant);
        close(ui);
        ui = -1;
        fh_yield_orphan(dir, grant);
    }
    if (ui >= 0) close(ui);
    close(dir);
    return rc;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc >= 3 && !strcmp(argv[1], "--replay")) {
        double fps = 30;
        const char *out = NULL;
        for (int i = 3; i + 1 < argc; i += 2) {
            if (!strcmp(argv[i], "--fps")) fps = atof(argv[i + 1]);
            else if (!strcmp(argv[i], "--out")) out = argv[i + 1];
        }
        return run_replay(argv[2], fps, out);
    }
#ifdef TG_HOST
    if (argc >= 3 && !strcmp(argv[1], "--sim"))
        return run_sim(atof(argv[2]), argc >= 4 ? strtoull(argv[3], NULL, 10) : 500);
#endif
    if (argc == 2 && !strcmp(argv[1], "--overlay")) { g_overlay = g_hunt_only = 1; return run_live(); }
    if (argc == 2 && !strcmp(argv[1], "--hunt")) { g_hunt_only = 1; return run_live(); }
    if (argc > 1) {
        fprintf(stderr, "usage: foxhunt [--hunt | --overlay] [--replay <session dir> [--fps N] [--out DIR]]"
#ifdef TG_HOST
                        " | --sim <hunt seconds> [seed]"
#endif
                        "\n");
        return 2;
    }
    return run_live();
}
