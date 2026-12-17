// SPDX-License-Identifier: AGPL-3.0-or-later
/* PICK's model: scan-results parsing, the rows, the keys and the digit editor's clamps. */
#include <stdio.h>
#include <string.h>
#include "../hud/fh_pick.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); putchar('\n'); fails++; } } while (0)

static void parse(void) {
    fh_chan c[FH_PICK_CHANS];
    const char *text = "# band ch freq_mhz nf_hex rms est_dbm hit\n"
                       "A 1 5865 0x0000 12.00 -80 0\n"
                       "R 2 5695 0x00e1 900.00 -48 1\n"
                       "F 1 5740 0x010e 300.50 -60 0\n"
                       "B 4 5790 0x0000 300.50 320.00 1 1 -59 0\n"
                       "L 1 5333 0x0000 999.00 -40 0\n"
                       "X 9 5800 0x0000 999.00 -40 0\n"
                       "junk\n"
                       "R 1 5658 0x0000 not -90 0";
    const int n = fh_pick_parse(text, c, FH_PICK_CHANS);
    CHECK(n == 5, "five channels in the band (%d)", n);
    CHECK(c[0].mhz == 5695 && c[0].band == 'R' && c[0].ch == 2 && c[0].video && c[0].dbm == -48, "strongest first, with video");
    CHECK(c[1].mhz == 5790 && c[1].rms == 320 && c[1].dbm == -59, "the long layout: the larger rms, est_dbm second to last");
    CHECK(c[2].mhz == 5740 && c[4].mhz == 5658 && c[4].rms == 0, "then by level");
    CHECK(fh_pick_parse(text, c, 2) == 2, "at most max");
    CHECK(fh_pick_parse("R 2 5695 0 9 -48 0\nE 1 5695 0 9 -48 1\n", c, FH_PICK_CHANS) == 1 && c[0].video, "one row a frequency, video kept");
    CHECK(fh_pick_parse("", c, FH_PICK_CHANS) == 0 && fh_pick_parse(NULL, c, FH_PICK_CHANS) == 0, "nothing");
}

static void rows_keys(void) {
    fh_pick p;
    int kind[FH_PICK_ROWS], idx[FH_PICK_ROWS], mhz = 0;
    fh_pick_init(&p, 0, 40);
    CHECK(p.width == 10 && !p.last_mhz && fh_pick_rows(&p, kind, idx) == 3, "no channel: Search, Type, Width");
    fh_pick_home(&p);
    CHECK(kind[p.sel] == FH_PR_SEARCH, "home on Search when there is nothing to take");
    CHECK(fh_pick_key(&p, TG_UI_OK, &mhz) == FH_PICK_SEARCH, "OK on Search");
    p.search_off = 1;
    CHECK(fh_pick_rows(&p, kind, idx) == 2 && kind[0] == FH_PR_TYPE && kind[1] == FH_PR_WIDTH, "no Search row while hold-only");
    CHECK(fh_pick_key(&p, TG_UI_OK, &mhz) == FH_PICK_NONE && p.editing, "OK on Type edits the channel");
    p.editing = 0;
    p.search_off = 0;
    p.search_s = 3;
    CHECK(fh_pick_key(&p, TG_UI_OK, &mhz) == FH_PICK_NONE, "nor a search already running");

    fh_pick_init(&p, 5806, 20);
    p.nchan = fh_pick_parse("R 2 5695 0 900 -48 1\nF 1 5740 0 300 -60 0\n", p.chan, FH_PICK_CHANS);
    const int n = fh_pick_rows(&p, kind, idx);
    CHECK(n == 6 && kind[0] == FH_PR_LAST && kind[1] == FH_PR_SEARCH && kind[2] == FH_PR_CHAN && idx[3] == 1 &&
          kind[4] == FH_PR_TYPE && kind[5] == FH_PR_WIDTH, "Last, Search, the channels, Type, Width");
    fh_pick_home(&p);
    CHECK(p.sel == 0 && fh_pick_key(&p, TG_UI_OK, &mhz) == FH_PICK_TAKE && mhz == 5806, "home on Last; OK takes it");
    fh_pick_key(&p, TG_UI_DOWN, &mhz);
    fh_pick_key(&p, TG_UI_DOWN, &mhz);
    fh_pick_key(&p, TG_UI_DOWN, &mhz);
    CHECK(fh_pick_key(&p, TG_UI_OK, &mhz) == FH_PICK_TAKE && mhz == 5740, "a found channel");
    CHECK(fh_pick_key(&p, TG_UI_LEFT, &mhz) == FH_PICK_NONE, "Left on a channel does nothing");
    fh_pick_key(&p, TG_UI_UP, &mhz);
    fh_pick_key(&p, TG_UI_UP, &mhz);
    fh_pick_key(&p, TG_UI_UP, &mhz);
    fh_pick_key(&p, TG_UI_UP, &mhz);
    CHECK(kind[p.sel] == FH_PR_WIDTH, "Up wraps to Width");
    CHECK(fh_pick_key(&p, TG_UI_RIGHT, &mhz) == FH_PICK_WIDTH && p.width == 10, "Right changes the width");
    CHECK(fh_pick_key(&p, TG_UI_LEFT, &mhz) == FH_PICK_WIDTH && p.width == 20, "and Left back");
    CHECK(fh_pick_key(&p, TG_UI_BACK, &mhz) == FH_PICK_BACK && fh_pick_key(&p, TG_UI_EXIT, &mhz) == FH_PICK_EXIT, "Back, exit");
}

