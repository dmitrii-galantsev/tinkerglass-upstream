// SPDX-License-Identifier: AGPL-3.0-or-later
/* The portal's goggle GUI, its PIN-guarded API and the bounded actions behind it. */
#ifndef TG_CONTROL_H
#define TG_CONTROL_H

#include <arpa/inet.h>
#include <stddef.h>

#include "devices.h"
#include "portal.h"
#include "tg_contract.h"
#include "tg_network_contract.h"

#define CONTROL_BODY_MAX 65536
#define CONTROL_TOKEN_LEN 32

typedef struct {
    char token[CONTROL_TOKEN_LEN + 1];
    struct in_addr peer;
    long long expires;
    int hosted;                     /* the origin scope is fixed at login, for session tokens too */
} control_session_t;

typedef struct {
    struct in_addr peer;
    int fails;
    long long until;
} control_attempt_t;

typedef struct {
    control_session_t sessions[TG_NETWORK_CONTROL_SESSIONS_MAX];
    int nsessions;
    control_attempt_t attempts[TG_NETWORK_CONTROL_ATTEMPTS_MAX];
    int nattempts, next_attempt;
    device_store_t devices;
    /* what the request being answered proved, for its handler and for the cookie renewal after it */
    int cur_kind;                       /* 0 nobody, 1 a PIN session, 2 a remembered browser */
    char cur_id[DEVICE_ID_LEN + 1];
    char cur_token[DEVICE_TOKEN_LEN + 1]; /* only the credential that authenticated this request */
    char renew[DEVICE_TOKEN_LEN + 1];   /* a remembered browser whose cookie should live on */
    int auth_unavailable;               /* a presented remembered token could not be checked, not proven absent */
    char revoke_retry_hash[65];         /* SHA-256 of the credential that authorized the last revoke=all */
    int revoke_retry_valid;             /* RAM only: acknowledge that same retry after a tick completes it */
    int revoke_retry_kind;
    struct in_addr revoke_retry_peer;   /* PIN-session retries keep their original client-address binding */
    unsigned long long revoke_retry_epoch;
    long long revoke_retry_expires_ms;  /* fixed from authorization; logins and retries do not extend it */
    /* Time for remembered browsers: once the wall clock is trusted, seconds follow CLOCK_MONOTONIC from then on */
    int anchored;
    long long anchor_wall_s, anchor_mono_ms;
    /* the PIN this process saw last, so a change of it is a change and not a restart */
    char last_pin[16];
    int pin_known;
    /* the PIN the open PIN sessions were made under: they slide while used, so a PIN change has to end them */
    char session_pin[16];
    int session_pin_known;
} control_state_t;

typedef struct {
    const char *method, *target, *origin, *cookie, *control_header, *token_header;
    int hosted;
    const char *body;
    size_t body_len;
    long long declared_length;
    struct in_addr peer;
    const portal_opts_t *o;
} control_request_t;

typedef struct {
    const char *status;
    const char *type;
    char extra[512];
    char body[CONTROL_BODY_MAX];
    size_t len;
} control_reply_t;

void control_init(control_state_t *s);
/* Called by the portal several times a second: notices a PIN change before the next request does. */
void control_tick(control_state_t *s, const portal_opts_t *o);
void control_handle(control_state_t *s, const control_request_t *req, control_reply_t *out);
/* One EV_KEY tap with SYN_REPORT, as tg dev key writes it. 0 or -1. */
int control_press_key(const portal_opts_t *o, const char *name);

#endif
