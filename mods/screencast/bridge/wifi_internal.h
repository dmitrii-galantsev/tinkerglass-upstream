// SPDX-License-Identifier: AGPL-3.0-or-later
/* Shared by the wifi*.c units. */
#ifndef TG_SCREENCAST_WIFI_INTERNAL_H
#define TG_SCREENCAST_WIFI_INTERNAL_H

#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/types.h>

#include "wifi.h"

#define WIFI_PATH_MAX 320
#define WIFI_CONF_MAX 1024

/* The host test (TG_WIFI_HOST_TEST) with $TG_WIFI_DRY_RUN set: commands and signals are appended to that
 * file instead of run; device paths are under $TG_WIFI_ROOT. */
#ifdef TG_WIFI_HOST_TEST
static inline int wifi_dry_run(void) {
    const char *p = getenv("TG_WIFI_DRY_RUN");
    return p && *p;
}
#else
static inline int wifi_dry_run(void) { return 0; }
#endif

/* wifi_sys.c: paths, files, commands, processes */
int wifi_fail(char *err, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void sys_path(char *out, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void sys_run_path(char *out, size_t n, const char *name);
int sys_read(const char *path, char *buf, size_t n);
int sys_write(const char *path, mode_t mode, const char *text, size_t len);
void sys_mkdirs(const char *path, mode_t mode);
int sys_write_conf(const char *path, const char *text, int len, int for_daemon, char *err, size_t n);
void sys_sockets_dir(char *out, size_t n);
long long sys_ms(void);
void sys_stop_on(const volatile sig_atomic_t *flag);
int sys_nap(int ms);

enum { RUN_FAILED = -1, RUN_TIMEOUT = -2, RUN_SIGNALED = -3, RUN_STOPPED = -4 };
int sys_run(const char *const argv[], int ms, char *out, size_t n);
int sys_run_stoppable(const char *const argv[], int ms, char *out, size_t n);
int sys_failed(const char *what, int rc, int ms, const char *out, char *err, size_t n);
int sys_step(const char *what, const char *const argv[], int ms, char *err, size_t n);

pid_t proc_find(const char *comm);
int daemon_alive(const char *comm);
void daemon_record(const char *comm);
void daemon_pidfile(char *out, size_t n, const char *comm);
int daemons_stop(int ms);

/* wifi_iface.c */
int iface_find(char *out, size_t n);
int iface_bring(char *out, size_t n, char *err, size_t en);
int iface_addr(const char *ifname, char *out, size_t n);
int iface_flush(const char *ifname, char *err, size_t n);
int iface_add(const char *ifname, const char *cidr, char *err, size_t n);
int iface_up(const char *ifname, char *err, size_t n);
void iface_reset(const char *ifname);

/* wifi_config.c */
int wifi_cfg_check(const wifi_cfg_t *c, char *err, size_t n);

/* wifi_ap.c, wifi_join.c: link->ifname is set; they set link->ip */
int ap_up(const wifi_cfg_t *c, wifi_link_t *link, char *err, size_t n);
int join_up(const wifi_cfg_t *c, wifi_link_t *link, char *err, size_t n);

#endif
