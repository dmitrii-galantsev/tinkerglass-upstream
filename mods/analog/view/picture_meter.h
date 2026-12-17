#ifndef ANALOG_PICTURE_METER_H
#define ANALOG_PICTURE_METER_H

#include "hold_levels.h"
#include "later.h"
#include "../gen/tg_analog_contract.h"
#include <limits.h>

static struct {
    const char *path;
    int fd, mhz, bw, connected;
    uint64_t next_ms;
    uint32_t seq, n;
    hold_level_rec collecting[TG_LIMIT_ANALOG_PICTURE_BATCH], ready[TG_LIMIT_ANALOG_PICTURE_BATCH];
} meter = { .fd = -1 };
_Static_assert(sizeof meter.ready <= PIPE_BUF, "picture levels must be one atomic write");

static void picture_send(void) {
    if (meter.fd < 0) {
        meter.fd = open(meter.path, O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (meter.fd < 0) return;
        struct stat st;
        if (fstat(meter.fd, &st) || !S_ISFIFO(st.st_mode)) { close(meter.fd); meter.fd = -1; return; }
    }
    if (write(meter.fd, meter.ready, sizeof meter.ready) < 0 && errno != EAGAIN && errno != EINTR) {
        close(meter.fd);
        meter.fd = -1;
    }
    __atomic_store_n(&meter.connected, meter.fd >= 0, __ATOMIC_RELAXED);
}

static void picture_sample(const radio_frame_t *frame) {
    uint64_t ms = frame->t_us / 1000;
    if (!meter.bw || ms < meter.next_ms || (frame->u.h.fmt & IQP_FMT_MASK) != IQP_FMT_IQ8_MRC4) return;
    uint32_t p[4];
    if (!hold_frame_powers(frame, p, NULL)) return;
    meter.next_ms = ms + 1;
    hold_level_fill(&meter.collecting[meter.n++], meter.seq++, frame->t_us, meter.mhz, meter.bw,
                    frame->gain, HOLD_LEVEL_FLAG_CP, p);
    if (meter.n < sizeof meter.collecting / sizeof meter.collecting[0]) return;
    meter.n = 0;
    if (!__atomic_load_n(&meter.connected, __ATOMIC_RELAXED)) meter.next_ms = ms + TG_LIMIT_ANALOG_PICTURE_PROBE_MS;
    if (__atomic_load_n(&g_later.f[LATER_METER].full, __ATOMIC_ACQUIRE)) return;
    memcpy(meter.ready, meter.collecting, sizeof meter.ready);
    later_call(LATER_METER, picture_send);
}

#endif
