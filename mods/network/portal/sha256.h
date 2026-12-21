// SPDX-License-Identifier: AGPL-3.0-or-later
/* SHA-256 for the remembered browsers' token hashes (RFC 6234). */
#ifndef TG_PORTAL_SHA256_H
#define TG_PORTAL_SHA256_H

#include <stddef.h>

/* out: 64 lowercase hex digits and a NUL */
void sha256_hex(const void *data, size_t len, char out[65]);

#endif
