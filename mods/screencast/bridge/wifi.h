// SPDX-License-Identifier: AGPL-3.0-or-later
/* Screen Cast over Wi-Fi: the goggles' hotspot (ap) or a network they join (join). Paths, tools and limits:
 * contract "wifi". */
#ifndef TG_SCREENCAST_WIFI_H
#define TG_SCREENCAST_WIFI_H

#include <arpa/inet.h>
#include <net/if.h>
#include <signal.h>
#include <stddef.h>

typedef enum { WIFI_OFF, WIFI_AP, WIFI_JOIN } wifi_mode_t;

typedef struct {
    wifi_mode_t mode;
    char ssid[64];
    char psk[96];
    int channel;                /* ap only */
    int port;                   /* TCP, the stream */
    int discovery;              /* answer UDP discovery on discovery_port */
    int discovery_port;
} wifi_cfg_t;

typedef struct {
    char ifname[IFNAMSIZ];
    char ip[INET_ADDRSTRLEN];
} wifi_link_t;

/* $TG_CONFIG_FILE: defaults for missing keys; malformed values keep the default (the channel is clamped). */
void wifi_config(wifi_cfg_t *c);
/* 0 with the interface and its address in *link, or -1 with the reason in err and everything undone. While
 * *stop is set its waits end. Refuses, touching nothing, while a hostapd or wpa_supplicant runs. */
int wifi_up(const wifi_cfg_t *c, const volatile sig_atomic_t *stop, wifi_link_t *link, char *err, size_t n);
/* Stops what wifi_up started, or an earlier bridge left (pidfiles); idempotent. */
void wifi_down(void);
/* udhcpc runs the bridge as its script: the exit status for the event in argv[1], or -1 when it is none. */
int wifi_dhcp_event(int argc, char **argv);

#endif
