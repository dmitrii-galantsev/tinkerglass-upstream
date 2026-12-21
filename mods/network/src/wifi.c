// SPDX-License-Identifier: AGPL-3.0-or-later
/* The Wi-Fi link: the goggles' hotspot (ap) or a network they join (join). */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "net_internal.h"
#include "tg_contract.h"
#include "tg_network_contract.h"

static char g_if[IFNAMSIZ];
static int g_used;                      /* wifi_up configured g_if: wifi_down takes it down */
static int g_portal_ok;                 /* the portal was started for this link */
static long long g_portal_try;          /* the last start attempt: at most one every 5 s */
static char g_portal_ip[INET_ADDRSTRLEN];   /* the address the running portal was started with */

#define PORTAL_DNS_PORT 53
#define PORTAL_RETRY_MS 5000

/* The portal is a recorded daemon like the others, but the link does not depend on it: a bind that
 * fails keeps the link up. Its config carries the link's address, the mode and the run root it reads
 * registrations from (run/<mod>/portal); the network program writes it, so the portal itself writes no
 * file. The portal forks into the background once its sockets are bound, so the runner returns when it is
 * ready, and a bind that fails is its exit status. */
int portal_start(const net_cfg_t *c, const net_addr_t *a, char *err, size_t n) {
    g_portal_ok = 0;
    char id[8];
    iface_id(a->ifname, id, sizeof id);
    if (!c->portal) return 0;
    char conf[NET_PATH_MAX], root[NET_PATH_MAX], cfgpath[NET_PATH_MAX], text[NET_CONF_MAX];
    sys_run_path(conf, sizeof conf, "network_portal.conf");
    sys_path(root, sizeof root, "%s", TG_PATH_RUN);
    net_config_path(cfgpath, sizeof cfgpath);
    int len = snprintf(text, sizeof text, "address=%s\nmode=%s\nport=%d\ndns=%d\nrun=%s\nconfig=%s\n", a->ip, c->mode == NET_AP ? "ap" : "join",
                       TG_NETWORK_PORTAL_PORT, c->mode == NET_AP ? PORTAL_DNS_PORT : 0, root, cfgpath);
    if (len < 0 || (size_t)len >= sizeof text) return net_fail(err, n, "the portal's settings do not fit");
    if (id[0]) {
        int extra = snprintf(text + len, sizeof text - (size_t)len, "id=%s\n", id);
        if (extra < 0 || (size_t)extra >= sizeof text - (size_t)len) return net_fail(err, n, "the portal's settings do not fit");
        len += extra;
    }
    if (sys_write_conf(conf, text, len, 0, err, n)) return -1;
    const char *argv[] = { TG_PATH_CURRENT "/" TG_NETWORK_PORTAL_BIN, conf, NULL };
    if (daemon_start("network_portal", argv, err, n)) return -1;
    snprintf(g_portal_ip, sizeof g_portal_ip, "%s", a->ip);
    g_portal_ok = 1;
    return 0;
}

/* 1 when the portal was started for this link */
int portal_running(void) { return g_portal_ok; }

/* 1 while the recorded portal process is there: what the state's portal= follows */
int portal_alive(void) { return daemon_alive("network_portal"); }

/* The holder's check, every poll: a portal that died, or that was started for an address the link no
 * longer has (a renewed DHCP lease), is started again for the current one, at most every 5 s. It is not part
 * of alive(): the link never depends on it. 1 when it was started now, -1 when that failed. */
int portal_keep(const net_cfg_t *c, const net_addr_t *a) {
    if (!c->portal || !a->ip[0]) return 0;
    int alive = portal_alive();
    if (alive && !strcmp(g_portal_ip, a->ip)) return 0;
    long long now = sys_ms();
    if (now < g_portal_try) return 0;
    g_portal_try = now + PORTAL_RETRY_MS;
    if (alive) daemon_stop("network_portal", TG_WIFI_DOWN_MS);
    g_portal_ok = 0;
    char err[160];
    if (portal_start(c, a, err, sizeof err)) {
        dprintf(2, "network: portal: %s\n", err);
        return -1;
    }
    return 1;
}

/* DJI's dji_network owns the radio while its Wi-Fi is on */
static int refuse_if_taken(char *err, size_t n) {
    static const char *const owners[] = { "hostapd", "wpa_supplicant" };
    for (size_t i = 0; i < sizeof owners / sizeof *owners; i++) {
        pid_t pid = proc_find(owners[i]);
        if (pid)
            return net_fail(err, n, "%s is already running (pid %d): DJI's Wi-Fi service owns the radio; turn the goggles' Wi-Fi off first (nothing was touched)",
                            owners[i], (int)pid);
    }
    return 0;
}

static int bring_up(const net_cfg_t *c, net_addr_t *a, char *err, size_t n) {
    if (iface_bring(a->ifname, sizeof a->ifname, err, n)) return -1;
    snprintf(g_if, sizeof g_if, "%s", a->ifname);
    g_used = 1;
    if (sys_sockets_prepare(err, n)) return -1;
    return c->mode == NET_AP ? ap_up(c, a, err, n) : join_up(c, a, err, n);
}

