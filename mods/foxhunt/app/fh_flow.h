// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef FH_FLOW_H
#define FH_FLOW_H
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include "../radio/fh_hold.h"
#include "../hud/fh_pick.h"

enum { FH_FLOW_PICK, FH_FLOW_TAKE, FH_FLOW_NOTE, FH_FLOW_HUNT, FH_FLOW_QUIT };
/* events, ORed: the hold is ours (show the hunt), a channel was taken (remember freq_mhz and width), the width
 * changed (remember it), the hold was lost or failed (PICK shows why) */
enum { FH_FLOW_EV_HUNT = 1, FH_FLOW_EV_TOOK = 2, FH_FLOW_EV_WIDTH = 4, FH_FLOW_EV_LOST = 8 };

typedef struct {
    fh_hold hold;
    pthread_mutex_t mu;
    pthread_t th;
    int th_on;
    atomic_int stop;
    fh_radio radio;                 /* the lease thread's last look, under mu */
    int armed, service, busy;
    fh_pick pick;
    int screen;
    int want_mhz, want_bw;          /* the hold last asked for */
    int hunt_mhz, hunt_bw;          /* the hold as the status says */
    int fallback;
    char raw[48];
    uint64_t sent_stamp, take_t0, search_t0, starting_t0, scan_stamp;
    int search_ours;                /* our search left the radio hooked; nothing has taken it since */
    int take_ms;
    char scan_path[300];
} fh_flow;

void fh_flow_begin(fh_flow *f, const char *dir, int last_mhz, int width);
void fh_flow_headband(fh_flow *f, int headband);                 /* the panel/config's choice for the next hold */
int  fh_flow_tick(fh_flow *f, uint64_t now_ms);                  /* events */
int  fh_flow_key(fh_flow *f, int key, uint64_t now_ms);          /* a key on PICK, TAKE or NOTE; events */
void fh_flow_repick(fh_flow *f);                                 /* the panel's Channel: PICK with the radio kept */
int  fh_flow_width(fh_flow *f, int bw);                          /* the panel's Width; events */
int  fh_flow_ours(fh_flow *f);
/* Lets the radio go (a search of ours that nothing took is sent back to O4) and stops the thread. */
void fh_flow_end(fh_flow *f);
#endif
