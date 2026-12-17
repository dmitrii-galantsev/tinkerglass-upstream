#ifndef FH_GFX_H
#define FH_GFX_H

#include "tg_ui.h"

enum { FH_GFX_FREE = 1, FH_PROJECTED = 2 };
int fh_planes(void);
int fh_gfx_open(int hal_loaded);
int fh_gfx_present(const uint32_t *pixels, const tg_ui_box *boxes, int n, uint64_t now_ms);
int fh_gfx_close(void);

#endif
