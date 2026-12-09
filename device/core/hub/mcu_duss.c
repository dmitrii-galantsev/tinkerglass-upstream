// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * mcu_duss.c — the MCU attitude switch over DJI's message bus (device builds only).
 *
 * Moved from PC Display's headtrack.c, where it was verified on the goggles (fw 01.00.1600):
 *   start  Glass 0x15/0x31 {01 00 00 00 00} (ACK) from test:7 to imu:2
 *   data   Glass 0x15/0x32, 26 B: f32 w,x,y,z; u32 t_us; u32 0; u16 rate — sent by the MCU to
 *          dji_media_server, which relays it to media_service/media_player = test:3. We hold
 *          test:3 ourselves (only dji_media_server's liveview-ATW AttitudeParser uses it, and only
 *          with a drone stream). A test:3 client can't reach imu:2 itself (-1007): two clients.
 *   stop   Glass 0x15/0x31 {00 00 00 00 00}
 *
 * DJI's framework is resolved with dlopen at runtime (a missing symbol just disables the
 * feature) and runs only in the IMU helper and the stopper, never in the hub process.
 */
#ifndef TG_HOST
#include <dlfcn.h>
#include <signal.h>
#include <string.h>

#include "duss.h"
#include "tgc.h"
#include "mcu.h"

static duss_api_t api;
static void *g_client;    /* test:7: MCU start/stop        */
static void *g_client_mp; /* test:3: receives the stream   */
static uint16_t g_seq = 0x4000;
static mcu_packet_cb g_cb;

static int load_duss(void) {
    void *h = dlopen("libduml_frwk.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        tgc_log('E', "hub.imu", "dlopen libduml_frwk.so: %s", dlerror());
        return -1;
    }
#define L(f, n)                                                                                                        \
    do {                                                                                                               \
        *(void **)&api.f = dlsym(h, n);                                                                                \
        if (!api.f) {                                                                                                  \
            tgc_log('E', "hub.imu", "missing %s", n);                                                                  \
            return -1;                                                                                                 \
        }                                                                                                              \
    } while (0)
    L(sketch_initialize, "duss_sketch_initialize");
    L(sketch_get_config_file_name, "duss_sketch_get_config_file_name");
    L(mb_create_route_table, "duss_mb_create_route_table");
    L(mb_destroy_route_table, "duss_mb_destroy_route_table");
    L(event_create_client, "duss_event_create_client");
    L(event_start_client, "duss_event_start_client");
    L(event_send_sync_v2, "duss_event_send_sync_v2");
    L(event_register_dynamic_command_with_user_data, "duss_event_register_dynamic_command_with_user_data");
#undef L
    return 0;
}

static int send_sync(uint16_t dst, uint32_t msg_id, const void *data, uint32_t len, uint8_t *resp_byte0) {
    uint8_t buf[DUSS_MSG_HDR + 64];
    uint8_t resp[DUSS_MSG_HDR + 1024];
    uint32_t resp_len = sizeof(resp);
    duss_msg_t *m = (duss_msg_t *)buf;
    if (len > 64) return -1;
    memset(buf, 0, sizeof(buf));
    m->msg_id = msg_id;
    m->dst_host = dst;
    m->attrib = DUSS_ATTR_NEED_ACK | DUSS_ATTR_SEQ;
    m->seq = g_seq++;
    m->len = len;
    memcpy(m->data, data, len);
    memset(resp, 0, sizeof(resp));
    int r = api.event_send_sync_v2(g_client, m, 300000, resp, &resp_len);
    duss_msg_t *rm = (duss_msg_t *)resp;
    if (r == 0 && resp_byte0) *resp_byte0 = rm->len ? rm->data[0] : 0xff;
    return r;
}

int mcu_attitude(int on) {
    static const uint8_t start[MCU_ATTI_SET_LEN] = { 1, 0, 0, 0, 0 };
    static const uint8_t stop[MCU_ATTI_SET_LEN] = { 0, 0, 0, 0, 0 };
    uint8_t rc = 0xff;
    if (!g_client) return -1;
    int r = send_sync(HOST_IMU_MCU, MSG_MCU_ATTI_SET, on ? start : stop, MCU_ATTI_SET_LEN, &rc);
    tgc_log(r == 0 && rc == 0 ? 'I' : 'W', "hub.imu", "MCU attitude %s -> imu:2: ret=%d resp=0x%02x",
            on ? "start" : "stop", r, rc);
    return (r == 0 && rc == 0) ? 0 : -1;
}

