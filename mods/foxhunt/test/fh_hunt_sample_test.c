#include "../phaselog/hunt_sample.h"
#include "../receiver/view/hold_levels.h"
#include "../radio/fh_meter.h"
#include "../receiver/view/hold.h"
#include <assert.h>
#include <pthread.h>
#include <unistd.h>

static pthread_t drain;
int __real_rename(const char *, const char *);
int __wrap_rename(const char *from, const char *to) {
    assert(!pthread_equal(pthread_self(), drain));
    return __real_rename(from, to);
}

static volatile int stop;
static radio_frame_t f;
static uint32_t mode;
static int gain;
static int ts_mask;                 /* time-share test: put a headband mask in the frames */
static enum { HEALTHY, OVERRUN, SLOW_START, STARVED, GAIN_STUCK, RESTARTS, STALL, SILENT, FAILED } fault;

int radio_open(void) { return 0; }
void radio_close(void) {}
void radio_gain(int db) { gain = db; }
int radio_tune(int mhz) { return mhz == 5695 ? 0 : -1; }
int radio_start(int antennas, uint32_t flags) {
    mode = flags;
    return antennas == RADIO_ALL ? 0 : -1;
}
uint64_t now_us(void) {
    const int step = fault == OVERRUN ? 65000 : fault == STARVED ? 400000 : fault == SLOW_START ? 20000 : 250;
    const int gap = fault == STALL ? 650000 : fault == SILENT ? 2100000 : 0;
    return 1000000 + step * f.u.h.seq + (f.u.h.seq == 160 ? gap : 0);
}
radio_frame_t *radio_next(int ms) {
    (void)ms;
    if (f.u.h.seq == (fault == GAIN_STUCK ? 12000 : 160)) { stop = 1; return NULL; }
    f.t_us = now_us();
    f.gain = fault == GAIN_STUCK ? -20 : gain;
    f.u.h.peak = 1000;
    if (ts_mask) {
        const uint32_t m = f.u.h.seq < 80 ? 0u : 3u;
        f.u.h.fmt = IQP_FMT_IQ8X4 | (m << 4) | (f.u.h.seq == 60 ? IQP_FMT_HB_TRANS : 0u);
    } else f.u.h.fmt = IQP_FMT_IQ8X4;
    return &f;
}
void radio_done(void) { f.u.h.seq++; }
void radio_stats(radio_stats_t *st) {
    *st = (radio_stats_t){ .frames = f.u.h.seq, .restarts = fault == RESTARTS ? 2 : fault == STALL,
                           .failed = fault == FAILED, .overruns = fault == STALL ? 2500 : fault == OVERRUN ? 2 : 0 };
}

