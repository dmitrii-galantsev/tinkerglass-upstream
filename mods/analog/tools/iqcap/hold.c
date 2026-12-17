// SPDX-License-Identifier: AGPL-3.0-or-later
/* hold '<shell command>': runs it while the analog picture is paused, so that it has the radio to itself.
 * Holds list.lock as the channel list does (view/service.h); the service stops the picture, keeps the receive hook
 * loaded, and starts the picture again when the lock goes, however this program ends. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>
#include "tg_analog_contract.h"
#include "tg_contract.h"
#include "service.h"

int main(int c, char **v) {
    if (c < 2) { puts("usage: hold '<shell command>'"); return 1; }
    const int f = open(TG_PATH_ANALOG_DIR "/" SERVICE_LIST, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (f < 0 || flock(f, LOCK_EX)) { puts("no lock: is the analog mod installed?"); return 1; }
    char s[16] = "";
    for (int i = 0; i < 150; i++) {         /* 15 s: Fox Hunt hands its lease over first */
        memset(s, 0, sizeof s);
        const int d = open(TG_PATH_ANALOG_DIR "/" TG_FILE_ANALOG_STATUS, O_RDONLY | O_CLOEXEC);
        if (d >= 0) { if (read(d, s, sizeof s - 1) < 0) s[0] = 0; close(d); }
        if (!strncmp(s, "state=paused", 12)) break;
        usleep(100000);
    }
    if (strncmp(s, "state=paused", 12)) { puts("the analog picture did not pause: is ANALOG on with a picture?"); return 1; }
    usleep(500000);
    return system(v[1]) == 0 ? 0 : 1;
}
