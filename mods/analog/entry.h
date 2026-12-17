/* entry — what a press on ANALOG in Select Aircraft does (entry.c). */
#ifndef ANALOG_ENTRY_H
#define ANALOG_ENTRY_H

#include "tg.h"

/* Start the consumer thread (a detached worker). 0 = running. */
int analog_entry_start(const tg_host *host);

/* Any thread, before a press of Record is handled: the converter of our takes leaves the encoder to DJI */
void convert_hold(void);

#endif
