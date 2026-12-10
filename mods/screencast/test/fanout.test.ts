// The fan-out (bridge/fanout.c) with fake sources: one open for three viewers, the same frames to
// all of them, a slow viewer that skips alone, the caps and the source rules, the ring's caps.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;
const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "../../..");
const TMP = mkdtempSync(join(tmpdir(), "screencast-fanout-"));
const BIN = join(TMP, "fanout");

before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-pthread",
    "-I", resolve(HERE, "../bridge"), "-I", join(ROOT, "device/lib/usbvideo"), "-I", join(ROOT, "device/sdk"),
    "-o", BIN, resolve(HERE, "fanout_test.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

for (const [what, arg, out] of [
  ["three viewers share one open and its frames; the caps and the end", "shared", "fanout shared ok"],
  ["a viewer that stops reading skips alone and resumes at a key frame", "slow", "fanout slow ok"],
  ["the drone source's one shape, its cap and the one-source rule", "nv12", "fanout nv12 ok"],
  ["low memory refuses a viewer with its reason", "memory", "fanout memory ok"],
] as const) {
  test(what, () => {
    assert.equal(execFileSync(BIN, [arg], { timeout: 30000, stdio: ["ignore", "pipe", "ignore"] }).toString().trim(), out);
  });
}
