// SPDX-License-Identifier: AGPL-3.0-or-later
#include "manager.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>
#include "tg_radiomanager_contract.h"

#define AGENT     "dji.gfsk_agent_service"      /* 1 / 0: init starts / stops it */
#define AGENT_SVC "init.svc.dji_gfsk_agent"
#define AGENT_MS  500                           /* init kills it outright */

static int pin(const char *path, const char *v) {
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    const int ok = fd >= 0 && write(fd, v, 1) == 1;
    if (!ok) fprintf(stderr, "gfsk: %s: %s\n", path, strerror(errno));
    if (fd >= 0) close(fd);
    return ok ? 0 : -1;
}

int gfsk_running(void) {
    char v[PROP_VALUE_MAX];
    return __system_property_get(AGENT_SVC, v) > 0 && !strcmp(v, "running");
}

static int agent_gone(void) {
    char v[PROP_VALUE_MAX];
    for (int t = 0;; t += 20) {
        if (__system_property_get(AGENT_SVC, v) > 0 && !strcmp(v, "stopped")) return 1;
        if (t >= AGENT_MS) return 0;
        usleep(20000);
    }
}

int gfsk_quiet(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_BOOTTIME, &t) || t.tv_sec * 1000 + t.tv_nsec / 1000000 < TG_GFSK_UP_MS) return -1;
    if (__system_property_set(AGENT, "0") == 0 && agent_gone() && manager_safe() &&
        pin(TG_GFSK_RESET, "0") == 0 && pin(TG_GFSK_AMPLIFIER, "1") == 0 && pin(TG_GFSK_SYNC, "0") == 0) return 0;
    gfsk_back();
    return -1;
}

int gfsk_back(void) {
    if (__system_property_set(AGENT, "1") != 0) return -1;
    for (int t = 0; t < TG_LIMIT_RM_AGENT_MS; t += 50) {
        if (gfsk_running()) return 0;
        usleep(50000);
    }
    return -1;
}
