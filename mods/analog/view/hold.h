// SPDX-License-Identifier: AGPL-3.0-or-later
/* hold.c: `analog_view hold -f MHz -b 10|20 -m holder -s status`, the service's child while another mod holds the radio
 * (service.c, hold.lock). It tunes, runs the picture's stream and gain, and drops the samples: no decoder, no screen,
 * no recorder. The status says state=holding once samples arrive. */
#ifndef ANALOG_HOLD_H
#define ANALOG_HOLD_H

int hold_main(int argc, char **argv, volatile int *stop);
#endif
