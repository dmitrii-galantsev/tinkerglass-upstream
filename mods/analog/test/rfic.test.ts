// The gain's SPI transactions, on the host: the register words, the codes, and the plan of one change.
// Run: pnpm test (or tsx --test mods/analog/test/rfic.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = mkdtempSync(join(tmpdir(), "tg-rfic-"));

before(() => {
  execFileSync("cc", [
    "-O2", "-Wall", "-Wextra", "-std=gnu11",
    "-o", join(BIN, "rfic_test"), join(DIR, "rfic_test.c"),
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("the gain's transactions are the radio chip's", () => {
  const r = spawnSync(join(BIN, "rfic_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
