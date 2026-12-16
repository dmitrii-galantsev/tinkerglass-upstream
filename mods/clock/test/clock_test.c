/* Host test driver for clock_core.c: payload, formatting, duss_shell response parsing and NTP. */
#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "clock_core.h"

static void print_hex(const char *name, const uint8_t *p, size_t n) {
    printf("%s=", name);
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
    putchar('\n');
}

static int g_server_fd = -1;
static uint32_t g_server_sec = 1797449919u + TG_NTP_UNIX_OFFSET;

static void *server_thread(void *arg) {
    (void)arg;
    uint8_t req[128], resp[48];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t n = recvfrom(g_server_fd, req, sizeof req, 0, (struct sockaddr *)&from, &fl);
    if (n < 48) return NULL;
    memset(resp, 0, sizeof resp);
    resp[0] = (0u << 6) | (4u << 3) | 4u;   /* LI 0, version 4, server */
    resp[1] = 2;                            /* stratum 2 */
    memcpy(resp + 24, req + 40, 8);         /* originate = request transmit */
    uint32_t sec = htonl(g_server_sec), frac = htonl(0x40000000u);   /* .25 s */
    memcpy(resp + 40, &sec, 4);
    memcpy(resp + 44, &frac, 4);
    sendto(g_server_fd, resp, sizeof resp, 0, (struct sockaddr *)&from, fl);
    return NULL;
}

int main(void) {
    char err[CLOCK_ERR_MAX] = "";
    uint8_t payload[9];

    if (clock_payload(1797449919ULL, -360, payload, err, sizeof err) == 0)
        print_hex("payload1", payload, sizeof payload);
    else
        printf("payload1_error=%s\n", err);

    if (clock_payload(946684800ULL, 0, payload, err, sizeof err) == 0)
        print_hex("payload2000", payload, sizeof payload);
    else
        printf("payload2000_error=%s\n", err);

    printf("payload_bad_year=%d\n", clock_payload(4102444800ULL, 0, payload, err, sizeof err) != 0 ? 1 : 0);
    printf("payload_bad_offset=%d\n", clock_payload(1797449919ULL, 900, payload, err, sizeof err) != 0 ? 1 : 0);

    char buf[64], label[32];
    clock_local_time(1797449919ULL, -360, buf, sizeof buf);
    printf("local=%s\n", buf);
    clock_utc_time(1797449919ULL, buf, sizeof buf);
    printf("utc=%s\n", buf);
    clock_offset_label(-360, label, sizeof label);
    clock_offset_label(330, buf, sizeof buf);
    printf("labels=%s,%s\n", label, buf);

    const char *ok_output =
        "resp_msg: peer_host 0x1c01, resp_len 1, resp_data:\n"
        "00 \n"
        "msg_send end: msg_send to 0x1c01 use msg_id 0x4a, length 9, data ea070c100d262798fe\n"
        "failed count: 0/1 v3_flag:0 \n";
    const char *bad_result =
        "resp_msg: peer_host 0x1c01, resp_len 1, resp_data:\n"
        "01 \n"
        "failed count: 0/1 v3_flag:0 \n";
    const char *failed_count =
        "resp_msg: peer_host 0x1c01, resp_len 1, resp_data:\n"
        "00 \n"
        "failed count: 1/1 v3_flag:0 \n";
    const char *wrong_len =
        "resp_msg: peer_host 0x1c01, resp_len 2, resp_data:\n"
        "00 00 \n"
        "failed count: 0/1 v3_flag:0 \n";
    const char *no_len =
        "resp_msg: peer_host 0x1c01, resp_data:\n"
        "00 \n"
        "failed count: 0/1 v3_flag:0 \n";
    const char *no_route =
        "route error -1007: Can't find route table vector when find route item 0000:1c01\n"
        "failed count: 1/1 v3_flag:0 \n";
    printf("duss_ok=%d\n", clock_duss_parse_output(ok_output, err, sizeof err) == 0 ? 1 : 0);
    printf("duss_result_error=%d,%s\n", clock_duss_parse_output(bad_result, err, sizeof err) != 0 ? 1 : 0, err);
    printf("duss_failed_count=%d\n", clock_duss_parse_output(failed_count, err, sizeof err) != 0 ? 1 : 0);
    printf("duss_no_route=%d\n", clock_duss_parse_output(no_route, err, sizeof err) != 0 ? 1 : 0);
    printf("duss_wrong_len=%d\n", clock_duss_parse_output(wrong_len, err, sizeof err) != 0 ? 1 : 0);
    printf("duss_no_len=%d\n", clock_duss_parse_output(no_len, err, sizeof err) != 0 ? 1 : 0);

    g_server_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(g_server_fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        printf("ntp_server_bind=0\n");
        return 0;
    }
    socklen_t al = sizeof addr;
    getsockname(g_server_fd, (struct sockaddr *)&addr, &al);
    char server[64];
    snprintf(server, sizeof server, "127.0.0.1:%u", (unsigned)ntohs(addr.sin_port));
    pthread_t th;
    if (pthread_create(&th, NULL, server_thread, NULL) != 0) {
        printf("ntp_thread=0\n");
        return 0;
    }
    uint64_t epoch = 0;
    long rtt = 0;
    int stratum = 0;
    int ntp_rc = clock_ntp_query(server, &epoch, &rtt, &stratum, err, sizeof err);
    pthread_join(th, NULL);
    if (ntp_rc == 0) printf("ntp=%llu,%d\n", (unsigned long long)epoch, stratum);
    else printf("ntp_error=%s\n", err);
    const char *bad = "bad host";
    printf("ntp_bad_server=%d,%s\n", clock_ntp_query(bad, &epoch, &rtt, &stratum, err, sizeof err) != 0 ? 1 : 0, err);

    /* NTP era 1: 2040-01-01 00:00:00 UTC wraps the 32-bit seconds field. */
    g_server_sec = (uint32_t)(2208988800ULL + TG_NTP_UNIX_OFFSET);
    if (pthread_create(&th, NULL, server_thread, NULL) != 0) {
        printf("ntp_era1=0\n");
    } else {
        ntp_rc = clock_ntp_query(server, &epoch, &rtt, &stratum, err, sizeof err);
        pthread_join(th, NULL);
        if (ntp_rc == 0) printf("ntp_era1=%llu,%d\n", (unsigned long long)epoch, stratum);
        else printf("ntp_era1_error=%s\n", err);
    }
    close(g_server_fd);
    return 0;
}
