// SPDX-License-Identifier: AGPL-3.0-or-later
/* ap: hostapd serves the hotspot, dnsmasq hands out addresses (no gateway, no DNS). */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>

#include "net_internal.h"
#include "tg_captive.h"
#include "tg_contract.h"
#include "tg_network_contract.h"

#define DNSMASQ_WAIT_MS 2000

/* The automatic 2.4 GHz channel. The rule was measured with a Screen Cast beside a home network 40 MHz wide (primary
 * channel 3, second half 7): on 3 or 7 itself the two take turns (28 and 27 Mbit/s); on a channel that only overlaps
 * the primary neither hears the other's frames, and both lose them (4 on 1, 13 on 6). */
#define SCAN_MS 5000
#define PICK_MAX 11             /* 12 and 13 are not allowed everywhere */
#define FAINT_DBM (-85)         /* weaker than this, a network neither disturbs a link in the same room nor holds it up */

/* The strongest network of each primary channel (one access point often has several names), and the strongest of those
 * 40 MHz wide whose other half is 4 channels below, above */
typedef struct { int dbm, half[2]; } wifi_heard_t[TG_WIFI_CHANNEL_MAX + 1];

static void hear_nothing(wifi_heard_t on) {
    for (int i = 0; i <= TG_WIFI_CHANNEL_MAX; i++) on[i].dbm = on[i].half[0] = on[i].half[1] = FAINT_DBM;
}

/* second: where the other half is, -4, 4 or 0 */
static void hear(wifi_heard_t on, int ch, int second, int dbm) {
    if (ch < 1 || ch > TG_WIFI_CHANNEL_MAX) return;
    if (dbm > on[ch].dbm) on[ch].dbm = dbm;
    if (second && dbm > on[ch].half[second > 0]) on[ch].half[second > 0] = dbm;
}

/* The network whose lines `iw scan` is printing. It prints every information element of each, some kilobytes in all, so
 * only what the rule needs is kept, as it comes. */
typedef struct { wifi_heard_t on; int ch, second; double dbm; } wifi_scan_t;

static void scan_next(wifi_scan_t *s) {
    hear(s->on, s->ch, s->second, (int)s->dbm);
    s->ch = s->second = 0;
    s->dbm = FAINT_DBM;
}

static void scan_line(void *ctx, const char *l) {
    wifi_scan_t *s = ctx;
    int freq;
    if (!strncmp(l, "BSS ", 4)) scan_next(s);
    if (sscanf(l, " freq: %d", &freq) == 1) s->ch = freq_chan(freq);
    sscanf(l, " signal: %lf", &s->dbm);
    l += strspn(l, "\t *");
    if (!strncmp(l, "secondary channel offset: above", 31)) s->second = 4;
    if (!strncmp(l, "secondary channel offset: below", 31)) s->second = -4;
}

/* A sender `apart` channels away: on the same channel the two take turns; on the three beside it they only disturb each
 * other, the nearest most. Four apart is 20 MHz, a channel's whole width. */
static int disturbs(int apart) {
    if (apart == 0) return 1;
    return apart < 4 ? 4 - apart : 0;
}

static int channel_cost(const wifi_heard_t on, int ch) {
    int cost = 0;
    for (int i = 1; i <= TG_WIFI_CHANNEL_MAX; i++) {
        const int strength = on[i].dbm - FAINT_DBM;
        cost += 4 * strength * disturbs(abs(ch - i));
        cost += (on[i].half[0] - FAINT_DBM) * disturbs(abs(ch - (i - 4)));
        cost += (on[i].half[1] - FAINT_DBM) * disturbs(abs(ch - (i + 4)));
    }
    return cost;
}

/* DJI's 2.4 GHz module for its remotes, which no scan shows: it hops at 2460 to 2472 MHz (its log, measured), with or
 * without a remote, and on 11 4 of 16 first joins failed. While its service runs it counts as a strong network on 12. */
#define MODULE_CHANNEL 12
#define MODULE_DBM (-30)
static int dji_module_on(void) {
    const char *argv[] = { TG_WIFI_GETPROP, TG_WIFI_GFSK_SERVICE, NULL };
    char v[64] = "";
    return sys_run_stoppable(argv, 1000, v, sizeof v) || strncmp(v, "stopped", 7);
}

