// SPDX-License-Identifier: AGPL-3.0-or-later
/* Fox Hunt companion backend: reads the app's reported UI state (rg.ui.state) while keeping the
 * state request fresh, sends bounded key sequences with per-key acknowledgement (the same
 * semantics as tg ui's pressScript), and reads saved calibration metadata. */
#ifndef TG_FOX_H
#define TG_FOX_H

#include <stddef.h>

#include "portal.h"

#define FOX_ROWS_MAX 16
#define FOX_ROW_OPTS_MAX 8
#define FOX_FIELDS_MAX 64
#define FOX_KEYS_MAX 12
#define FOX_TOKEN_MAX 48
#define FOX_CAL_FILES_MAX 4
#define FOX_IDLE_MS 30000

typedef struct {
    int index, selectable, danger, nopts, selected;
    char kind[16], label[64], value[96], detail[96], tag[48];
    char options[FOX_ROW_OPTS_MAX][64];
} fox_row_t;

typedef struct {
    char key[40], value[224];
} fox_field_t;

typedef struct {
    int valid, req_match, seq, pid, open, keys, dropped, app_alive;
    char req[FOX_TOKEN_MAX];
    char app[32], screen[24], title[96], note[160], text[256];
    int note_failed, sel;
    char modal_kind[16], modal_title[96], modal_text[256];
    int modal_sel;
    fox_row_t rows[FOX_ROWS_MAX];
    int nrows;
    fox_field_t fields[FOX_FIELDS_MAX];
    int nfields;
} fox_snapshot_t;

typedef struct {
    char token[FOX_TOKEN_MAX];
    int have_token;
    long long last_req_ms;
} fox_state_t;

typedef struct {
    int exists, ok, alive;
    char name[24], error[64];
    int profile, mode, grade;
    long freq_mhz, looks, made;
    double xerr, resid, split, discr, fb, cover;
} fox_cal_t;

typedef struct {
    char tone[16], value[64], detail[160], shortv[24];
    int alive;
} fox_status_t;

void fox_init(fox_state_t *f);
/* Write or touch run/ui.state.req with this portal's token. 1 ok, -1 failed. */
int fox_touch(const portal_opts_t *o, fox_state_t *f, long long now);
/* Remove our request and state files when the token is still ours. */
void fox_release(const portal_opts_t *o, fox_state_t *f);
void fox_tick(const portal_opts_t *o, fox_state_t *f, long long now);

/* Refresh the UI state request, wait for the app to answer this token, parse run/ui.state. 0 ok. */
int fox_read(const portal_opts_t *o, fox_state_t *f, fox_snapshot_t *snap);
/* Send keys one by one, each acknowledged by the app's key count. Returns 0 when all keys were
 * acknowledged; -1 otherwise, with stop set to closed/moved/lost/dropped/timeout/input. */
int fox_press(const portal_opts_t *o, fox_state_t *f, const char *const keys[FOX_KEYS_MAX], int n,
              int exp_pid, int exp_keys, int exp_dropped, fox_snapshot_t *out, int *done, const char **stop);
void fox_status_read(const portal_opts_t *o, fox_status_t *st);
int fox_cal_files(const portal_opts_t *o, fox_cal_t *out, int max);
void fox_setup(const portal_opts_t *o, char *profile, size_t pn, int *width, int *freq);

#endif
