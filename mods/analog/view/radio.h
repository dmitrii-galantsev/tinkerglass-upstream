// SPDX-License-Identifier: AGPL-3.0-or-later
/* radio.c: samples from the Sparrow2 radio (its receive hook on USB bulk interface 10). A thread
 * of its own keeps reading, so a late decoder never holds up the radio, which can only buffer
 * a few milliseconds. */
#ifndef ANALOG_RADIO_H
#define ANALOG_RADIO_H
#include <stdint.h>
#include "iq_pack.h"

#define RADIO_RATE      15360000u
#define RADIO_FRAME     8192u           /* header + samples, 0.53 ms; with half of it the goggles' cores are too busy to be on time */
#define RADIO_FLAGS     (IQP_F_CACHED | IQP_F_HOLD | IQP_F_BW(4))
/* 20 MHz: the ring has twice the words, every fourth is a sample's (iq_pack.h, hook.c) */
#define RADIO_FLAGS_20  (IQP_F_CACHED | IQP_F_HOLD | IQP_F_BW(5) | IQP_F_STRIDE(4))

typedef struct {
    uint64_t t_us;                      /* when it had arrived */
    union { struct iqp_frame_hdr h; uint8_t bytes[RADIO_FRAME]; } u;
} radio_frame_t;

typedef struct {
    uint32_t frames, overruns, restarts; int failed;
    /* from the radio's reports: samples lost to its ring and to its pauses, pauses, gain changes, the packer's
     * cycles, and how long the stream had been silent when it last broke */
    uint64_t ring_lost, paused, pack_cycles, packed;
    uint32_t pauses, gains, silent_ms;
    struct iqp_pair_trace pair;
} radio_stats_t;

int  radio_open(void);                  /* 0, or -1: no radio, or no hook in it */
int  radio_hooked(void);                /* only looks */
int  radio_park(int wait_ms, const volatile int *stop);     /* just after its start: its search away from O4's channels */
int  radio_ready(void);                 /* the hook, and the firmware's tables are filled in */
int  radio_tune(int mhz);               /* only while not streaming */
#define RADIO_ALL       0x0f            /* the radio sends the best antenna, millisecond by millisecond (IQP_FMT_ANT) */
int  radio_start(int antennas, uint32_t flags);     /* RADIO_ALL, or 1, 2, 4 or 8 for one of them */
/* Receive gain in dB on the radio's own scale; a change while streaming costs a few ms of samples */
#define RADIO_GAIN_MIN  (-40)
#define RADIO_GAIN_MAX  40
#define RADIO_GAIN_NONE 1000
void radio_gain(int db);
/* 1: change it through the radio chip's SPI (rfic.h) instead of opening a receive window; the
 * picture keeps its samples and the hold stays. 0: a window, as before. */
void radio_gain_mode(int direct);
/* The oldest frame not taken yet (NULL after timeout_ms); valid until radio_done(). */
radio_frame_t *radio_next(int timeout_ms);
void radio_done(void);
void radio_stats(radio_stats_t *s);
void radio_stop(void);                  /* stream off, the O4 search runs again */
void radio_close(void);                 /* stop, and the stock channels back */
uint64_t now_us(void);
#endif
