// SPDX-License-Identifier: AGPL-3.0-or-later
/* Unit tests for spectrum.h: frequency sorting, Sparrow2 tunable filter, cleanest picker, and seqlocked mmap IPC. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../spectrum.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    /* 1. Common bands (A B E F R): 39 unique tunable frequencies, strictly ascending */
    analog_spec_t s;
    spec_build_table(&s, 1);
    CHECK(s.common == 1 && s.count == 39);
    CHECK(s.freq[0] == 5645 && s.freq[s.count - 1] == 5945);
    int found_5880 = 0;
    for (int i = 0; i < s.count; i++) {
        CHECK(s.freq[i] >= SPEC_RADIO_MIN && s.freq[i] <= SPEC_RADIO_MAX);
        if (i > 0) CHECK(s.freq[i] > s.freq[i - 1]);
        if (s.freq[i] == 5880) {
            /* Raceband R7 wins over F8 on shared 5880 MHz */
            CHECK(SPEC_BANDS_LETTER[s.band[i]] == 'R' && s.ch[i] == 6);
            found_5880 = 1;
        }
    }
    CHECK(found_5880);

    /* 2. All tunable channels (5472..5967 MHz): 63 unique frequencies, skips untunable L1-L4 / D1-D3 / U1-U7 / H8 / X */
    spec_build_table(&s, 0);
    CHECK(s.common == 0 && s.count == 63);
    CHECK(s.freq[0] == 5473 && s.freq[s.count - 1] == 5953);
    for (int i = 0; i < s.count; i++) {
        CHECK(s.freq[i] >= SPEC_RADIO_MIN && s.freq[i] <= SPEC_RADIO_MAX);
        if (i > 0) CHECK(s.freq[i] > s.freq[i - 1]);
        if (SPEC_BANDS_LETTER[s.band[i]] == 'L') CHECK(s.ch[i] >= 4); /* L1-L4 excluded */
    }

    /* 3. Cleanest channel selection (lowest dbm, tie-break by lowest peak) */
    CHECK(spec_cleanest(&s) == -1);
    s.dbm[5] = -80; s.peak[5] = -76; s.valid[5] = 1;
    s.dbm[10] = -92; s.peak[10] = -85; s.valid[10] = 1;
    s.dbm[20] = -92; s.peak[20] = -89; s.valid[20] = 1;
    CHECK(spec_cleanest(&s) == 20);

    /* 4. Seqlocked mmap round-trip + sequence preservation across writer reopen */
    char path[] = "/tmp/tg-spec-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    analog_spec_writer_t w;
    analog_spec_reader_t r;
    CHECK(analog_spec_writer_open(&w, path, 1, 0x1111ull) == 0);
    analog_spec_reader_init(&r, path);

    spec_build_table(&s, 1);
    s.req_id = 0x1111ull;
    s.sweeps = 2;
    s.cursor = 7;
    s.dbm[7] = -64;
    s.peak[7] = -60;
    s.valid[7] = 1;
    analog_spec_write(&w, &s);

    analog_spec_t out = { 0 };
    CHECK(analog_spec_read(&r, &out) == 1);
    CHECK(out.common == 1 && out.count == 39 && out.sweeps == 2 && out.cursor == 7 && out.req_id == 0x1111ull);
    CHECK(out.valid[7] == 1 && out.dbm[7] == -64 && out.peak[7] == -60);
    const uint32_t prev_seq = out.seq;
    analog_spec_writer_close(&w);

    /* Reopening the same file must preserve and advance seq (no reset to 0 / ABA tear) */
    CHECK(analog_spec_writer_open(&w, path, 0, 0x2222ull) == 0);
    CHECK(analog_spec_read(&r, &out) == 1);
    CHECK(out.seq > prev_seq && out.req_id == 0x2222ull && out.common == 0 && out.count == 63);
    analog_spec_writer_close(&w);
    analog_spec_reader_close(&r);
    unlink(path);

    if (fails) printf("%d failure(s)\n", fails);
    return fails != 0;
}
