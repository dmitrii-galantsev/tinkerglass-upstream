// SPDX-License-Identifier: AGPL-3.0-or-later
/* The portal's goggle GUI, its PIN-guarded API and the bounded actions behind it. */
#ifndef TG_CONTROL_H
#define TG_CONTROL_H

#include <arpa/inet.h>
#include <stddef.h>

#include "portal.h"
#include "fox.h"
#include "tg_contract.h"
#include "tg_network_contract.h"

#define CONTROL_BODY_MAX 65536
#define CONTROL_TOKEN_LEN 32

typedef struct {
    char token[CONTROL_TOKEN_LEN + 1];
    struct in_addr peer;
    long long expires;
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
    fox_state_t fox;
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
void control_handle(control_state_t *s, const control_request_t *req, control_reply_t *out);
/* Idle expiry of the Fox Hunt UI state request (called from the portal poll loop). */
void control_tick(control_state_t *s, const portal_opts_t *o, long long now);
/* One EV_KEY tap with SYN_REPORT, as tg dev key writes it. 0 or -1. */
int control_press_key(const portal_opts_t *o, const char *name);

#endif