static void stream(int mode_arg) {
    int phase = mode_arg == 1;
    f.u.h.seq = 0;
    stop = 0;
    const char *dir = getenv("TMPDIR");
    assert(dir && *dir);
    char status[256], fifo[256];
    snprintf(status, sizeof status, "%s/hold.status", dir);
    snprintf(fifo, sizeof fifo, "%s/%s", dir, TG_FILE_ANALOG_LEVELS);
    assert(!hold_levels_make_fifo(fifo));
    fh_meter meter;
    fh_meter_init(&meter, fifo);
    assert(!fh_meter_open(&meter));
    char *args[16];
    int ac = 0;
    args[ac++] = "receiver"; args[ac++] = "hold"; args[ac++] = "-f"; args[ac++] = "5695";
    args[ac++] = "-b"; args[ac++] = "20"; args[ac++] = "-m"; args[ac++] = "foxhunt";
    args[ac++] = "-s"; args[ac++] = status;
    if (mode_arg == 3) { args[ac++] = "-a"; args[ac++] = "4"; }
    else if (phase) args[ac++] = "-p";
    else if (mode_arg) args[ac++] = "-c";
    args[ac] = NULL;
    int rc = hold_main(ac, args, &stop);
    fh_meter_rec records[64];
    int n = fh_meter_read(&meter, records, 64), packets = 0;
    fh_meter_close(&meter);
    if (!fault) {
        char text[256] = {0};
        FILE *fp = fopen(status, "r");
        assert(fp && fread(text, 1, sizeof text - 1, fp));
        fclose(fp);
        assert(!!strstr(text, "reason=phase-fallback\n") == (mode_arg == 2));
    }
    unlink(status);
    unlink(fifo);
    if (mode_arg == 3)
        assert(mode == (RADIO_FLAGS_20 | IQP_F_FOUR | IQP_F_HB_SWITCH | IQP_F_HB_PERIOD(100) | IQP_F_HEADBAND(0)));
    else
        assert(mode == (RADIO_FLAGS_20 | IQP_F_FOUR | (phase ? 0 : IQP_F_CP_OFFLOAD | IQP_F_FAST_GAIN)));
    if (fault == SLOW_START || fault == OVERRUN) { assert(rc == 0); return; }
    if (fault && fault != STALL) { assert(rc != 0); return; }
    assert(rc == 0);
    assert(n == 40 && !!(records[0].flags & FH_SAMPLE_RESET) == phase);
    for (int i = 0; i < n; i++) {
        assert(records[i].p[2] == 144 * 256 && records[i].gain == 20);
        assert(records[i].p[0] == 1);
        packets += !!(records[i].flags & FH_SAMPLE_PHASE);
        if (mode_arg == 3) {
            assert(records[i].flags & HOLD_LEVEL_FLAG_HB);
            assert(HOLD_LEVEL_HB_OF(records[i].flags) == (i < 20 ? 0u : 3u));
        }
    }
    assert(packets == (phase ? 4 : 0));
}

int main(void) {
    drain = pthread_self();
    f.u.h.n = 3966;
    f.u.h.fmt = IQP_FMT_IQ8X4;
    for (int i = 0; i < f.u.h.n; i++) {
        const int8_t iq[] = { 6, 0, 0, 10, 12, 0, 0, -8 };
        memcpy(f.u.bytes + sizeof f.u.h + 8*i, iq, 8);
    }
    uint32_t ref[4];
    assert(hold_frame_powers(&f, ref, NULL));
    cov4_sums s = {0};
    uint32_t p[4];
    hold_frame_cov(&f, &s, p);
    for (int i = 0; i < 4; i++) assert(fh_meter_dbm(p[i], 8) == fh_meter_dbm(ref[i], 8));
    const double outdoor_mean[4] = { 1938.5, 2661.7, 647.9, 442.3 };
    const int before[4] = { -44, -44, -49, -51 };
    for (int i = 0; i < 4; i++) {
        const int db = fh_meter_dbm(hold_power16(llround(15360 * outdoor_mean[i]), 15360), 4);
        assert(abs(db - before[i]) <= 2);
    }
    const double whoop_mean[4] = { 2945, 1888.9, 1060.5, 1411.4 };
    const int whoop_before[4] = { -50, -53, -55, -53 };
    for (int i = 0; i < 4; i++) {
        const int db = fh_meter_dbm(hold_power16(llround(61440 * whoop_mean[i]), 61440), 12);
        assert(abs(db - whoop_before[i]) <= 3);
    }
    uint8_t packet[7];
    assert(hunt_sample_pack(packet, &s));
    phase_batch b = {0};
    hunt_sample_add(&b, packet, p, 1000000);
    assert(b.n == 1 && b.nose[0].y > .99 && b.sample[0][3].y < -.99 && b.sample[0][4].x < -.99);
    assert(b.sample[0][5].weight == 1);
    s.clip[3] = 1;
    assert(!hunt_sample_pack(packet, &s));
    for (int i = 0; i < f.u.h.n; i++) memset(f.u.bytes + sizeof f.u.h + 8*i, 0, 2);
    ts_mask = 0;
    stream(0);
    stream(1);
    stream(2);
    ts_mask = 1;
    stream(3);
    ts_mask = 0;
    fault = OVERRUN;
    stream(1);
    fault = SLOW_START;
    stream(1);
    fault = STALL;
    stream(1);
    fault = RESTARTS;
    stream(1);
    fault = FAILED;
    stream(1);
    fault = SILENT;
    stream(1);
    fault = STARVED;
    stream(1);
    fault = GAIN_STUCK;
    stream(1);
}
