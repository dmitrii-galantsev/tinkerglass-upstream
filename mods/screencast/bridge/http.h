// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * http.c — the Screen Cast bridge's read-only HTTP listener on the network link's address
 * (HANDOFF-20261209.md, "Screen Cast for many viewers", section 2). It answers the viewer page, the
 * two status endpoints and the stream itself (wire records, or raw Annex B), and it registers the
 * listener in run/screencast/portal while it is bound.
 *
 * Every answer is fixed text, a number or an asset read from the mod: nothing a client sent is
 * echoed except a CORS Origin that matched the rule, and no client string reaches the JSON.
 */
#ifndef TG_SCREENCAST_HTTP_H
#define TG_SCREENCAST_HTTP_H

#include <stddef.h>

/* the bridge config key of the port (mod.json `config.http_port`) */
#define TG_HTTP_CONF_KEY "http_port"
/* mod.json `version`: the status endpoint reports it and the contract has no key for it */
#define TG_HTTP_APP_VERSION "0.5.0"

/* Register the HTTP listener on ip (the link's address) and write run/screencast/portal while it
 * is bound. 0, or -1 with the reason in why. bridge_listen logs its own bind failure. */
int http_serve(const char *ip, char *why, size_t n);
/* Remove the portal entry; the listener itself goes with the link (bridge_listen). */
void http_stop(void);
/* The bridge's conn_fn: one HTTP connection on fd; it closes fd. */
void http_conn(int fd, const char *peer);

#endif
