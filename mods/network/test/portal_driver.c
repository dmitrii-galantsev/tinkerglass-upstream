// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host-test driver for mods/network/portal: the policy table on stdin, or the portal on loopback
 * ports. Built with -DTG_PORTAL_HOST_TEST, so portal.c has no main(). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dns.h"
#include "policy.h"
#include "portal.h"

/* policy: one request per line, tab separated: method, host, agent, path, released, registrations.
 * Prints "kind=<n> reg=<i>". */
static int policy_table(void) {
    char line[1024];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!*line) continue;
        char *f[6] = { 0 };
        char *p = line;
        int n = 0;
        for (; n < 6 && p; n++) {
            f[n] = p;
            char *tab = strchr(p, '\t');
            if (tab) {
                *tab = 0;
                p = tab + 1;
            } else {
                p = NULL;
            }
        }
        if (n != 6) {
            fprintf(stderr, "bad line: %s\n", line);
            return 2;
        }
        portal_answer_t a;
        portal_policy(f[0], f[1], f[2], f[3], "192.168.4.1", atoi(f[4]), atoi(f[5]), &a);
        printf("kind=%d reg=%d\n", (int)a.kind, a.registration);
        fflush(stdout);
    }
    return 0;
}

static unsigned long long g_rng;
static unsigned rnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (unsigned)(g_rng >> 11);
}

/* dnsfuzz <count> <seed>: dns_handle on valid queries, mutated queries and random bytes. Every input and the
 * output buffer are heap blocks of exactly their size, so the address sanitizer sees any read or write past
 * them; every reply must be a well-formed answer to the packet it came from. */
static int dns_fuzz(long count, unsigned long long seed) {
    static const unsigned char VALID[] = {
        0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0,
        7, 'c', 'a', 'p', 't', 'i', 'v', 'e', 5, 'a', 'p', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1,
    };
    static const unsigned char IP[4] = { 192, 168, 4, 1 };
    long replies = 0, drops = 0;
    g_rng = seed ? seed : 88172645463325252ULL;
    for (long i = 0; i < count; i++) {
        size_t n;
        unsigned char *in;
        switch (rnd() % 4) {
        case 0:
            n = rnd() % 700;
            in = malloc(n ? n : 1);
            for (size_t j = 0; j < n; j++) in[j] = (unsigned char)rnd();
            break;
        default:
            n = sizeof VALID;
            if (rnd() % 3 == 0) n = rnd() % (sizeof VALID + 1);
            in = malloc(n ? n : 1);
            memcpy(in, VALID, n);
            for (unsigned k = rnd() % 4; k && n; k--) in[rnd() % n] = (unsigned char)rnd();
            if (n > 14 && rnd() % 3 == 0) {
                in[12 + rnd() % (n - 12)] = (unsigned char)(0xc0 | (rnd() & 0x3f));
                if (rnd() % 2) in[12 + rnd() % (n - 12)] = (unsigned char)rnd();
            }
            break;
        }
        unsigned char *out = malloc(512);
        size_t olen = 0;
        if (dns_handle(in, n, IP, out, 512, &olen)) {
            if (olen < 12 || olen > 512 || n < 12 || !(out[2] & 0x80) || out[4] != 0 || out[5] != 1 || out[6] != 0 || out[7] > 1 ||
                memcmp(out, in, 2) != 0 || (in[2] & 0x80)) {
                fprintf(stderr, "bad reply for input %ld: %zu bytes\n", i, olen);
                return 1;
            }
            replies++;
        } else {
            drops++;
        }
        free(in);
        free(out);
    }
    printf("replies=%ld drops=%ld\n", replies, drops);
    return replies > 0 && drops > 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "dnsfuzz")) return dns_fuzz(atol(argv[2]), strtoull(argv[3], NULL, 10));
    if (argc == 2 && !strcmp(argv[1], "policy")) return policy_table();
    if (argc == 8 && !strcmp(argv[1], "serve")) {
        portal_opts_t o;
        memset(&o, 0, sizeof o);
        snprintf(o.address, sizeof o.address, "%s", argv[2]);
        o.http_port = atoi(argv[3]);
        o.dns_port = atoi(argv[4]);
        snprintf(o.run, sizeof o.run, "%s", argv[5]);
        snprintf(o.root, sizeof o.root, "%s", argv[6]);
        o.mode_ap = atoi(argv[7]);
        return portal_run(&o) == 0 ? 0 : 1;
    }
    fprintf(stderr, "usage: portal_driver policy | serve <address> <http> <dns> <run> <root> <ap>\n");
    return 2;
}
