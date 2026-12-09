// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * mcu_fake.c — a fake MCU for host tests (-DTG_HOST builds only; no DUML).
 *
 * The MCU's state outlives the process that switched it, as on the goggles: it is the file
 * $TG_ROOT/mcu ("on" / "off"), and every command is a line in $TG_ROOT/mcu.log
 * ("start <pid>", "stop <pid>"). While a helper has it on, a thread feeds it 100 Hz packets
 * shaped like Glass 0x15/0x32 (a slow yaw turn).
 *
 * $TG_TEST_IMU picks a behaviour:
 *   ok (default)
 *   unavailable   test:3 is taken (mcu_listen fails)
 *   crash-once    the first helper dies by SIGSEGV after 30 packets ($TG_ROOT/crashed marks it)
 *   hang          the helper never finishes its stop (only the helper: the stopper works)
 *   nack          stops are not acknowledged
 *   bad           every second packet is not a unit quaternion
 */
#ifdef TG_HOST
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tgc.h"
#include "mcu.h"

static mcu_packet_cb g_cb;
static volatile int g_on;
static int g_listening;

static int mode(const char *m) {
    const char *v = getenv("TG_TEST_IMU");
    return v && !strcmp(v, m);
}

static void mcu_log(const char *what) {
    char p[TGC_PATH_MAX], line[64];
    tgc_path(p, sizeof p, "/mcu.log");
    int n = snprintf(line, sizeof line, "%s %d\n", what, (int)getpid());
    int fd = open(p, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd >= 0) {
        ssize_t w = write(fd, line, (size_t)n);
        (void)w;
        close(fd);
    }
    tgc_path(p, sizeof p, "/mcu");
    tgc_write_str(p, !strcmp(what, "start") ? "on\n" : "off\n");
}

static void *feeder(void *arg) {
    (void)arg;
    uint32_t n = 0;
    for (;;) {
        usleep(10000);
        if (!g_on) continue;
        n++;
        if (mode("crash-once") && n == 30) {
            char p[TGC_PATH_MAX];
            tgc_path(p, sizeof p, "/crashed");
            if (!tgc_exists(p)) {
                tgc_write_str(p, "1\n");
                raise(SIGSEGV);
            }
        }
        float a = (float)n * 0.00314159f; /* 0.18° per packet about z */
        float q[4] = { cosf(a), 0.f, 0.f, sinf(a) };
        if (mode("bad") && (n & 1)) q[0] = 2.f;
        uint8_t pkt[26] = { 0 };
        uint32_t t = n * 10000u;
        uint16_t rate = 100;
        memcpy(pkt, q, 16);
        memcpy(pkt + 16, &t, 4);
        memcpy(pkt + 24, &rate, 2);
        if (g_cb) g_cb(pkt, sizeof pkt);
    }
    return NULL;
}

int mcu_open(void) { return 0; }

int mcu_listen(mcu_packet_cb cb) {
    if (mode("unavailable")) {
        tgc_log('W', "hub.imu", "test:3 unavailable (fake)");
        return -1;
    }
    g_cb = cb;
    g_listening = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, feeder, NULL) != 0) return -1;
    pthread_detach(t);
    return 0;
}

int mcu_attitude(int on) {
    if (!on && g_listening && mode("hang"))
        for (;;) pause();
    mcu_log(on ? "start" : "stop");
    g_on = on;
    int ok = on || !mode("nack");
    tgc_log(ok ? 'I' : 'W', "hub.imu", "MCU attitude %s -> imu:2 (fake): %s", on ? "start" : "stop",
            ok ? "ack" : "no ack");
    return ok ? 0 : -1;
}
#endif