static void editor(void) {
    fh_pick p;
    int kind[FH_PICK_ROWS], idx[FH_PICK_ROWS], mhz = 0;
    fh_pick_init(&p, 5917, 10);
    const int n = fh_pick_rows(&p, kind, idx);
    p.sel = n - 2;
    CHECK(fh_pick_key(&p, TG_UI_OK, &mhz) == FH_PICK_NONE && p.editing && p.edit_mhz == 5917 && p.digit == 2, "OK on Type edits the tens");
    fh_pick_key(&p, TG_UI_UP, &mhz);
    fh_pick_key(&p, TG_UI_UP, &mhz);
    CHECK(p.edit_mhz == 5937, "Up adds ten");
    fh_pick_key(&p, TG_UI_LEFT, &mhz);
    for (int i = 0; i < 5; i++) fh_pick_key(&p, TG_UI_UP, &mhz);
    CHECK(p.edit_mhz == 5969, "clamped at 5969");
    fh_pick_key(&p, TG_UI_LEFT, &mhz);
    for (int i = 0; i < 3; i++) fh_pick_key(&p, TG_UI_DOWN, &mhz);
    CHECK(p.edit_mhz == 5470, "clamped at 5470");
    fh_pick_key(&p, TG_UI_LEFT, &mhz);
    CHECK(p.digit == 3, "Left wraps to the ones");
    fh_pick_key(&p, TG_UI_UP, &mhz);
    CHECK(fh_pick_key(&p, TG_UI_BACK, &mhz) == FH_PICK_NONE && !p.editing, "Back cancels the editor, not the screen");
    CHECK(p.edit_mhz == 5917, "and puts the channel back");
    fh_pick_key(&p, TG_UI_OK, &mhz);
    fh_pick_key(&p, TG_UI_RIGHT, &mhz);
    fh_pick_key(&p, TG_UI_DOWN, &mhz);
    CHECK(fh_pick_key(&p, TG_UI_OK, &mhz) == FH_PICK_TAKE && mhz == 5916 && !p.editing, "OK takes the typed channel");
    const uint32_t h = fh_pick_hash(&p);
    p.take_s = 4;
    CHECK(fh_pick_hash(&p) != h, "the hash follows what is drawn");
}

int main(void) {
    parse();
    rows_keys();
    editor();
    puts(fails ? "fh_pick: FAILED" : "fh_pick: ok");
    return fails != 0;
}
