// SPDX-License-Identifier: AGPL-3.0-or-later
/* The screens beside the hunt (standalone design 4): PICK, the channel list; TAKE, while the radio is being taken; and a
 * note that ends the app (another mod holds the radio). The model, its keys and its drawing; app/fh_flow.c drives it. */
#ifndef FH_PICK_H
#define FH_PICK_H
#include <stdint.h>
#include "tg_ui.h"
#include "fh_raster.h"

#define FH_PICK_CHANS 7
#define FH_PICK_ROWS (4 + FH_PICK_CHANS)
#define FH_PICK_MIN_MHZ 5470
#define FH_PICK_MAX_MHZ 5969

enum { FH_SCR_PICK, FH_SCR_TAKE, FH_SCR_NOTE };
enum { FH_PR_LAST, FH_PR_SEARCH, FH_PR_CHAN, FH_PR_TYPE, FH_PR_WIDTH };
enum { FH_TONE_NONE, FH_TONE_AMBER, FH_TONE_RED };
/* what a key asks for */
enum { FH_PICK_NONE, FH_PICK_TAKE, FH_PICK_SEARCH, FH_PICK_WIDTH, FH_PICK_BACK, FH_PICK_EXIT };

/* a line of analog's scan-results.txt; video: the search saw video lines there */
typedef struct { char band; int ch, mhz, dbm, video; double rms; } fh_chan;

typedef struct {
    int screen;
    int nchan;
    fh_chan chan[FH_PICK_CHANS];
    int age_min;                /* of the search results; -1 none */
    int last_mhz, width;        /* the remembered channel (0 none) and the width the next take asks for */
    int search_s;               /* -1 idle, else seconds since the search was asked for */
    int search_off;             /* the radio is leased, or something of analog's own is on it */
    int leased;                 /* opened from the hunt: Back goes back to it */
    int sel;                    /* a row index of fh_pick_rows */
    int editing, edit_mhz, edit_was, digit;
    int take_mhz, take_bw, take_s;
    char note[24], detail[40];
    int tone;
} fh_pick;

/* Parses scan-results.txt ("band ch freq_mhz nf rms [rms3 pk2 pk3] est_dbm hit", '#' comments) into the strongest
 * channels by rms, at most max, one per frequency. Returns the count. */
int fh_pick_parse(const char *text, fh_chan *out, int max);
void fh_pick_init(fh_pick *p, int last_mhz, int width);
/* The rows as shown: kind (FH_PR_*) and, for channels, the index into chan. Returns the count. */
int fh_pick_rows(const fh_pick *p, int kind[FH_PICK_ROWS], int idx[FH_PICK_ROWS]);
/* Puts the selection on Last, else the first channel, else Search. */
void fh_pick_home(fh_pick *p);
/* A key on the PICK screen. FH_PICK_TAKE: *mhz is the channel (p->width the width); FH_PICK_WIDTH: p->width changed;
 * FH_PICK_BACK: Back outside the digit editor. */
int fh_pick_key(fh_pick *p, int key, int *mhz);
/* Changes whenever what is drawn would. */
uint32_t fh_pick_hash(const fh_pick *p);
/* Draws the whole screen (opaque) for p->screen. icon_buf: FH_ICON_BUF squared bytes of scratch. */
void fh_pick_draw(const fh_pick *p, fh_canvas *c, tg_ui *ui, uint8_t *icon_buf);
#endif
