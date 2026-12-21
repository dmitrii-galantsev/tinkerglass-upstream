// SPDX-License-Identifier: AGPL-3.0-or-later
/* Remembered browsers: a long-lived token per browser, kept on the goggles as a hash so a portal
 * restart, a reload or a reboot does not ask for the PIN again. Nothing here is derived from the PIN:
 * a PIN change is a new generation of the store, and every record carries the generation it was made in. */
#ifndef TG_PORTAL_DEVICES_H
#define TG_PORTAL_DEVICES_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>

#include "tg_network_contract.h"

#define DEVICE_TOKEN_LEN 48
#define DEVICE_ID_LEN 12
#define DEVICE_LABEL_MAX 32
#define DEVICE_SIG_MAX 96

typedef struct {
    char id[DEVICE_ID_LEN + 1];     /* the first digits of the hash: names the browser in the list */
    char hash[65];                  /* SHA-256 of the token; the token itself is never kept */
    int hosted;                     /* minted for the hosted web app's origin; only that origin may use it */
    long long created, last_used;   /* seconds on the portal's time scale; 0: not known yet (clock unset) */
    long long used_mono_ms;         /* RAM only: when a record with an unknown time was last used */
    char label[DEVICE_LABEL_MAX + 1];
} device_t;

enum { DEVICE_STORE_MISSING, DEVICE_STORE_OK, DEVICE_STORE_INVALID };

typedef struct {
    device_t list[TG_NETWORK_CONTROL_DEVICES_MAX];
    int n;
    int loaded;
    off_t size;
    long long mtime_ns;
    long long ino;
    long long gen;                  /* PIN generation: bumped whenever the control PIN changes */
    long long floor_gen;            /* highest generation persisted in control_devices_generation */
    int floor_valid;                /* the floor was read safely, or its absence was confirmed */
    unsigned long long epoch;       /* RAM only: distinguishes a PIN-session retry from a later store operation */
    char conf_sig[DEVICE_SIG_MAX];  /* stat of the config file when the PIN was last known unchanged */
    int store_state;                /* DEVICE_STORE_*, for authentication and logout errors */
    int revoke_pending;             /* a revocation could not be written: nothing authenticates until it is */
    int retry_fail;                 /* RAM only: failed writes in a row, which lengthen the wait before the next try */
    long long retry_after_ms;       /* RAM only: monotonic time before which devices_sync does not try a write again */
} device_store_t;

/* a regular file in dir, the store's file; 0 when it does not fit */
int devices_path(char *out, size_t cap, const char *dir);

/* The file is the truth: read again when it changed (or went), so removing it forgets every browser.
 * Older prototype formats are removed. A store that others can write, or that another user owns, is refused. */
void devices_sync(device_store_t *s, const char *path);

/* The newest timestamp in the store, 0 when none is known. */
long long devices_newest(const device_store_t *s);

/* The clock became trustworthy: records with no known time get now (or the moment they were last used, when
 * this process saw it), and timestamps in the future are moved to now. Saves when something changed. */
void devices_anchor(device_store_t *s, const char *path, long long now, long long mono_ms);

/* Drop what has been idle for idle_days; now < 0 (the clock is not trusted yet) expires nothing. */
void devices_gc(device_store_t *s, const char *path, long long now, int idle_days);

/* The control PIN is the same as at the last check (conf_sig is the config file's stat now): remember that. */
void devices_set_sig(device_store_t *s, const char *path, const char *conf_sig);

/* The control PIN changed: a new generation, with no records. If that cannot be written the store is
 * removed, and if that fails too nothing authenticates until a later try works. */
void devices_new_generation(device_store_t *s, const char *path, const char *conf_sig);

/* A new token for a browser: out gets the token (DEVICE_TOKEN_LEN hex digits). -1 when it cannot be kept.
 * now < 0: the clock is not trusted, the record is dated when it is. */
int devices_add(device_store_t *s, const char *path, int hosted, const char *label, long long now, long long mono_ms,
                const char *conf_sig, char out[DEVICE_TOKEN_LEN + 1]);

/* The index of the browser that token belongs to, for that scope; -1 for none. */
int devices_find(const device_store_t *s, const char *token, int hosted);

/* The browser was used. Slides its idle clock and LRU order; 1 when the timestamp was saved, 0 when only the gap
 * stopped a save, -1 when a needed save failed. With now < 0 the record's time becomes unknown (to be set when
 * the clock is trusted, from this moment) instead of keeping an older one that a use should have refreshed. */
int devices_touch(device_store_t *s, const char *path, int idx, long long now, long long mono_ms, long long min_gap_s);

/* Forget one browser (by index or by id), or all of them; 1 when something was removed, 0 when nothing
 * matched, -1 when the change could not be kept. */
int devices_forget_index(device_store_t *s, const char *path, int idx);
int devices_forget_id(device_store_t *s, const char *path, const char *id);
int devices_forget_all(device_store_t *s, const char *path);

/* Retry a pending generation revocation; the advanced floor must be durable before the old store goes. */
void devices_retry_revocation(device_store_t *s, const char *path);

int device_token_valid(const char *t);

#endif
