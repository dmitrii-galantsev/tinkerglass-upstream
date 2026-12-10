// analog_view -o (iqrec_test.c): a recording read as -r reads it comes out of -o byte for byte, and a stalled
// writer drops whole frames and counts them.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-iqrec-");

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-pthread", "-DIQREC_TEST",
    "-I", resolve(DIR, "../view"),
    "-o", join(BIN, "iqrec_test"), join(DIR, "iqrec_test.c"), resolve(DIR, "../view/iqrec.c"), "-lpthread",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("-o writes the frames -r reads, byte for byte; a full ring drops whole frames and counts them", () => {
  const r = spawnSync(join(BIN, "iqrec_test"), [BIN], { encoding: "utf8", timeout: 15000 });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
