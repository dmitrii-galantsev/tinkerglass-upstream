// The hold's four-antenna level records and FIFO on the host: CP prelude scaling, raw fallback and layout.
// Run: pnpm test (or tsx --test mods/analog/test/hold_levels.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const VIEW = join(DIR, "../view");
const GEN = join(DIR, "../gen");
const BIN = tmpDir("tg-hold-levels-");

before(() => {
  execFileSync("cc", [
    "-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", VIEW, "-I", GEN,
    "-o", join(BIN, "hold_levels_test"), join(DIR, "hold_levels_test.c"), join(VIEW, "hold_levels.c"),
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("hold levels: CP prelude, raw IQ8X4 fallback, 48-byte record and FIFO creation", () => {
  const r = spawnSync(join(BIN, "hold_levels_test"), { encoding: "utf8", timeout: 30_000 });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
