// SPDX-License-Identifier: AGPL-3.0-or-later
/* network_portal's entry point, for its host-test driver. */
#ifndef TG_PORTAL_H
#define TG_PORTAL_H

#include <arpa/inet.h>

typedef struct {
    char address[INET_ADDRSTRLEN];
    int http_port;                  /* 0: no HTTP listener */
    int dns_port;                   /* 0: no DNS listener (join mode, or off) */
    int mode_ap;
    char run[256];                  /* the run root: run/<mod>/portal */
    char root[64];                  /* prefix for /proc lookups (host tests); "" on the goggles */
    int detach;                     /* fork into the background once the sockets are bound */
} portal_opts_t;

/* Serves until SIGTERM/SIGINT; -1 when a requested socket could not be bound. */
int portal_run(const portal_opts_t *o);

#endif
