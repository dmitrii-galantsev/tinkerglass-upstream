// SPDX-License-Identifier: AGPL-3.0-or-later
/* The portal's mDNS answer for the link's hostname (TG_NETWORK_PORTAL_MDNS_NAME): one A record. */
#ifndef TG_PORTAL_MDNS_H
#define TG_PORTAL_MDNS_H

#include <stddef.h>

/* 1 and the response bytes when the query asks for the hostname's A record, else 0.
 * unicast: send the reply to the querier's address (QU bit or a legacy query from a non-5353 port);
 * legacy: a non-5353 source port: the reply repeats the query ID and uses a short TTL (RFC 6762 6.7).
 * mdns_handle answers for TG_NETWORK_PORTAL_MDNS_NAME; mdns_handle_name answers for any hostname. */
int mdns_handle(const unsigned char *in, size_t n, const unsigned char ip[4],
                unsigned char *out, size_t cap, size_t *olen, int *unicast, int legacy);
int mdns_handle_name(const unsigned char *in, size_t n, const unsigned char ip[4], const char *hostname,
                     unsigned char *out, size_t cap, size_t *olen, int *unicast, int legacy);

#endif
