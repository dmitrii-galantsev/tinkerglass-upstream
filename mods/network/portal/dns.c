// SPDX-License-Identifier: AGPL-3.0-or-later
/* DNS answers: A for wifi.portal_names, an empty answer for their AAAA, REFUSED for everything else,
 * and no reply at all to a packet that does not parse. Plan section 3. */
#include <ctype.h>
#include <string.h>

#include "dns.h"
#include "policy.h"

#define DNS_HEADER 12
#define DNS_MAX_NAME 255
#define DNS_MAX_JUMPS 16
#define TYPE_A 1
#define TYPE_AAAA 28
#define CLASS_IN 1
#define RCODE_NOERROR 0
#define RCODE_REFUSED 5

/* A name at *off, lower-cased without its trailing dot. Advances *off past it in the packet (compression
 * pointers are followed for their bytes but never advanced to). 0 when it does not parse. */
static int read_name(const unsigned char *in, size_t n, size_t *off, char *out, size_t cap) {
    size_t at = *off, jumps = 0;
    int jumped = 0;
    char buf[DNS_MAX_NAME + 1];
    size_t blen = 0;
    for (;;) {
        if (at >= n) return 0;
        unsigned char len = in[at];
        if ((len & 0xc0) == 0xc0) {
            if (at + 1 >= n || ++jumps > DNS_MAX_JUMPS) return 0;
            size_t to = ((size_t)(len & 0x3f) << 8) | in[at + 1];
            if (to >= at || to < DNS_HEADER) return 0;     /* a pointer goes back into the question, never forward: that stops a loop */
            if (!jumped) *off = at + 2;
            jumped = 1;
            at = to;
            continue;
        }
        if (len & 0xc0) return 0;
        if (len == 0) {
            if (!jumped) *off = at + 1;
            break;
        }
        if (at + 1 + len > n || blen + len > DNS_MAX_NAME) return 0;
        for (size_t i = 0; i < len; i++) {
            unsigned char c = in[at + 1 + i];
            if (c == 0 || c == '.') return 0;   /* a dot inside a label would read as another name */
            buf[blen++] = (char)tolower(c);
        }
        buf[blen++] = '.';
        at += 1 + len;
    }
    if (blen && buf[blen - 1] == '.') blen--;
    if (blen >= cap) return 0;
    memcpy(out, buf, blen);
    out[blen] = 0;
    return 1;
}

int dns_handle(const unsigned char *in, size_t n, const unsigned char ip[4], unsigned char *out, size_t cap, size_t *outlen) {
    if (n < DNS_HEADER || cap < DNS_HEADER) return 0;
    unsigned qd = (unsigned)(in[4] << 8 | in[5]);
    unsigned opcode = (in[2] >> 3) & 0x0f;
    /* A packet that is itself a response is never answered: two answerers would feed each other. */
    if ((in[2] & 0x80) || qd != 1 || opcode != 0) return 0;
    size_t off = DNS_HEADER;
    char name[DNS_MAX_NAME + 1];
    if (!read_name(in, n, &off, name, sizeof name)) return 0;
    if (off + 4 > n) return 0;
    unsigned type = (unsigned)(in[off] << 8 | in[off + 1]);
    unsigned klass = (unsigned)(in[off + 2] << 8 | in[off + 3]);
    size_t question_len = off + 4 - DNS_HEADER;
    if (cap < DNS_HEADER + question_len) return 0;

    int listed = portal_probe_name(name);
    int answer_a = listed && type == TYPE_A && klass == CLASS_IN;

    memcpy(out, in, DNS_HEADER + question_len);
    out[2] = (unsigned char)(0x80 | 0x04 | (in[2] & 0x01));     /* QR, AA, the client's RD */
    out[3] = listed ? RCODE_NOERROR : RCODE_REFUSED;
    out[4] = 0;
    out[5] = 1;                                                 /* one question, echoed */
    out[6] = 0;
    out[7] = answer_a ? 1 : 0;
    out[8] = 0;
    out[9] = 0;
    out[10] = 0;
    out[11] = 0;
    *outlen = DNS_HEADER + question_len;
    if (!answer_a) return 1;
    if (*outlen + 16 > cap) return 0;
    unsigned char *p = out + *outlen;
    p[0] = 0xc0;                       /* the question's name */
    p[1] = 0x0c;
    p[2] = 0; p[3] = TYPE_A;
    p[4] = 0; p[5] = CLASS_IN;
    p[6] = p[7] = p[8] = p[9] = 0;     /* TTL 0: the answer must not outlive the link */
    p[10] = 0; p[11] = 4;
    memcpy(p + 12, ip, 4);
    *outlen += 16;
    return 1;
}
