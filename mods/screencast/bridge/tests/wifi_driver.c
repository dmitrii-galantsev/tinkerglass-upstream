// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wifi_internal.h"

static void up(const wifi_cfg_t *c, volatile sig_atomic_t *stop) {
    char err[512];
    wifi_link_t link;
    int rc = wifi_up(c, stop, &link, err, sizeof err);
    printf("rc=%d %s\n", rc, rc ? err : link.ifname);
    if (!rc) printf("ip=%s\n", link.ip);
}

/* run <ms> <stoppable 0|1> <stop 0|1> <out 0|1> argv...: the runner, not dry */
static void run(char **argv) {
    static volatile sig_atomic_t stop;
    stop = atoi(argv[4]);
    sys_stop_on(&stop);
    char out[256];
    int want = atoi(argv[5]);
    const char *const *cmd = (const char *const *)argv + 6;
    int ms = atoi(argv[2]);
    int rc = atoi(argv[3]) ? sys_run_stoppable(cmd, ms, want ? out : NULL, sizeof out) : sys_run(cmd, ms, want ? out : NULL, sizeof out);
    printf("rc=%d\n", rc);
    if (want) printf("out=%s\n", out);
    if (rc) {
        char err[300];
        sys_failed("the command", rc, ms, want ? out : "", err, sizeof err);
        printf("err=%s\n", err);
    }
}

int main(int argc, char **argv) {
    wifi_cfg_t c;
    if (argc < 2) return 2;
    const char *cmd = argv[1];
    if (!strcmp(cmd, "config")) {
        wifi_config(&c);
        printf("mode=%d ssid=%s psk=%s channel=%d port=%d discovery=%d dport=%d\n", c.mode, c.ssid, c.psk, c.channel, c.port,
               c.discovery, c.discovery_port);
    } else if (!strcmp(cmd, "up") || !strcmp(cmd, "updown")) {
        wifi_config(&c);
        up(&c, NULL);
        if (!strcmp(cmd, "updown")) {
            wifi_down();
            wifi_down();
        }
    } else if (!strcmp(cmd, "cfg") && argc == 6) {
        memset(&c, 0, sizeof c);
        c.mode = (wifi_mode_t)atoi(argv[2]);
        snprintf(c.ssid, sizeof c.ssid, "%s", argv[3]);
        snprintf(c.psk, sizeof c.psk, "%s", argv[4]);
        c.channel = atoi(argv[5]);
        up(&c, NULL);
    } else if (!strcmp(cmd, "down")) {
        wifi_down();
        wifi_down();
        printf("down\n");
    } else if (!strcmp(cmd, "dhcp")) {
        printf("rc=%d\n", wifi_dhcp_event(argc - 1, argv + 1));
    } else if (!strcmp(cmd, "run") && argc > 6) {
        run(argv);
    } else return 2;
    return 0;
}
