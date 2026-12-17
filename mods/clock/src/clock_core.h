// SPDX-License-Identifier: AGPL-3.0-or-later
/* The clock mod's device-side core: the DUSS date payload, NTP, and duss_shell. */
#ifndef CLOCK_CORE_H
#define CLOCK_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "tg_contract.h"
#include "tg_clock_contract.h"

#define CLOCK_PATH_MAX 384
#define CLOCK_ERR_MAX 400

enum { CLOCK_EXIT_OK = 0, CLOCK_EXIT_FAIL = 1, CLOCK_EXIT_USAGE = 2 };

long long clock_mono_ms(void);
void clock_set_error(char *err, size_t en, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

int clock_payload(uint64_t epoch, int offset_minutes, uint8_t out[9], char *err, size_t en);
void clock_local_time(uint64_t epoch, int offset_minutes, char *out, size_t n);
void clock_utc_time(uint64_t epoch, char *out, size_t n);
void clock_offset_label(int offset_minutes, char *out, size_t n);
int clock_current_offset(int *minutes, char *err, size_t en);

int clock_duss_parse_output(const char *text, char *err, size_t en);
int clock_duss_set_date(const uint8_t payload[9], char *err, size_t en);
const char *clock_duss_shell_path(void);
const char *clock_duss_conf_path(void);
const char *clock_duss_tmp_path(void);

int clock_ntp_query(const char *server, uint64_t *epoch_out, long *rtt_ms, int *stratum_out, char *err, size_t en);

#endif /* CLOCK_CORE_H */
