// SPDX-License-Identifier: AGPL-3.0-or-later
#include "tg.h"
#include "aircraft.h"
TG_MOD("foxhunt");
__attribute__((visibility("default")))
int tg_mod_init(const tg_host *host) { return foxhunt_guard_start(host); }
