// SPDX-License-Identifier: AGPL-3.0-or-later
/* The portal's mDNS answer for the link's hostname (TG_NETWORK_PORTAL_MDNS_NAME): one A record.
 * Names in questions may be compressed: Avahi sends A and AAAA in one packet, the second name a
 * pointer to the first. Malformed packets, pointers forward or into the header, and loops get no answer. */
#include <stddef.h>
#include <string.h>
#include <strings.h>

#include "mdns.h"
#include "tg_network_contract.h"

#define MDNS_TTL 120
#define MDNS_MAX_JUMPS 16
#define MDNS_TYPE_A 1
#define MDNS_TYPE_ANY 255
#define MDNS_CLASS_IN 1
#define MDNS_CLASS_CACHE_FLUSH 0x8000

/* Decode the name at off, lower-cased without its trailing dot; *next is the offset after it in the
 * packet (after a pointer's two bytes, not after the name it points to). Pointers must go backward
 * past the header and the jump count is bounded, so a loop ends. 0 when it does not parse. */
static int decode_name(const unsigned char *msg, size_t n, size_t off, char *name, size_t cap, size_t *next) {
    size_t nl = 0, p = off, jumps = 0;
    int jumped = 0;
    for (;;) {
        if (p >= n) return 0;
        unsigned c = msg[p];
        if ((c & 0xc0) == 0xc0) {
            if (p + 1 >= n || ++jumps > MDNS_MAX_JUMPS) return 0;
            size_t to = ((size_t)(c & 0x3f) << 8) | msg[p + 1];
            if (to < 12 || to >= p) return 0;
            if (!jumped) *next = p + 2;
            jumped = 1;
            p = to;
            continue;
        }
        if (c & 0xc0) return 0;
        p++;
        if (c == 0) {
            if (!jumped) *next = p;
            break;
        }
        if (c > 63 || p + c > n) return 0;
        if (nl) {
            if (nl + 1 >= cap) return 0;
            name[nl++] = '.';
        }
        if (nl + c >= cap) return 0;
        for (size_t i = 0; i < c; i++) {
            unsigned char ch = msg[p + i];
            if (ch == 0 || ch == '.') return 0;
            name[nl++] = ch >= 'A' && ch <= 'Z' ? (char)(ch + ('a' - 'A')) : (char)ch;
        }
        p += c;
    }
    if (nl >= cap) return 0;
    name[nl] = 0;
    return 1;
}

static size_t encode_name(unsigned char *out, size_t cap, const char *hostname) {
    const char *s = hostname;
    size_t at = 0;
    while (*s) {
        const char *dot = strchr(s, '.');
        size_t len = dot ? (size_t)(dot - s) : strlen(s);
        if (!len || len > 63 || at + 1 + len + 1 > cap) return 0;
        out[at++] = (unsigned char)len;
        memcpy(out + at, s, len);
        at += len;
        if (!dot) break;
        s = dot + 1;
    }
    if (at + 1 > cap) return 0;
    out[at++] = 0;
    return at;
}

int mdns_handle_name(const unsigned char *in, size_t n, const unsigned char ip[4], const char *hostname,
                     unsigned char *out, size_t cap, size_t *olen, int *unicast, int legacy) {
    if (!in || !out || !ip || !olen || !unicast || !hostname || !*hostname || n < 12) return 0;
    if (in[2] & 0x80) return 0;
    if ((in[2] & 0x78) != 0) return 0;
    unsigned qd = ((unsigned)in[4] << 8) | in[5];
    if (!qd || qd > 16) return 0;
    size_t off = 12;
    int found = 0, uni = 0;
    for (unsigned i = 0; i < qd; i++) {
        char name[128];
        size_t next = 0;
        if (!decode_name(in, n, off, name, sizeof name, &next) || next + 4 > n) return 0;
        unsigned qtype = ((unsigned)in[next] << 8) | in[next + 1];
        unsigned qclass = ((unsigned)in[next + 2] << 8) | in[next + 3];
        off = next + 4;
        if (!found && !strcasecmp(name, hostname) &&
            (qtype == MDNS_TYPE_A || qtype == MDNS_TYPE_ANY) &&
            (qclass & 0x7fff) == MDNS_CLASS_IN) {
            found = 1;
            uni = (qclass & MDNS_CLASS_CACHE_FLUSH) != 0;
        }
    }
    if (!found || cap < 12) return 0;
    memset(out, 0, 12);
    if (legacy) {
        out[0] = in[0];
        out[1] = in[1];
        out[5] = 1;
    }
    out[2] = 0x84;
    out[3] = 0x00;
    out[7] = 1;
    size_t at = 12;
    size_t nl = encode_name(out + at, cap - at, hostname);
    if (!nl) return 0;
    at += nl;
    if (legacy) {
        if (at + 4 > cap) return 0;
        out[at++] = 0;
        out[at++] = MDNS_TYPE_A;
        out[at++] = 0;
        out[at++] = MDNS_CLASS_IN;
    }
    size_t need = (legacy ? 2 : 0) + 2 + 2 + 4 + 2 + 4;
    if (at + need > cap) return 0;
    if (legacy) {
        out[at++] = 0xc0;
        out[at++] = 0x0c;
    }
    out[at++] = 0;
    out[at++] = MDNS_TYPE_A;
    unsigned cls = MDNS_CLASS_IN | (legacy ? 0 : MDNS_CLASS_CACHE_FLUSH);
    out[at++] = (unsigned char)(cls >> 8);
    out[at++] = (unsigned char)(cls & 0xff);
    out[at++] = 0;
    out[at++] = 0;
    out[at++] = 0;
    out[at++] = (unsigned char)(legacy ? 10 : MDNS_TTL);
    out[at++] = 0;
    out[at++] = 4;
    memcpy(out + at, ip, 4);
    at += 4;
    *olen = at;
    *unicast = uni || legacy;
    return 1;
}

int mdns_handle(const unsigned char *in, size_t n, const unsigned char ip[4],
                unsigned char *out, size_t cap, size_t *olen, int *unicast, int legacy) {
    return mdns_handle_name(in, n, ip, TG_NETWORK_PORTAL_MDNS_NAME, out, cap, olen, unicast, legacy);
}
