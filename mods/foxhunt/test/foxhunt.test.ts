// The fox hunt's core in the simulated world: conventions, calibration, estimator, ring, range.
// Run: pnpm test (or tsx --test mods/foxhunt/test/foxhunt.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-foxhunt-");
const CC = ["-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11"];

before(() => {
  execFileSync("cc", [...CC, "-o", join(BIN, "fh_math_test"), join(DIR, "fh_math_test.c"), "-lm"], { stdio: "inherit" });
  execFileSync("cc", [...CC, "-fopenmp", "-o", join(BIN, "fh_eval"), join(DIR, "fh_eval.c"), "-lm"], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("conventions, harmonics, ring and range", () => {
  const r = spawnSync(join(BIN, "fh_math_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});

test("calibration learns the patterns and the estimator finds the transmitter (simulated)", () => {
  const r = spawnSync(join(BIN, "fh_eval"), ["6", "20", "check"], { encoding: "utf8", env: { ...process.env, LAYOUT: "1", OMP_NUM_THREADS: "4" } });
  assert.equal(r.status, 0, `the simulation failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
