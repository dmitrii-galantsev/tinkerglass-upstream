// SPDX-License-Identifier: AGPL-3.0-or-later

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "tg_foxhunt_contract.h"
#include "view/hold.h"
#include "service.h"
#include "../radio/fh_coord.h"

int phase_capture(char *mhz, int bw, char *dir, char *live, const char *settings);
static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

static uint64_t worker_lease;
static void *watch_worker(void *arg) {
    (void)arg;
    int dir = fh_data();
    tg_rc_state s;
    while (dir >= 0 && !tg_rc_read(dir, &s) && s.lease == worker_lease && s.owner == TG_RC_FOXHUNT &&
           !s.recovering && !s.draining && !s.ticket && tg_rc_live(&s)) usleep(100000);
    if (dir >= 0) close(dir);
    for (;;) {
        raise(SIGTERM);
        usleep(100000);
    }
    return NULL;
}

int main(int argc, char **argv) {
    if (signal(SIGCHLD, SIG_DFL) == SIG_ERR) return 1;
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    if (argc >= 2 && (!strcmp(argv[1], "hold") || !strcmp(argv[1], "phase"))) {
        struct stat inherited, service;
        if (fstat(3, &inherited) || stat(TG_PATH_ANALOG_DIR "/" TG_FILE_ANALOG_SERVICE_LOCK, &service) ||
            inherited.st_dev != service.st_dev || inherited.st_ino != service.st_ino || flock(3, LOCK_EX | LOCK_NB)) return 1;
        if (fcntl(3, F_SETFD, FD_CLOEXEC) || fh_worker_admit(argv[argc - 1])) return 1;
        worker_lease = strtoull(argv[argc - 1], NULL, 10);
        pthread_t watch;
        if (pthread_create(&watch, NULL, watch_worker, NULL)) return 1;
        pthread_detach(watch);
        argv[--argc] = NULL;
        if (!strcmp(argv[1], "phase")) return argc == 7 ? phase_capture(argv[2], atoi(argv[3]), argv[4], argv[5], argv[6]) : 2;
    }
    if (argc >= 2 && !strcmp(argv[1], "hold")) return hold_main(argc, argv, &g_stop);
    if (argc >= 2 && !strcmp(argv[1], "recover"))
        return foxhunt_receiver_recover_at(TG_PATH_ANALOG_DIR);
    if (argc == 3 && !strcmp(argv[1], "serve")) {
        uint64_t grant;
        char extra;
        if (sscanf(argv[2], "%" SCNu64 "%c", &grant, &extra) != 1 || !grant) return 2;
        return foxhunt_receiver_serve_at(TG_PATH_ANALOG_DIR, &g_stop, grant);
    }
    fprintf(stderr, "usage: %s serve | recover\n", argv[0]);
    return 2;
}
