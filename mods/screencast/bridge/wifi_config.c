// SPDX-License-Identifier: AGPL-3.0-or-later
/* The mod's config file (key=value lines; the first of a key wins) and what hostapd and wpa_supplicant
 * accept unescaped. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "tg_contract.h"
#include "wifi_internal.h"

#define DEFAULT_SSID "tinkerglass"
#define DEFAULT_PSK "tinkerglass"
#define DEFAULT_CHANNEL 6
#define DEFAULT_PORT 47800
#define DEFAULT_DISCOVERY_PORT 47801
#define CONFIG_MAX 8192

static int value(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *l = text; *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') {
            size_t len = strcspn(l + kl + 1, "\r\n");
            if (len >= n) len = n - 1;
            memcpy(out, l + kl + 1, len);
            out[len] = 0;
            return 1;
        }
        const char *nl = strchr(l, '\n');
        if (!nl) break;
        l = nl + 1;
    }
    return 0;
}

static int port_or(const char *s, int def) {
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    return !*s || *end || errno || v < 1 || v > 65535 ? def : (int)v;
}

static int channel_or(const char *s, int def) {
    char *end;
    long v = strtol(s, &end, 10);
    if (!*s || *end) return def;
    return v < TG_WIFI_CHANNEL_MIN ? TG_WIFI_CHANNEL_MIN : v > TG_WIFI_CHANNEL_MAX ? TG_WIFI_CHANNEL_MAX : (int)v;
}

static int flag_or(const char *s, int def) {
    if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "off")) return 0;
    if (!strcmp(s, "1") || !strcmp(s, "true") || !strcmp(s, "on")) return 1;
    return def;
}

void wifi_config(wifi_cfg_t *c) {
    memset(c, 0, sizeof *c);
    c->mode = WIFI_OFF;
    snprintf(c->ssid, sizeof c->ssid, "%s", DEFAULT_SSID);
    snprintf(c->psk, sizeof c->psk, "%s", DEFAULT_PSK);
    c->channel = DEFAULT_CHANNEL;
    c->port = DEFAULT_PORT;
    c->discovery = 1;
    c->discovery_port = DEFAULT_DISCOVERY_PORT;

    char path[WIFI_PATH_MAX], text[CONFIG_MAX], v[128];
    const char *env = getenv("TG_CONFIG_FILE");
    if (env && *env) snprintf(path, sizeof path, "%s", env);
    else sys_path(path, sizeof path, "%s/screencast.conf", TG_PATH_CONFIG);
    if (sys_read(path, text, sizeof text) < 0) return;
    if (value(text, "net", v, sizeof v)) c->mode = !strcmp(v, "ap") ? WIFI_AP : !strcmp(v, "join") ? WIFI_JOIN : WIFI_OFF;
    value(text, "wifi_ssid", c->ssid, sizeof c->ssid);
    value(text, "wifi_psk", c->psk, sizeof c->psk);
    if (value(text, "wifi_channel", v, sizeof v)) c->channel = channel_or(v, c->channel);
    if (value(text, "wifi_port", v, sizeof v)) c->port = port_or(v, c->port);
    if (value(text, "wifi_discovery", v, sizeof v)) c->discovery = flag_or(v, c->discovery);
    if (value(text, "wifi_discovery_port", v, sizeof v)) c->discovery_port = port_or(v, c->discovery_port);
}

static int bad_text(const char *s, int ascii) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7f || *p == '"' || *p == '\\' || (ascii && *p > 0x7e)) return 1;
    return 0;
}

int wifi_cfg_check(const wifi_cfg_t *c, char *err, size_t n) {
    size_t sl = strlen(c->ssid), pl = strlen(c->psk);
    if (sl < 1 || sl > TG_WIFI_SSID_MAX) return wifi_fail(err, n, "wifi_ssid must be 1 to %d bytes", TG_WIFI_SSID_MAX);
    if (bad_text(c->ssid, 0)) return wifi_fail(err, n, "wifi_ssid cannot contain quotes, backslashes or control characters");
    if (pl && (pl < TG_WIFI_PSK_MIN || pl > TG_WIFI_PSK_MAX))
        return wifi_fail(err, n, "wifi_psk must be empty (open network) or %d to %d characters", TG_WIFI_PSK_MIN, TG_WIFI_PSK_MAX);
    if (bad_text(c->psk, 1)) return wifi_fail(err, n, "wifi_psk cannot contain quotes, backslashes, control or non-ASCII characters");
    if (c->mode == WIFI_AP && (c->channel < TG_WIFI_CHANNEL_MIN || c->channel > TG_WIFI_CHANNEL_MAX))
        return wifi_fail(err, n, "wifi_channel must be %d to %d", TG_WIFI_CHANNEL_MIN, TG_WIFI_CHANNEL_MAX);
    return 0;
}