/* Before hostapd: this driver finds nothing while it is an access point. Of equal channels the first here. */
static int ap_channel(const char *ifname) {
    static const int channels[PICK_MAX] = { 1, 6, 11, 2, 3, 4, 5, 7, 8, 9, 10 };
    wifi_scan_t scan = { .dbm = FAINT_DBM };
    const char *argv[32] = { TG_WIFI_IW, "dev", ifname, "scan", "freq" };
    char freqs[TG_WIFI_CHANNEL_MAX][8], err[160], costs[160] = "";
    hear_nothing(scan.on);
    for (int i = 0; i < TG_WIFI_CHANNEL_MAX; i++) {
        snprintf(freqs[i], sizeof freqs[i], "%d", chan_freq(i + 1));
        argv[5 + i] = freqs[i];
    }
    const int scanned = !iface_up(ifname, err, sizeof err) && !sys_run_lines(argv, SCAN_MS, scan_line, &scan);
    if (scanned) scan_next(&scan);
    else hear_nothing(scan.on);
    const int module = dji_module_on();
    if (module) hear(scan.on, MODULE_CHANNEL, 0, MODULE_DBM);
    int best = channels[0];
    for (int i = 0; i < PICK_MAX; i++) {
        const int cost = channel_cost(scan.on, channels[i]);
        const size_t len = strlen(costs);
        snprintf(costs + len, sizeof costs - len, " %d:%d", channels[i], cost);
        if (cost < channel_cost(scan.on, best)) best = channels[i];
    }
    net_log("wifi hotspot: channel %d, the least disturbed (%s, DJI's 2.4 GHz module %s;%s)", best,
            scanned ? "scanned" : "the scan failed", module ? "on" : "silent", costs);
    return best;
}

/* hostapd refuses a 5 GHz channel in the world regulatory domain the driver starts in; a country lifts that */
static int hostapd_conf(char *buf, size_t n, const char *ifname, const char *sock, const net_cfg_t *c) {
    const char *wpa = *c->psk ? "wpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\nwpa_passphrase=" : "";
    char five[48] = "";
    if (c->channel > 14) snprintf(five, sizeof five, "country_code=%s\nieee80211d=1\n", c->country);
    return snprintf(buf, n,
                    "interface=%s\ndriver=nl80211\nctrl_interface=%s\nssid=%s\nhw_mode=%s\nchannel=%d\n%s"
                    "ieee80211n=1\nwmm_enabled=1\nauth_algs=1\n%s%s%s",
                    ifname, sock, c->ssid, *five ? "a" : "g", c->channel, five, wpa, c->psk,
                    *c->psk ? "\n" : "");
}

static int start_hostapd(const net_cfg_t *c, const char *ifname, const char *sock, char *err, size_t n) {
    char conf[NET_PATH_MAX], text[NET_CONF_MAX];
    sys_run_path(conf, sizeof conf, "hostapd.conf");
    if (sys_write_conf(conf, text, hostapd_conf(text, sizeof text, ifname, sock, c), 1, err, n)) return -1;
    if (iface_flush(ifname, err, n)) return -1;
    const char *argv[] = { TG_WIFI_HOSTAPD, "-B", conf, NULL };
    return daemon_start("hostapd", argv, err, n);
}

/* state=ENABLED at the start of a line (the ssid[0]= line may hold any text); when hostapd_cli never answers,
 * carry on */
static int wait_enabled(const char *ifname, const char *sock, char *err, size_t n) {
    char st[512], state[64] = "no state";
    const char *argv[] = { TG_WIFI_HOSTAPD_CLI, "-p", sock, "-s", sock, "-i", ifname, "status", NULL };
    long long end = sys_ms() + TG_WIFI_AP_WAIT_MS;
    int answered = 0;
    for (;;) {
        if (sys_run(argv, 1000, st, sizeof st) == 0) {
            char v[48];
            answered = 1;
            if (cfg_value(st, "state", v, sizeof v)) {
                if (!strcmp(v, "ENABLED")) return 0;
                snprintf(state, sizeof state, "state=%s", v);
            }
        }
        if (!daemon_alive("hostapd"))
            return net_fail(err, n, "hostapd exited right after starting (its log: logcat -s hostapd)");
        if (sys_ms() >= end)
            return answered ? net_fail(err, n, "hostapd did not reach ENABLED within %d s (%s)", TG_WIFI_AP_WAIT_MS / 1000, state) : 0;
        if (sys_nap(250)) return net_fail(err, n, "interrupted");
    }
}

