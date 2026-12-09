// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stddef.h>
#include "fh_engine.h"

struct fh_engine { int state; };

fh_engine *fh_engine_new(void) { return NULL; }
void fh_engine_free(fh_engine *e) {}
void fh_engine_init(fh_engine *e, const fh_cfg *c, const char *cal_path) {}
void fh_engine_set_log(fh_engine *e, fh_log *l) {}
void fh_engine_config(fh_engine *e, const fh_cfg *c) {}
void fh_engine_block(fh_engine *e, const fh_fblock *b) {}
void fh_engine_cmd(fh_engine *e, int cmd, int arg) {}
void fh_engine_snapshot(const fh_engine *e, fh_hud_in *out) {}
