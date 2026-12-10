// SPDX-License-Identifier: AGPL-3.0-or-later
#include <signal.h>
#include "tg_hub.h"

static volatile sig_atomic_t stop;
static void on_sig(int s) { (void)s; stop = 1; }
static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }

int main(int c, char **v) {
    if (c < 2) { puts("usage: imulog <out.csv> [seconds]"); return 1; }
    const double secs = c > 2 ? atof(v[2]) : 0;
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_sig;
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
    FILE *o = fopen(v[1], "w");
    if (!o) { perror(v[1]); return 1; }
    tg_hub_welcome w; int st;
    int fd = tg_hub_open("imulog", &w, &st);
    if (fd < 0) { printf("hub: %s\n", tg_hub_strerror(st)); fclose(o); return 1; }
    if ((st = tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU)) != TG_HUB_OK) { printf("subscribe: %s\n", tg_hub_strerror(st)); tg_hub_close(fd); fclose(o); return 1; }
    fprintf(o, "t_mono_us,hub_t,qw,qx,qy,qz,yaw,pitch,roll\n");
    const uint64_t t0 = now_us();
    unsigned long n = 0;
    while (!stop && (secs <= 0 || now_us() - t0 < (uint64_t)(secs * 1e6))) {
        tg_hub_msg m;
        int r = tg_hub_recv(fd, &m, 100);
        if (r < 0) { puts("hub connection lost"); break; }
        if (r == 0) continue;
        if (m.hdr.type == TG_HUB_EVENT) { printf("hub event: %s\n", tg_hub_strerror(m.hdr.status)); continue; }
        if (m.hdr.type != TG_HUB_SAMPLE || m.hdr.topic != TG_HUB_TOPIC_IMU) continue;
        const tg_hub_imu *s = &m.u.imu;
        float yaw, pitch, roll;
        tg_hub_imu_ypr(s, &yaw, &pitch, &roll);
        fprintf(o, "%llu,%u,%.6f,%.6f,%.6f,%.6f,%.3f,%.3f,%.3f\n", (unsigned long long)s->t_us, s->mcu_t_us, s->w, s->x, s->y, s->z, yaw, pitch, roll);
        if (++n % 100 == 0) fflush(o);
    }
    tg_hub_unsubscribe(fd, TG_HUB_TOPIC_IMU);
    tg_hub_close(fd);
    fclose(o);
    printf("imulog: %lu samples\n", n);
    return 0;
}
