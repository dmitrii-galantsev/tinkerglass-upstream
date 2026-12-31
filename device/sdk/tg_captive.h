/*
 * tg_captive.h — a welcome page on the goggles' hotspot. Phones look for one only on a network with a gateway, and find
 * it by the DNS answers for their probe names. core.network's hotspot hands out neither, so that a PC keeps its own
 * internet route; while a mod holds this, its leases name the goggles as both.
 *
 * The mod runs the DNS server (UDP port 53) and the page (port 80) itself, on 192.168.4.1, and must answer both while
 * it holds: a device on the hotspot has no other DNS then. Hold before the hotspot starts, or while it is up: a device that has
 * its address already learns of it when it joins again. One mod at a time, the last one that holds.
 *
 * The file counts only while its writer lives. After a release or a crash new leases are as without a page, and a device
 * that stays learns of it within minutes: leases are short while the page is held. Needs SDK 1.11.0 and core.network
 * 1.1.0 (requires "core.network": "^1.1.0").
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef TG_CAPTIVE_H
#define TG_CAPTIVE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg_contract.h"
#include "tg_status.h"

static inline int tg_captive_path(char *out, size_t n) {
    const char *r = getenv("TG_RUN_ROOT");
    const int k = snprintf(out, n, "%s/%s/%s", r && *r ? r : TG_PATH_RUN, TG_NETWORK_MOD, TG_NETWORK_CAPTIVE);
    return k > 0 && (size_t)k < n ? 0 : -1;
}

/* 1 while the file names a live process */
static inline int tg_captive_held(const char *path) {
    struct stat last;
    tg_status s;
    memset(&last, 0, sizeof last);
    memset(&s, 0, sizeof s);
    return tg_status_load(path, &last, &s) >= 0 && s.pid > 1 && tg_status_writer_alive(&s);
}

/* 0, or -1 with errno (ENOENT: core.network is not installed) */
static inline int tg_captive_hold(void) {
    char path[512], self[64];
    tg_status_self(self, sizeof self);
    return tg_captive_path(path, sizeof path) < 0 ? -1 : tg_status_store(path, self);
}

/* only our own: another mod may hold it by now */
static inline void tg_captive_release(void) {
    char path[512];
    struct stat last;
    tg_status s;
    memset(&last, 0, sizeof last);
    memset(&s, 0, sizeof s);
    if (tg_captive_path(path, sizeof path) == 0 && tg_status_load(path, &last, &s) >= 0 && s.pid == (long)getpid()) unlink(path);
}

#endif
