// SPDX-License-Identifier: AGPL-3.0-or-later
/* The portal's bare Host/path rules (policy.h). No sockets here: the table is testable on its own. */
#include <ctype.h>
#include <string.h>

#include "policy.h"
#include "tg_contract.h"

static const char *const PROBE_NAMES[] = TG_WIFI_PORTAL_NAMES;
#define PROBE_COUNT (sizeof PROBE_NAMES / sizeof *PROBE_NAMES)

/* A Host header value without its port, lower-cased, without a trailing dot: "Captive.Apple.Com.:80" ->
 * "captive.apple.com". Anything that is not a host name or an address with an all-digit port (a slash, an
 * at sign, a blank) gives "" and so matches nothing. */
static size_t bare_host(const char *host, char *out, size_t n) {
    size_t len = 0;
    const char *p = host;
    out[0] = 0;
    for (; *p && *p != ':'; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_') || len + 1 >= n) {
            out[0] = 0;
            return 0;
        }
        out[len++] = (char)tolower(c);
    }
    if (*p == ':')
        for (p++; *p; p++)
            if (!isdigit((unsigned char)*p)) {
                out[0] = 0;
                return 0;
            }
    out[len] = 0;
    while (len && out[len - 1] == '.') out[--len] = 0;
    return len;
}

int portal_probe_name(const char *host) {
    char h[256];
    bare_host(host, h, sizeof h);
    for (size_t i = 0; i < PROBE_COUNT; i++)
        if (!strcmp(h, PROBE_NAMES[i])) return 1;
    return 0;
}

int portal_host_is_address(const char *host, const char *address) {
    char h[64], a[64];
    bare_host(host, h, sizeof h);
    bare_host(address, a, sizeof a);
    return *h && !strcmp(h, a);
}

int portal_apple_probe(const char *host, const char *agent) {
    char h[256];
    bare_host(host, h, sizeof h);
    if (!strcmp(h, "captive.apple.com")) return 1;
    return agent && strstr(agent, "CaptiveNetworkSupport") != NULL;
}

/* path without its query string: the table names paths only */
static void bare_path(const char *path, char *out, size_t n) {
    size_t len = strcspn(path, "?#");
    if (len >= n) len = n - 1;
    memcpy(out, path, len);
    out[len] = 0;
}

void portal_policy(const char *method, const char *host, const char *agent, const char *path,
                   const char *address, int released, int regs, portal_answer_t *out) {
    out->kind = PORTAL_ANSWER_NOT_FOUND;
    out->registration = 0;
    if (!method || strcmp(method, "GET")) {
        out->kind = PORTAL_ANSWER_METHOD;
        return;
    }
    if (!portal_host_is_address(host, address)) {
        /* Every probe and every stray request goes to the landing page. Never 204: a validated
         * Wi-Fi without a gateway would become the phone's default network and cut its internet. */
        out->kind = released && portal_apple_probe(host, agent) ? PORTAL_ANSWER_APPLE : PORTAL_ANSWER_REDIRECT;
        return;
    }
    char p[256];
    bare_path(path ? path : "/", p, sizeof p);
    if (!strcmp(p, "/release")) out->kind = PORTAL_ANSWER_RELEASE;
    else if (!strcmp(p, "/api/services")) out->kind = PORTAL_ANSWER_SERVICES;
    else if (!strcmp(p, "/")) out->kind = regs <= 0 ? PORTAL_ANSWER_LANDING : regs == 1 ? PORTAL_ANSWER_SERVICE : PORTAL_ANSWER_LIST;
    else out->kind = PORTAL_ANSWER_NOT_FOUND;
}
