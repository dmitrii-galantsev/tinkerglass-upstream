// SPDX-License-Identifier: AGPL-3.0-or-later
/* wifi_up and wifi_down. The units: wifi_config.c, wifi_iface.c (driver, interface, addresses), wifi_ap.c,
 * wifi_join.c, wifi_dhcp.c (udhcpc's script), wifi_sys.c (paths, files, commands, processes). */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tg_contract.h"
#include "wifi_internal.h"

static char g_if[IFNAMSIZ];             /* the interface of the last wifi_up */
static int g_used;                      /* wifi_up configured it: wifi_down takes it down */

/* DJI's dji_network owns the radio while its Wi-Fi is on */
static int refuse_if_taken(char *err, size_t n) {
    static const char *const owners[] = { "hostapd", "wpa_supplicant" };
    for (size_t i = 0; i < sizeof owners / sizeof *owners; i++) {
        pid_t pid = proc_find(owners[i]);
        if (pid)
            return wifi_fail(err, n, "%s is already running (pid %d): DJI's Wi-Fi service owns the radio; turn the goggles' Wi-Fi off first (nothing was touched)",
                             owners[i], (int)pid);
    }
    return 0;
}

static int bring_up(const wifi_cfg_t *c, wifi_link_t *link, char *err, size_t n) {
    if (iface_bring(link->ifname, sizeof link->ifname, err, n)) return -1;
    snprintf(g_if, sizeof g_if, "%s", link->ifname);
    g_used = 1;
    return c->mode == WIFI_AP ? ap_up(c, link, err, n) : join_up(c, link, err, n);
}

int wifi_up(const wifi_cfg_t *c, const volatile sig_atomic_t *stop, wifi_link_t *link, char *err, size_t n) {
    if (err && n) err[0] = 0;
    memset(link, 0, sizeof *link);
    if (c->mode != WIFI_AP && c->mode != WIFI_JOIN) return wifi_fail(err, n, "Wi-Fi mode is off");
    if (wifi_cfg_check(c, err, n)) return -1;
    char dir[WIFI_PATH_MAX];
    sys_run_path(dir, sizeof dir, "");
    sys_mkdirs(dir, 0771);
    daemons_stop(TG_WIFI_DOWN_MS);
    if (refuse_if_taken(err, n)) return -1;
    sys_stop_on(stop);
    int rc = bring_up(c, link, err, n);
    sys_stop_on(NULL);
    if (rc) wifi_down();
    return rc;
}

void wifi_down(void) {
    int had = daemons_stop(TG_WIFI_DOWN_MS);
    if ((g_used || had) && (g_if[0] || iface_find(g_if, sizeof g_if) == 0)) iface_reset(g_if);
    static const char *const files[] = { "hostapd.conf", "wpa_supplicant.conf", "dnsmasq.conf", "dnsmasq.leases" };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        char p[WIFI_PATH_MAX];
        sys_run_path(p, sizeof p, files[i]);
        unlink(p);
    }
    g_used = 0;
}
