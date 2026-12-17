// SPDX-License-Identifier: AGPL-3.0-or-later
/* Fox Hunt's own radio lease: the built-in foxhunt_radio service watches hold.lock and analog.cmd in Fox Hunt's own
 * radio directory (the file names are the service protocol). hold.lock is the lease: taken before the first line,
 * touched by fh_hold_renew, closed by fh_hold_release or by the kernel when this process dies; the service then puts
 * back what was before. Not thread-safe. */
#ifndef FH_HOLD_H
#define FH_HOLD_H
#include <stdint.h>

enum { FH_HOLD_OK = 0, FH_HOLD_ARMED = -1, FH_HOLD_BAD = -2, FH_HOLD_BUSY = -3, FH_HOLD_IO = -4 };

typedef enum {
    FH_RADIO_NONE,          /* no status: Analog FPV never ran, or is not installed */
    FH_RADIO_DIGITAL,       /* O4's, or on its way back */
    FH_RADIO_STARTING,      /* the service loads the radio */
    FH_RADIO_HOLDING,
    FH_RADIO_PHASE,
    FH_RADIO_FAILED,        /* the service gave up: the radio is O4's again */
    FH_RADIO_OTHER          /* Analog FPV's own picture or search: the lease ended */
} fh_radio_state;

/* ours: state=holding with our holder id. word: the state as written (viewing, searching, ...). stamp: changes with
 * every rewrite of the file, so a status older than a request can be told from the answer to it. */
typedef struct { fh_radio_state state; int ours, freq_mhz, bw_mhz, gain, signal_db, ant; char word[16], reason[32], raw[48]; uint64_t stamp; } fh_radio;

typedef struct { char dir[200], holder[32]; int fd, phase_hunt, headband; uint64_t touched_ms; } fh_hold;

/* dir NULL: the contract's analog_dir. holder: the mod's id, [a-z0-9._-], shown on Home while it holds the radio */
void fh_hold_init(fh_hold *h, const char *dir, const char *holder);
/* Starts the sibling foxhunt_radio service for this app if it is installed (no-op in host builds). */
int  fh_hold_start_service(uint64_t grant);
/* The lease if not held yet, then `hold freq <mhz> bw <bw> holder <id>`; again for another channel or width. BUSY:
 * another process holds the lease; IO: nothing was sent (the lease is let go when this call took it). */
int  fh_hold_take(fh_hold *h, int mhz, int bw);
int  fh_hold_renew(fh_hold *h);                         /* call at least once a second; touches when due */
int  fh_hold_held(const fh_hold *h);
int  fh_hold_armed(const fh_hold *h);                   /* an O4 aircraft is armed: the service refuses */
int  fh_hold_status(const fh_hold *h, fh_radio *r);     /* 0, or -1 without a status file (r->state FH_RADIO_NONE) */
void fh_hold_release(fh_hold *h);
int  fh_hold_busy(const fh_hold *h);                    /* another process holds the lease; nothing is created */
/* Someone holds Analog FPV's list.lock: its channel list, or a tool that has the radio to itself (the Phase log's
 * runner loading a hook). The service would still start a hold then, so nothing is to be asked for. */
int  fh_hold_listed(const fh_hold *h);
int  fh_hold_service(const fh_hold *h);                 /* Analog FPV's service runs */
int  fh_hold_append(const fh_hold *h, const char *line);   /* one whole line to analog.cmd, as the lease's own; 0 or -1 */
#endif
