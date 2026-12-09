/*
 * goggles_font.h — what goggles_font.c serves and the entry points it interposes.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef GOGGLES_FONT_H
#define GOGGLES_FONT_H

#include "tg.h"

int goggles_font_init(const tg_host *host);

/* interposed in the UI's Embedded Wizard font engine */
__attribute__((visibility("default"))) unsigned long EwFntOpen(const void *res);
__attribute__((visibility("default"))) int EwFntGetGlyphMetrics(void *handle, unsigned short code, int *ox, int *oy,
                                                                int *w, int *h, int *advance);
__attribute__((visibility("default"))) int EwFntIsGlyphAvailable(void *handle, unsigned short code);
__attribute__((visibility("default"))) int EwFntLoadGlyph(void *handle, unsigned short code, void *memory);

#endif
