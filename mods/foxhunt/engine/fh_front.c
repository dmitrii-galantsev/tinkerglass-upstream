// SPDX-License-Identifier: AGPL-3.0-or-later
#include <string.h>
#include "fh_front.h"

void fh_front_init(fh_front *f, int align_ms) { memset(f, 0, sizeof *f); f->align_ms = align_ms; }
void fh_front_levels(fh_front *f, const fh_s2w_level *v, int n, uint64_t t_read_end_us) {}
void fh_front_channel(fh_front *f, int mhz, uint64_t t_us) {}
void fh_front_imu(fh_front *f, uint32_t seq, uint64_t hub_t_us, uint32_t mcu_us, const float q[4]) {}
int fh_front_next(fh_front *f, fh_fblock *out) { return 0; }