static int set_address(const char *ifname, char *err, size_t n) {
    char cidr[32];
    snprintf(cidr, sizeof cidr, "%s/%d", TG_WIFI_AP_ADDRESS, TG_WIFI_AP_PREFIX);
    return iface_flush(ifname, err, n) || iface_add(ifname, cidr, err, n) || iface_up(ifname, err, n) ? -1 : 0;
}

static int g_captive;                   /* the running dnsmasq names the goggles as gateway and DNS */

static int captive_held(void) {
    char p[NET_PATH_MAX];
    sys_run_path(p, sizeof p, TG_NETWORK_CAPTIVE);
    return tg_captive_held(p);
}

static int start_dnsmasq(const char *ifname, char *err, size_t n) {
    char conf[NET_PATH_MAX], leases[NET_PATH_MAX], pid[NET_PATH_MAX], text[NET_CONF_MAX];
    sys_run_path(conf, sizeof conf, "dnsmasq.conf");
    sys_run_path(leases, sizeof leases, "dnsmasq.leases");
    daemon_pidfile(pid, sizeof pid, "dnsmasq");
    g_captive = captive_held();
    const char *self = g_captive ? "," TG_WIFI_AP_ADDRESS : "";
    int len = snprintf(text, sizeof text,
                       "interface=%s\nbind-interfaces\nport=0\nuser=root\ndhcp-authoritative\nno-resolv\nno-hosts\n"
                       "dhcp-range=%s,%s,%s,%s\ndhcp-option=3%s\ndhcp-option=6%s\ndhcp-leasefile=%s\npid-file=%s\n",
                       ifname, TG_WIFI_DHCP_FIRST, TG_WIFI_DHCP_LAST, TG_WIFI_AP_NETMASK, g_captive ? TG_WIFI_DHCP_LEASE_PAGE : TG_WIFI_DHCP_LEASE, self, self, leases, pid);
    if (sys_write_conf(conf, text, len, 0, err, n)) return -1;
    const char *argv[] = { TG_WIFI_DNSMASQ, "-C", conf, NULL };
    return daemon_start("dnsmasq", argv, err, n);
}

/* what the host test cannot see: hostapd and dnsmasq stay up, the address is there */
static int check_running(const char *ifname, char *err, size_t n) {
    long long end = sys_ms() + DNSMASQ_WAIT_MS;
    while (!daemon_alive("dnsmasq")) {
        if (sys_ms() >= end) return net_fail(err, n, "dnsmasq is not running after start");
        if (sys_nap(100)) return net_fail(err, n, "interrupted");
    }
    if (!daemon_alive("hostapd")) return net_fail(err, n, "hostapd exited during setup (its log: logcat -s hostapd)");
    char got[INET_ADDRSTRLEN];
    if (iface_addr(ifname, got, sizeof got) < 0 || strcmp(got, TG_WIFI_AP_ADDRESS))
        return net_fail(err, n, "%s does not have %s after setup", ifname, TG_WIFI_AP_ADDRESS);
    return 0;
}

/* A welcome page came or went (tg_captive.h): new leases say so. The lease file stays, so nobody's address changes. */
void ap_keep(const char *ifname) {
    if (captive_held() == g_captive) return;
    char err[160];
    daemon_stop("dnsmasq", TG_WIFI_DOWN_MS);
    if (start_dnsmasq(ifname, err, sizeof err) || (!wifi_dry_run() && check_running(ifname, err, sizeof err))) net_log("wifi hotspot: dnsmasq: %s", err);
    else net_log("wifi hotspot: %s", g_captive ? "a mod has a welcome page, new leases lead to it" : "no welcome page any more");
}

int ap_up(const net_cfg_t *c, net_addr_t *a, char *err, size_t n) {
    const char *ifname = a->ifname;
    char sock[NET_PATH_MAX];
    net_cfg_t run = *c;
    sys_sockets_dir(sock, sizeof sock);
    if (!run.channel) run.channel = ap_channel(ifname);
    if (start_hostapd(&run, ifname, sock, err, n) || wait_enabled(ifname, sock, err, n) || set_address(ifname, err, n) ||
        start_dnsmasq(ifname, err, n) || (!wifi_dry_run() && check_running(ifname, err, n)))
        return -1;
    snprintf(a->ip, sizeof a->ip, "%s", TG_WIFI_AP_ADDRESS);
    return 0;
}
