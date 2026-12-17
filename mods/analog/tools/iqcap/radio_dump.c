// SPDX-License-Identifier: AGPL-3.0-or-later
/* The mod's radio code with one more call: reading the radio's memory needs radio.c's own static state, so it is
 * compiled together with it here instead of changing the mod. */
#include "radio.c"

/* [addr, addr + len) of the radio's memory, not while streaming; len up to 1 MiB (the hook's READ_MAX) */
int radio_dump(uint32_t addr, uint32_t len, uint8_t *dst) {
    const req_t q = { MAGIC, CMD_READ, { addr, len, 0, 0 } };
    uint8_t b[1024]; rsp_t r;
    if (bulk(R.ep_out, (void *)&q, sizeof q, 1000) != (int)sizeof q) return -1;
    if (bulk(R.ep_in, b, sizeof b, 3000) != (int)sizeof r) return -1;
    memcpy(&r, b, sizeof r);
    if (r.magic != MAGIC || r.cmd != CMD_READ || r.len != len) return -1;
    for (uint32_t got = 0; got < len;) {
        int n = bulk(R.ep_in, dst + got, len - got, 3000);
        if (n <= 0) return -1;
        got += (uint32_t)n;
    }
    bulk(R.ep_in, b, sizeof b, 100);    /* the zero-length packet that ends a transfer of whole packets */
    return 0;
}