/* Glass 0x15/0x32 relayed by dji_media_server to test:3. Framework thread. */
static int on_mcu_attitude(void *client, duss_msg_t *ev, void *user) {
    (void)client;
    (void)user;
    if (ev && g_cb && ev->len <= 0x1000) g_cb(ev->data, ev->len);
    return 0;
}

static int create_client(const char *cfg, const char *svc, const char *role, uint16_t want_host, void **out) {
    static uint8_t rt[DUSS_ROUTE_TABLE_SZ];
    static uint8_t a1[2][DUSS_CLIENT_ATTR1_SZ], a2[2][DUSS_CLIENT_ATTR2_SZ];
    static int slot;
    uint16_t host = 0;
    memset(rt, 0, sizeof(rt));
    int r = api.mb_create_route_table(cfg, svc, role, &host, rt);
    if (r != 0) {
        tgc_log('W', "hub.imu", "route table %s/%s: %d", svc, role, r);
        return -1;
    }
    if (host != want_host) {
        tgc_log('W', "hub.imu", "%s/%s is host 0x%04x, expected 0x%04x", svc, role, host, want_host);
        api.mb_destroy_route_table(rt);
        return -1;
    }
    int k = slot++ & 1;
    r = api.event_create_client(rt, host, a1[k], a2[k], NULL, out);
    if (r == 0) r = api.event_start_client(*out);
    api.mb_destroy_route_table(rt);
    if (r != 0) {
        tgc_log('W', "hub.imu", "client %s/%s (0x%04x): %d", svc, role, host, r);
        *out = NULL;
        return -1;
    }
    return 0;
}

/* DUSS framework init + the test:7 command client. */
int mcu_open(void) {
    if (load_duss() < 0) return -1;
    /* duss_sketch_initialize attribute block, filled exactly like
     * dji_mb_ctrl: {u64 5, u32 0x100, ..., cfg@0xa8, u8 1 @0xbc} */
    static uint8_t sketch[DUSS_SKETCH_ATTR_SZ];
    const char *cfg = api.sketch_get_config_file_name();
    memset(sketch, 0, sizeof(sketch));
    *(uint64_t *)(sketch + 0x00) = 5;
    *(uint32_t *)(sketch + 0x08) = 0x100;
    *(const char **)(sketch + 0xa8) = cfg;
    sketch[0xbc] = 1;
    /* the framework installs its own SIGTERM/SIGHUP handlers: keep ours */
    struct sigaction saved_term, saved_int, saved_hup;
    sigaction(SIGTERM, NULL, &saved_term);
    sigaction(SIGINT, NULL, &saved_int);
    sigaction(SIGHUP, NULL, &saved_hup);
    int r = api.sketch_initialize(sketch);
    sigaction(SIGTERM, &saved_term, NULL);
    sigaction(SIGINT, &saved_int, NULL);
    sigaction(SIGHUP, &saved_hup, NULL);
    if (r != 0) {
        tgc_log('E', "hub.imu", "duss_sketch_initialize: %d", r);
        return -1;
    }
    if (create_client(cfg, "test", "diag", HOST_TEST_DIAG, &g_client) < 0) return -1;
    return 0;
}

int mcu_listen(mcu_packet_cb cb) {
    g_cb = cb;
    /* only if test:3 is free: if dji_media_server's ATW holds it, DJI uses the stream itself →
     * leave it alone (and never stop it) */
    if (create_client(api.sketch_get_config_file_name(), "media_service", "media_player", HOST_MEDIA_PLAYER,
                      &g_client_mp) < 0) {
        tgc_log('W', "hub.imu", "test:3 unavailable (liveview ATW active?): no head tracking now");
        return -1;
    }
    static duss_cmd_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.req_cb = on_mcu_attitude;
    int r = api.event_register_dynamic_command_with_user_data(g_client_mp, 0x15, 0x32, &desc);
    if (r != 0) {
        tgc_log('E', "hub.imu", "register 0x15/0x32: %d", r);
        return -1;
    }
    /* the clients are never destroyed: the helper _exits and the framework cleans the hosts up */
    return 0;
}
#endif
