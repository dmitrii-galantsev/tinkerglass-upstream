// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef ANALOG_SERVICE_H
#define ANALOG_SERVICE_H

#define SERVICE_LOCK  "service.lock"    /* held while a service runs */
#define VIEW_RESTART  3                 /* the picture's exit code for "start me again": a setting changed */
#define SERVICE_RADIO "radio"           /* the boot in which the radio was taken */
#define SERVICE_LIST  "list.lock"       /* held by the channel list while it is open: it needs the plane
                                         * the picture is on, so the picture makes room */

int analog_service(const char *dir, const char *self, volatile int *stop, int control, const char *data_dir);
#ifdef TG_HOST
int service(const char *dir, const char *self, const char *hook, volatile int *stop, int control,
            const char *data_dir, int (*verify_stock)(void));
#endif
#endif
