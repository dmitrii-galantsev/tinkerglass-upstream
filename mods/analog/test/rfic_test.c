// SPDX-License-Identifier: AGPL-3.0-or-later
/* The gain's SPI transactions on the host: the register words, the code steps and the plan of one change.
 * Run: pnpm test (or tsx --test mods/analog/test/rfic.test.ts) */
#include "../view/rfic.h"

#include <stdio.h>
#include <stdlib.h>

static int fails;

static void eq(const char *what, unsigned long got, unsigned long want) {
    if (got == want) return;
    fprintf(stderr, "rfic: %s: got 0x%lx, want 0x%lx\n", what, got, want);
    fails++;
}

int main(void) {
    eq("base ch0", rfic_base(0), 0x52008800u);
    eq("base ch1", rfic_base(1), 0x52009000u);
    eq("trg ch0", rfic_trg(0), 0x00a42001u);
    eq("trg ch1", rfic_trg(1), 0x00a42021u);

    eq("steps 0 dB", (unsigned long)rfic_steps(0), 0);
    eq("steps +1 dB", (unsigned long)rfic_steps(1), 1);
    eq("steps +20 dB", (unsigned long)rfic_steps(20), 10);
    eq("steps -19 dB", (unsigned long)-rfic_steps(-19), 10);
    eq("steps -1 dB", (unsigned long)-rfic_steps(-1), 1);

    /* each chip steps from its own code; bit 6 (about 7 dB) is the search's and stays */
    eq("code up", rfic_code(0x09u, 10), 0x13u);
    eq("code down", rfic_code(0x0cu, -3), 0x09u);
    eq("code keeps bit 6", rfic_code(0x45u, 10), 0x4fu);
    eq("code keeps bit 6 at the bottom", rfic_code(0x45u, -10), 0x40u);
    eq("code clamps at the top", rfic_code(0x48u, 40), 0x40u | RFIC_TOP);
    eq("code clamps at 0", rfic_code(0x02u, -10), 0x00u);
    eq("code from above the top", rfic_code(0x1eu, 0), RFIC_TOP);

    /* one change on the antenna chip: r25, r2d, each with its control word, trigger and clear */
    static const struct { uint32_t off, val; } want[RFIC_WRITES] = {
        { 0x10u, 0x00000780u }, { 0x14u, 0x2513u }, { 0x1cu, 0x00a42021u }, { 0x50u, RFIC_ST_WRITE },
        { 0x10u, 0x00000780u }, { 0x14u, 0x2d14u }, { 0x1cu, 0x00a42021u }, { 0x50u, RFIC_ST_WRITE },
    };
    rfic_w_t plan[RFIC_WRITES];
    eq("plan length", rfic_plan_apply(1, 0x13u, 0x14u, plan, RFIC_WRITES), RFIC_WRITES);
    for (unsigned i = 0; i < RFIC_WRITES; i++) {
        eq("plan addr", plan[i].addr, 0x52009000u + want[i].off);
        eq("plan val", plan[i].val, want[i].val);
    }

    rfic_w_t w[RFIC_WORDS_MAX];
    eq("read length", rfic_seq_read(0, RFIC_REG_GAIN, w, RFIC_WORDS_MAX), 3u);
    eq("read ctl", w[0].val, 0x00c00781u);
    eq("read dat", w[1].val, 0x8000u | (RFIC_REG_GAIN << 8));
    eq("read trg", w[2].val, 0x00a42001u);
    eq("idle", rfic_seq_idle(0, w, 1), 1u);
    eq("idle val", w[0].val, 0x00000780u);

    if (fails) { fprintf(stderr, "rfic: %d failed\n", fails); return 1; }
    printf("rfic test: ALL PASS\n");
    return 0;
}
