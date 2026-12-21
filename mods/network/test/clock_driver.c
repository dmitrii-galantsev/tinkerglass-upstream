// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host driver for src/net_clock.c's pure parts: the date payload and duss_shell's answers. */
#include <stdint.h>
#include <stdio.h>

#include "net_internal.h"

static void hex(const char *name, const uint8_t *p, size_t n) {
    printf("%s=", name);
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
    putchar('\n');
}

static const char *duss(const char *len, const char *data, const char *count) {
    static char text[256], err[200];
    snprintf(text, sizeof text, "resp_msg: peer_host 0x1c01, resp_len %s, resp_data:\n%s \nfailed count: %s v3_flag:0 \n", len, data, count);
    return clock_duss_result(text, err, sizeof err) == 0 ? "ok" : err;
}

int main(void) {
    uint8_t pl[9];
    char err[200];
    clock_payload(1797449919, -360, pl, err, sizeof err);
    hex("payload", pl, sizeof pl);
    clock_payload(1797449919, 300, pl, err, sizeof err);
    hex("payload_positive", pl, sizeof pl);
    printf("bad_year=%d bad_offset=%d before_1970=%d\n", clock_payload(4102444800, 0, pl, err, sizeof err),
           clock_payload(1797449919, 900, pl, err, sizeof err), clock_payload(0, -60, pl, err, sizeof err));
    printf("duss=%s\n", duss("1", "00", "0/1"));
    printf("duss=%s\n", duss("1", "01", "0/1"));
    printf("duss=%s\n", duss("1", "00", "1/1"));
    printf("duss=%s\n", duss("2", "00", "0/1"));
    return 0;
}
