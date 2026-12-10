/* record — the goggles' recorder while the radio is analog (record.c). */
#ifndef ANALOG_RECORD_H
#define ANALOG_RECORD_H

#include "tg.h"

void record_start(const tg_host *host);         /* after the build check */
int record_runs(void);                          /* any thread: DJI records, or our own take has fields */
int record_requested(void);                     /* any thread: the same, or our own take was asked for */
int record_quiet(void);                         /* any thread: DJI's recorder idle and no take of ours, draining
                                                   included */
int record_press(int trigger, int long_press);  /* any thread, while analog; 0: not ours */
#define RECORD_BY_QUICK_BAR 1
void record_step(int analog);                   /* entry worker: what runs when analog ends is stopped */
void record_lease(int held);                    /* entry worker: another mod holds the radio, presses are not ours */

int record_own_seconds(void);                   /* any thread: seconds since the press of our own take once it has
                                                   fields, -1 none */
int record_tick(long long now_ms, long long *wait_ms);
void record_clock(char *out, size_t n, int seconds);

/* A press or the motors, as DJI numbers what triggers a recording: 1 start, 0 stop, -1 nothing */
int record_wanted(int trigger, int long_press, int running);

#endif
