/* record — the goggles' recorder while the radio is analog (record.c). */
#ifndef ANALOG_RECORD_H
#define ANALOG_RECORD_H

#include <stdint.h>

#include "tg.h"

void record_start(const tg_host *host);         /* after the build check */
int record_runs(void);                          /* any thread: DJI records, or our own take has fields */
int record_requested(void);                     /* any thread: the same, or our own take was asked for */
int record_freeze(int freeze);
int record_restored(void);
int record_quiet(void);                         /* any thread: DJI's recorder idle and no take of ours, draining
                                                   included */
/* Bracket the whole invocation, including a call through to DJI. */
void record_input_begin(void);
void record_input_end(void);
int record_press(int trigger, int long_press);  /* any thread, including the return to digital; 0: pass to DJI */
#define RECORD_BY_QUICK_BAR 1
void record_lease(int held);                    /* entry worker: another mod holds the radio, presses are not ours */
void record_suspend(int idle);                  /* entry worker: analog is idle (no picture/radio): presses are swallowed */
/* Entry worker, every round: what runs when analog ends is stopped, and a recording of ours that is over gets its frame
 * times; `status`: analog.status while analog is on, else NULL */
void record_step(int analog, const char *status);

int record_own_seconds(void);                   /* any thread: seconds since the press of our own take once it has
                                                   fields, -1 none */
int record_tick(long long now_ms, long long *wait_ms);
void record_clock(char *out, size_t n, int seconds);

/* A press or the motors, as DJI numbers what triggers a recording: 1 start, 0 stop, -1 nothing */
int record_wanted(int trigger, int long_press, int running);

/* The time between a recording's frames: a whole number of camera fields (`field` s) that makes `frames` last `wall` s,
 * within the contract's slack (the start's and the stop's delay); 0 when too short or none does */
double record_period(double wall, unsigned frames, double field);

/* The recorder's frame rate wanted: 1 and `to` when it is to change. At a start of ours (`start`), the camera's grid
 * (`standard`: RECORD_NTSC, RECORD_PAL, 0 not known: as it is); else DJI's (60 here: the caller knows better), when it is
 * one of ours, only while the recorder is idle and no start of ours is pending */
#define RECORD_NTSC 1
#define RECORD_PAL 2
int record_rate(int start, int standard, int idle, int pending, uint32_t num, uint32_t den, uint32_t *to_num, uint32_t *to_den);

#endif
