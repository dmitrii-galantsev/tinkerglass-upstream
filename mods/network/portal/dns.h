// SPDX-License-Identifier: AGPL-3.0-or-later
/* The portal's DNS answers (dns.c): pure packet in, packet out. */
#ifndef TG_PORTAL_DNS_H
#define TG_PORTAL_DNS_H

#include <stddef.h>

/* One query packet in; 1 with the reply in out/outlen, 0 when the packet is dropped (truncated,
 * malformed, a compression loop, or a query the portal does not answer). */
int dns_handle(const unsigned char *in, size_t n, const unsigned char ip[4], unsigned char *out, size_t cap, size_t *outlen);

#endif
