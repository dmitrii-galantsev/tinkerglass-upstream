// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host-test driver for mods/network/portal: the policy table on stdin, or the portal on loopback
 * ports. Built with -DTG_PORTAL_HOST_TEST, so portal.c has no main(). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

int main(int argc, char **argv) {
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
