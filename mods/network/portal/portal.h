// SPDX-License-Identifier: AGPL-3.0-or-later
/* network_portal's entry point, for its host-test driver. */
#ifndef TG_PORTAL_H
#define TG_PORTAL_H

#include <arpa/inet.h>

typedef struct {
    char address[INET_ADDRSTRLEN];
    int http_port;                  /* 0: no HTTP listener */
    int dns_port;                   /* 0: no DNS listener (join mode, or off) */
    int mdns_port;                  /* 0: no mDNS listener; 5353 on the link normally */
    int mode_ap;
    char id[17];                    /* short device id for this goggles on a shared network */
    char hostname[64];              /* tinkerglass-<id>.local, or the legacy name without an id */
    char run[256];                  /* the run root: run/<mod>/portal and control requests */
    char root[64];                  /* prefix for /proc lookups (host tests); "" on the goggles */
    char config[256];               /* network.conf: the control PIN and the config dir */
    char menu[256];                 /* the installed menu file: apps the GUI may launch */
    char input_dir[128];            /* /dev/input: the key events the GUI writes */
    char settings[256];             /* the installed settings schema for the GUI */
    char system_log[256];           /* /blackbox/system/system.log: the battery reading */
    char gui[256];                  /* the built GUI page */
    char data[256];                 /* this mod's data dir: the remembered browsers' file */
    char index[256];                /* the running version's index: the version the GUI reports */
    long long session_ms;           /* host tests: idle lifetime of a PIN session; 0 is the contract's */
    long long touch_s;              /* host tests: least gap between renewals of a remembered browser; 0 is the contract's */
    int detach;                     /* fork into the background once the sockets are bound */
} portal_opts_t;

/* Serves until SIGTERM/SIGINT; -1 when a requested socket could not be bound. */
int portal_run(const portal_opts_t *o);

#endif
