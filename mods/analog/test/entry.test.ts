// The analog entry decision table on the host: decide() over text buffers,
// exactly as the worker reads the files on the goggles.
// Run: pnpm test (or tsx --test mods/analog/test/entry.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { readFileSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-entry-");

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-std=gnu11",
    "-I", join(DIR, "../../../device/sdk"), "-I", join(DIR, "../gen"),
    "-o", join(BIN, "entry_test"), join(DIR, "entry_test.c"), "-lm",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("aircraft entry, recording refusal and foreground release", () => {
  const r = spawnSync(join(BIN, "entry_test"), { cwd: BIN, encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});

test("a film pill needs the core.display that draws it and leaves pills out", async () => {
  const { satisfies } = await import("semver");
  const analog = JSON.parse(readFileSync(join(DIR, "../mod.json"), "utf8"));
  const display = JSON.parse(readFileSync(join(DIR, "../../../device/core/display/mod.json"), "utf8"));
  assert.ok(analog.home.pills.includes("film"));
  assert.ok(analog.requires?.["core.display"] && !satisfies("1.0.0", analog.requires["core.display"]), "an older core.display would do");
  assert.ok(satisfies(display.version, analog.requires["core.display"]), "this tree's core.display is too old");
});

test("keep_raw is off by default: a take's fields go once its MP4 checks out", () => {
  const mod = JSON.parse(readFileSync(join(DIR, "../mod.json"), "utf8"));
  assert.equal(mod.config.keep_raw.default, false);
});
