// The no-signal idle rules on the host: idle_timeout_s parsing, the no-signal verdict, the timer and
// the wake key. Run: pnpm test (or npx tsx --test mods/analog/test/idle.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-analog-idle-");

before(() => {
  execFileSync("cc", [
    "-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
    "-o", join(BIN, "idle_test"), join(DIR, "idle_test.c"),
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("idle: timeout parsing, no-signal detection, timer and wake key", () => {
  const r = spawnSync(join(BIN, "idle_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
