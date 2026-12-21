// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host-test driver for mods/network/portal: the policy table on stdin, or the portal on loopback
 * ports. Built with -DTG_PORTAL_HOST_TEST, so portal.c has no main(). */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dns.h"
#include "mdns.h"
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

static int mdns_one(const char *ipstr, int legacy) {
    struct in_addr a;
    if (inet_pton(AF_INET, ipstr, &a) != 1) return 2;
    unsigned char ip[4], in[2048], out[256];
    memcpy(ip, &a, 4);
    size_t n = fread(in, 1, sizeof in, stdin), olen = 0;
    int uni = 0;
    if (!mdns_handle(in, n, ip, out, sizeof out, &olen, &uni, legacy) || !olen) return 1;
    if (uni) fputs("unicast\n", stderr);
    fwrite(out, 1, olen, stdout);
    return 0;
}

static int mdns_named(const char *ipstr, const char *name, int legacy) {
    struct in_addr a;
    if (inet_pton(AF_INET, ipstr, &a) != 1) return 2;
    unsigned char ip[4], in[2048], out[256];
    memcpy(ip, &a, 4);
    size_t n = fread(in, 1, sizeof in, stdin), olen = 0;
    int uni = 0;
    if (!mdns_handle_name(in, n, ip, name, out, sizeof out, &olen, &uni, legacy) || !olen) return 1;
    if (uni) fputs("unicast\n", stderr);
    fwrite(out, 1, olen, stdout);
    return 0;
}

static int mdns_fuzz(long count, unsigned long long seed) {
    static const unsigned char VALID[] = {
        0x12, 0x34, 0x00, 0x00, 0, 1, 0, 0, 0, 0, 0, 0,
        11, 't', 'i', 'n', 'k', 'e', 'r', 'g', 'l', 'a', 's', 's', 5, 'l', 'o', 'c', 'a', 'l', 0, 0, 1, 0, 1,
    };
    static const unsigned char VALID_COMPRESSED[] = {
        0x12, 0x34, 0x00, 0x00, 0, 2, 0, 0, 0, 0, 0, 0,
        11, 't', 'i', 'n', 'k', 'e', 'r', 'g', 'l', 'a', 's', 's', 5, 'l', 'o', 'c', 'a', 'l', 0, 0, 1, 0, 1,
        0xc0, 0x0c, 0, 28, 0, 1,
    };
    static const unsigned char IP[4] = { 192, 168, 4, 1 };
    long replies = 0, drops = 0;
    g_rng = seed ? seed : 88172645463325252ULL;
    for (long i = 0; i < count; i++) {
        size_t n;
        unsigned char *in;
        if (rnd() % 4 == 0) {
            n = rnd() % (sizeof VALID + 40);
            in = malloc(n ? n : 1);
            for (size_t j = 0; j < n; j++) in[j] = (unsigned char)rnd();
        } else {
            const unsigned char *seed_pkt = (rnd() & 1) ? VALID_COMPRESSED : VALID;
            size_t slen = seed_pkt == VALID_COMPRESSED ? sizeof VALID_COMPRESSED : sizeof VALID;
            n = slen;
            if (rnd() % 3 == 0) n = rnd() % (slen + 1);
            in = malloc(n ? n : 1);
            memcpy(in, seed_pkt, n);
            for (unsigned k = rnd() % 4; k && n; k--) in[rnd() % n] = (unsigned char)rnd();
        }
        unsigned char out[256];
        size_t olen = 0;
        int uni = 0;
        if (mdns_handle(in, n, IP, out, sizeof out, &olen, &uni, 0)) {
            if (olen < 12 || olen > sizeof out || out[0] || out[1] || !(out[2] & 0x80) ||
                out[4] || out[5] || out[6] != 0 || out[7] != 1 || out[8] || out[9] || out[10] || out[11]) {
                fprintf(stderr, "bad mdns reply for input %ld: %zu bytes\n", i, olen);
                return 1;
            }
            replies++;
        } else {
            drops++;
        }
        free(in);
    }
    printf("replies=%ld drops=%ld\n", replies, drops);
    return replies > 0 && drops > 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "dnsfuzz")) return dns_fuzz(atol(argv[2]), strtoull(argv[3], NULL, 10));
    if (argc == 4 && !strcmp(argv[1], "mdnsfuzz")) return mdns_fuzz(atol(argv[2]), strtoull(argv[3], NULL, 10));
    if ((argc == 3 || (argc == 4 && !strcmp(argv[3], "legacy"))) && !strcmp(argv[1], "mdns")) return mdns_one(argv[2], argc == 4);
    if (argc == 5 && !strcmp(argv[1], "mdnsname")) return mdns_named(argv[2], argv[4], !strcmp(argv[3], "legacy"));
    if (argc == 2 && !strcmp(argv[1], "policy")) return policy_table();
    if (argc >= 8 && !strcmp(argv[1], "serve")) {
        portal_opts_t o;
        memset(&o, 0, sizeof o);
        snprintf(o.address, sizeof o.address, "%s", argv[2]);
        o.http_port = atoi(argv[3]);
        o.dns_port = atoi(argv[4]);
        snprintf(o.run, sizeof o.run, "%s", argv[5]);
        snprintf(o.root, sizeof o.root, "%s", argv[6]);
        o.mode_ap = atoi(argv[7]);
        const char *id = getenv("TG_PORTAL_ID");
        if (id && *id) {
            snprintf(o.id, sizeof o.id, "%s", id);
            snprintf(o.hostname, sizeof o.hostname, "tinkerglass-%s.local", id);
        } else snprintf(o.hostname, sizeof o.hostname, "%s", "tinkerglass.local");
        if (argc > 8) snprintf(o.config, sizeof o.config, "%s", argv[8]);
        if (argc > 9) snprintf(o.menu, sizeof o.menu, "%s", argv[9]);
        if (argc > 10) snprintf(o.input_dir, sizeof o.input_dir, "%s", argv[10]);
        if (argc > 11) snprintf(o.settings, sizeof o.settings, "%s", argv[11]);
        if (argc > 12) snprintf(o.system_log, sizeof o.system_log, "%s", argv[12]);
        if (argc > 13) snprintf(o.gui, sizeof o.gui, "%s", argv[13]);
        if (argc > 14) snprintf(o.data, sizeof o.data, "%s", argv[14]);
        if (getenv("TG_PORTAL_INDEX")) snprintf(o.index, sizeof o.index, "%s", getenv("TG_PORTAL_INDEX"));
        if (getenv("TG_PORTAL_SESSION_MS")) o.session_ms = atoll(getenv("TG_PORTAL_SESSION_MS"));
        if (getenv("TG_PORTAL_TOUCH_S")) o.touch_s = atoll(getenv("TG_PORTAL_TOUCH_S"));
        return portal_run(&o) == 0 ? 0 : 1;
    }
    fprintf(stderr, "usage: portal_driver policy | serve <address> <http> <dns> <run> <root> <ap> [config] [menu] [input_dir] [settings] [system_log] [gui] [data]\n");
    return 2;
}
