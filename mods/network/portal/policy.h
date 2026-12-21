// SPDX-License-Identifier: AGPL-3.0-or-later
/* The captive portal's answer table, as a pure function (section 3 of the Screen Cast plan). */
#ifndef TG_PORTAL_POLICY_H
#define TG_PORTAL_POLICY_H

#include <stddef.h>

typedef enum {
    PORTAL_ANSWER_APPLE,     /* 200, Apple's Success page (the client was released) */
    PORTAL_ANSWER_REDIRECT,  /* 302 to http://<address>/ (any probe or stray Host) */
    PORTAL_ANSWER_GUI,       /* 302 to http://<address>/gui (the link's own root) */
    PORTAL_ANSWER_SERVICES,  /* 200, /api/services JSON */
    PORTAL_ANSWER_PREFLIGHT, /* 200, CORS preflight for /api/services (including local network access) */
    PORTAL_ANSWER_RELEASE,   /* 204, the client's address is released */
    PORTAL_ANSWER_NOT_FOUND, /* 404 */
    PORTAL_ANSWER_METHOD,
    PORTAL_ANSWER_CONTROL_PAGE, /* 200, /control, /gui, their manifest and icons */
    PORTAL_ANSWER_CONTROL_API,  /* /control/api/... */
} portal_kind_t;

typedef struct {
    portal_kind_t kind;
    int registration;        /* unused; kept for the table driver's fixed line shape */
} portal_answer_t;

/* 1 when host (any case, an optional :port) is one of wifi.portal_names. */
int portal_probe_name(const char *host);

/* 1 for Apple's captive probe: its host name, or the agent CaptiveNetworkSupport. */
int portal_apple_probe(const char *host, const char *agent);

/* 1 when host is the link's own address (an optional :port is ignored). */
int portal_host_is_address(const char *host, const char *address);

/* 1 when host (any case, optional port) is the link's mDNS name. */
int portal_host_is_mdns(const char *host);

/* The answer for one request; pure. released: this client called /release; regs: live registrations. */
void portal_policy(const char *method, const char *host, const char *agent, const char *path,
                   const char *address, int released, int regs, portal_answer_t *out);

#endif
