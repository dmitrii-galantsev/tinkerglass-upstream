// The palette file and the style file beside it are installed one after the other. A loader never keeps a mix of two
// themes' files, however the two renames fall between its reads. Run: pnpm test
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdirSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../../host/testing.ts";
import { tmpDir } from "../../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../../..");
const TMP = tmpDir("tg-pair-race-");
const BIN = join(TMP, "pair-race");

before(() => {
  execFileSync("cc", [
    "-DTG_HOST", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-format-truncation", "-std=gnu11",
    "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"), "-I", join(REPO, "device/lib/ui"),
    "-o", BIN, join(REPO, "device/lib/ui/test/pair_race_driver.c"), join(REPO, "device/lib/ui/ui.c"),
    join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c"), "-lm", "-lpthread",
  ], { stdio: "inherit" });
});
after(() => rmSync(TMP, { recursive: true, force: true }));

test("a loader polling while a writer alternates two themes never holds half of one and half of the other", () => {
  const root = join(TMP, "root"), run = join(root, "data/tinkerglass/run");
  mkdirSync(join(run, "ui"), { recursive: true });
  mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
  const p = spawnSync(BIN, [], {
    env: { ...process.env, TG_ROOT: root, TG_RUN_ROOT: run, TG_UI_FONTS: join(REPO, "device/lib/ui/font") },
    encoding: "utf8", timeout: 60000,
  });
  assert.equal(p.status, 0, p.stdout + p.stderr);
  assert.equal(p.stdout, "torn=0 both=1 changed=1\n");
});
