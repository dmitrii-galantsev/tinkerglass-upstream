// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * A hub client for the host tests, built on the SDK helper (device/sdk/tg_hub.h).
 *
 *   client NAME sub N          subscribe IMU, read N samples, unsubscribe, close
 *   client NAME hold           subscribe IMU and read until killed (never unsubscribes)
 *   client NAME slow MS N      subscribe IMU, read nothing for MS ms, then read N samples
 *   client NAME version V      say HELLO as protocol version V
 *   client NAME garbage        send a packet that is no hub message
 *   client NAME topic T        subscribe topic T
 *
 * Prints one line per result ("ok …", "samples …", "status …") on stdout.
 */
#include <signal.h>

#include "tg_hub.h"

static int open_or_die(const char *name) {
    tg_hub_welcome w;
    int st, fd = tg_hub_open(name, &w, &st);
    if (fd < 0) {
        printf("open %d %s\n", st, tg_hub_strerror(st));
        exit(2);
    }
    printf("welcome pid=%u topics=%u\n", w.hub_pid, w.topics);
    return fd;
}

/* read n samples (or until timeout_ms passes without one): count, seq gaps, events.
 * -1 if the hub closed the connection. */
static int read_samples(int fd, int n, int timeout_ms) {
    tg_hub_msg m;
    uint32_t first = 0, last = 0, gaps = 0;
    int got = 0, events = 0, r = 0;
    while (got < n) {
        r = tg_hub_recv(fd, &m, timeout_ms);
        if (r <= 0) break;
        if (m.hdr.type == TG_HUB_EVENT) {
            printf("event %d\n", m.hdr.status);
            events++;
            continue;
        }
        if (m.hdr.type != TG_HUB_SAMPLE || m.hdr.topic != TG_HUB_TOPIC_IMU) continue;
        float qn = m.u.imu.w * m.u.imu.w + m.u.imu.x * m.u.imu.x + m.u.imu.y * m.u.imu.y + m.u.imu.z * m.u.imu.z;
        if (qn < 0.9f || qn > 1.1f || m.u.imu.rate_hz != 100) {
            printf("bad sample\n");
            exit(3);
        }
        if (got && m.hdr.seq != last + 1) gaps += m.hdr.seq - last - 1;
        if (!got) first = m.hdr.seq;
        last = m.hdr.seq;
        got++;
    }
    printf("samples %d first=%u last=%u gaps=%u events=%d%s\n", got, first, last, gaps, events, r < 0 ? " closed" : "");
    fflush(stdout);
    return r < 0 ? -1 : 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) return 2;
    const char *name = argv[1], *mode = argv[2];
    if (!strcmp(mode, "sub") && argc >= 4) {
        int fd = open_or_die(name);
        int st = tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU);
        printf("subscribe %d\n", st);
        read_samples(fd, atoi(argv[3]), 3000);
        printf("unsubscribe %d\n", tg_hub_unsubscribe(fd, TG_HUB_TOPIC_IMU));
        tg_hub_close(fd);
        return 0;
    }
    if (!strcmp(mode, "hold")) {
        int fd = open_or_die(name);
        printf("subscribe %d\n", tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU));
        while (read_samples(fd, 50, -1) == 0) {}
        return 1;
    }
    if (!strcmp(mode, "slow") && argc >= 5) {
        int fd = open_or_die(name);
        printf("subscribe %d\n", tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU));
        usleep((useconds_t)atoi(argv[3]) * 1000);
        read_samples(fd, atoi(argv[4]), 3000);
        tg_hub_close(fd);
        return 0;
    }
    if (!strcmp(mode, "version") && argc >= 4) {
        char path[108];
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        tg_hub_socket_path(path, sizeof path);
        memcpy(a.sun_path, path, strlen(path) + 1);
        int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
            printf("connect failed\n");
            return 2;
        }
        tg_hub_msg m;
        memset(&m, 0, sizeof m);
        m.hdr.magic = TG_HUB_MAGIC;
        m.hdr.version = (uint16_t)atoi(argv[3]);
        m.hdr.type = TG_HUB_HELLO;
        m.hdr.seq = 7;
        snprintf(m.u.hello.name, sizeof m.u.hello.name, "%s", name);
        send(fd, &m, sizeof(tg_hub_hdr) + sizeof(tg_hub_hello), MSG_NOSIGNAL);
        int r = tg_hub_recv(fd, &m, 2000);
        if (r <= 0) {
            printf("no reply\n");
            return 0;
        }
        printf("reply type=0x%02x status=%d version=%u seq=%u\n", m.hdr.type, m.hdr.status, m.hdr.version, m.hdr.seq);
        r = tg_hub_recv(fd, &m, 2000);
        printf("then %s\n", r < 0 ? "closed" : r == 0 ? "open" : "more");
        return 0;
    }
    if (!strcmp(mode, "garbage")) {
        char path[108];
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        tg_hub_socket_path(path, sizeof path);
        memcpy(a.sun_path, path, strlen(path) + 1);
        int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
            printf("connect failed\n");
            return 2;
        }
        send(fd, "hello", 5, MSG_NOSIGNAL);
        tg_hub_msg m;
        int r = tg_hub_recv(fd, &m, 2000);
        if (r > 0) printf("reply status=%d\n", m.hdr.status);
        r = tg_hub_recv(fd, &m, 2000);
        printf("then %s\n", r < 0 ? "closed" : "open");
        return 0;
    }
    if (!strcmp(mode, "topic") && argc >= 4) {
        int fd = open_or_die(name);
        printf("subscribe %d\n", tg_hub_subscribe(fd, atoi(argv[3])));
        tg_hub_close(fd);
        return 0;
    }
    return 2;
}
