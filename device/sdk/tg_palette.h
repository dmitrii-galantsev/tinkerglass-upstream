/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TG_PALETTE_H
#define TG_PALETTE_H

#include <stddef.h>
#include <stdint.h>
#include "tg_contract.h"

enum tg_palette_role {
    TG_PAL_BG_BOTTOM,
    TG_PAL_LINE,
    TG_PAL_TEXT,
    TG_PAL_MUTED,
    TG_PAL_ACCENT,
    TG_PAL_ACCENT_INK,
    TG_PAL_MARK_END,
    TG_PAL_OFF,
    TG_PAL_CARD,
    TG_PAL_CARD_EDGE,
    TG_PAL_RAIL,
    TG_PAL_RAIL_ROW,
    TG_PAL_TILE,
    TG_PAL_SELECTION,
    TG_PAL_CHIP,
    TG_PAL_DEEP,
    TG_PAL_COUNT
};

#define TG_PALETTE_MAGIC   0x5447504cu  /* "TGPL" */
#define TG_PALETTE_VERSION 1u
#define TG_PALETTE_FILE    TG_FILE_UI_PALETTE /* under TG_PATH_RUN */

/* Straight-alpha 0xAARRGGBB; warning, error and status colors stay independent. */
typedef struct {
    uint32_t color[TG_PAL_COUNT];
} tg_palette;

typedef struct {
    uint32_t magic;
    uint32_t version;
    tg_palette palette;
} tg_palette_file;

/* Shapes of a theme, optional: a file of TG_PALETTE_VERSION_STYLED carries them after the
 * palette. All zero is the toolkit's own look. Colors are straight-alpha 0xAARRGGBB. */
#define TG_PALETTE_VERSION_STYLED 2u
#define TG_STYLE_BEVEL    1u   /* panels and rows get a raised two-tone edge, not an outline */
#define TG_STYLE_CHECKBOX 2u   /* a switch draws as a check box */
#define TG_STYLE_TRACKBAR 4u   /* a slider draws as a groove with a tall thumb and tick marks */

typedef struct {
    uint32_t flags;                              /* TG_STYLE_* */
    uint32_t square;                             /* corner radii shrink by this percent; 100: square */
    uint32_t bevel_light, bevel_dark;            /* the two tones of a bevel */
    uint32_t title_from, title_to, title_text;   /* band behind headings; title_from alpha 0: none */
    uint32_t field, field_edge, check, thumb;    /* check box, and a trackbar's thumb */
    uint32_t modal;                              /* dialogs and lists; alpha 0: the card's color */
} tg_style;

typedef struct {
    tg_palette_file head;                        /* version TG_PALETTE_VERSION_STYLED */
    tg_style style;
} tg_style_file;

/* Layout and control looks, in a file of their own (TG_STYLE_EXT_FILE, written beside the palette file, before it) so
 * that a reader without them keeps reading the palette file as before; a missing or invalid file is all zeros. All
 * zero is the toolkit's own look. A field of a flag that is clear is ignored; a size of 0 keeps the toolkit's own.
 * Sizes are limited to what the layout holds. Colors are straight-alpha 0xAARRGGBB.
 *
 * The two files are each installed whole (written aside, renamed over), but not as a pair. So the file names the
 * palette file it goes with: palette_hash is tg_style_pair_hash of the exact bytes of that palette file, and a reader
 * uses the file only beside the palette file it names. Beside the palette file a reader shows, one that names another
 * changes nothing (the next pair is half installed); beside a new palette file it is ignored. A writer installs this
 * file first, then the palette file. For a palette file that has none, it installs the palette file, then removes this
 * file; its removal takes the looks away even when the palette file's bytes are the same. */
/* FNV-1a, 64 bit, of the bytes of a palette file. Never 0 (0 names no palette file). */
static inline uint64_t tg_style_pair_hash(const void *bytes, size_t n) {
    const unsigned char *p = bytes;
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * UINT64_C(1099511628211);
    return h ? h : 1;
}
#define TG_STYLE_EXT_MAGIC   0x58534754u   /* "TGSX" */
#define TG_STYLE_EXT_VERSION 1u
#define TG_STYLE_EXT_FILE    TG_FILE_UI_STYLE_EXT /* under TG_PATH_RUN */
#define TG_STYLEX_RING     1u   /* the focused row, rail tab and list entry get a `ring` px ring in the accent, no accent bar */
#define TG_STYLEX_SWITCH   2u   /* a switch is a pill: switch_on or switch_off track, switch_knob knob, no ON/OFF word */
#define TG_STYLEX_STACKED  4u   /* rail tabs show the icon over the label */
#define TG_STYLEX_STEPPER  8u   /* choices, pickers and sliders show their value with up/down arrows; sub-pages a thin chevron */
#define TG_STYLEX_CENTER  16u   /* a page title is centered over its rule */
#define TG_STYLEX_PANELS  32u   /* the rail and the page are two panels of the card's color, a 1 px edge, the screen
                                 * between them; rail tabs span the rail, the title's rule spans the page's panel */

typedef struct {
    uint32_t flags;                              /* TG_STYLEX_* */
    uint32_t ring;                               /* ring width in px (RING); 0: 4 */
    uint32_t row_h, row_gap;                     /* a pane row's height; 0: 96 and a 10 px gap. Else the gap below it too (0 is none) */
    uint32_t rail_w, tab_h, tab_gap;             /* rail width; a rail tab's height; 0: 300, and 100 with a 10 px gap. Else the gap too */
    uint32_t switch_off, switch_on, switch_knob; /* SWITCH */
    uint32_t font;                               /* font set: 0 the toolkit's own, 1 the humanist set when installed */
    uint32_t head_h;                             /* the page title's rule, px below the card's top; 0: 141 */
    uint32_t palette_hash_lo, palette_hash_hi;   /* tg_style_pair_hash of the palette file this goes with: low word, high word */
} tg_style_ext;

typedef struct {
    uint32_t magic, version;
    tg_style_ext ext;
} tg_style_ext_file;

#endif