int wifi_up(const net_cfg_t *c, const volatile sig_atomic_t *stop, net_addr_t *a, char *err, size_t n) {
    if (err && n) err[0] = 0;
    memset(a, 0, sizeof *a);
    if (c->mode != NET_AP && c->mode != NET_JOIN) return net_fail(err, n, "not a Wi-Fi mode");
    if (net_cfg_check(c, err, n)) return NET_FAIL_SETTINGS;
    char dir[NET_PATH_MAX];
    sys_run_path(dir, sizeof dir, "");
    sys_mkdirs(dir, 0771);
    daemons_stop(TG_WIFI_DOWN_MS);
    if (refuse_if_taken(err, n)) return NET_FAIL_BUSY;
    sys_stop_on(stop);
    int rc = bring_up(c, a, err, n);
    sys_stop_on(NULL);
    if (rc) wifi_down();
    return rc;
}

/* Also what an earlier run left (our daemons, by pidfile); idempotent. The interface is reset only when this
 * run configured it, one of our daemons was running or a dead holder's state recorded it (wifi_adopt), and
 * never while a hostapd or wpa_supplicant that is not ours runs: DJI's Wi-Fi may hold it. */
void wifi_down(void) {
    int ours = daemons_stop(TG_WIFI_DOWN_MS);
    int mine = g_used || ours;
    if (mine && !proc_find("hostapd") && !proc_find("wpa_supplicant") && (g_if[0] || iface_find(g_if, sizeof g_if) == 0))
        iface_reset(g_if);
    static const char *const files[] = { "hostapd.conf", "wpa_supplicant.conf", "dnsmasq.conf", "dnsmasq.leases", "network_portal.conf",
                                         DHCP_LEASE_FILE };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        char p[NET_PATH_MAX];
        sys_run_path(p, sizeof p, files[i]);
        unlink(p);
    }
    g_used = 0;
    g_if[0] = 0;
    g_portal_ok = 0;
    g_portal_try = 0;
}

/* only a name this link could have used: a damaged state file names nothing else */
void wifi_adopt(const char *ifname) {
    if (iface_wifi(ifname)) {
        snprintf(g_if, sizeof g_if, "%s", ifname);
        g_used = 1;
    }
}

/* How long a join may stay disconnected (wpa_supplicant reassociating), or with a band unproven (no frequency
 * reported: it may have roamed out), before the link is lost: its DHCP lease and address outlive the access
 * point, and a link without it is no link. The same allowance as joining. */
static int reassoc_ms(void) {
#ifdef TG_WIFI_HOST_TEST
    const char *t = getenv("TG_WIFI_REASSOC_MS");
    if (t && *t) return atoi(t);
#endif
    return TG_WIFI_JOIN_ASSOC_MS;
}

/* ap needs dnsmasq as well: without it no client gets an address; join needs its DHCP lease */
int wifi_alive(const net_cfg_t *c, char *why, size_t n) {
    static long long lost_at, blind_at;
    if (!wifi_dry_run()) {
        const char *gone = c->mode == NET_AP ? (!daemon_alive("hostapd") ? "hostapd" : !daemon_alive("dnsmasq") ? "dnsmasq" : NULL)
                                             : !daemon_alive("wpa_supplicant") ? "wpa_supplicant" : NULL;
        if (gone) {
            snprintf(why, n, "%s is gone", gone);
            return 0;
        }
        if (c->mode == NET_JOIN && !join_keep()) {
            snprintf(why, n, "its DHCP lease ran out");
            return 0;
        }
    }
    if (c->mode != NET_JOIN || !g_if[0]) return 1;
    if (!join_associated(g_if)) {
        if (!lost_at) lost_at = sys_ms();
        if (sys_ms() - lost_at < reassoc_ms()) return 1;
        snprintf(why, n, "not connected to the network for %d s", reassoc_ms() / 1000);
        return 0;
    }
    lost_at = 0;
    if (c->band == BAND_AUTO) return 1;
    int lo, hi, mhz = join_freq(g_if, &lo, &hi);
    if (!mhz) {
        if (!blind_at) blind_at = sys_ms();
        if (sys_ms() - blind_at < reassoc_ms()) return 1;
        snprintf(why, n, "no frequency reported for %d s: band=%s cannot be checked", reassoc_ms() / 1000, band_name(c->band));
        return 0;
    }
    blind_at = 0;
    if (band_allows_span(c->band, mhz, hi)) return 1;
    char wide[64] = "";
    if (hi - lo > 20) snprintf(wide, sizeof wide, ", %d MHz wide: %d to %d MHz", hi - lo, lo, hi);
    snprintf(why, n, "moved to channel %d (%d MHz%s), outside band=%s", freq_chan(mhz), mhz, wide, band_name(c->band));
    return 0;
}
