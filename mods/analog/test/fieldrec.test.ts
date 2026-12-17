// The fields writer on the host (fieldrec_test.c): the file's headers and planes, the chroma pairs, the counter,
// the sidecar, and what ends a recording: the request file gone, DJI's clip gone, a full ring.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const ROOT = resolve(DIR, "../../..");
const BIN = mkdtempSync(join(tmpdir(), "tg-fieldrec-"));

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-pthread", "-DFIELD_REC_TEST",
    "-I", join(ROOT, "device/sdk"), "-I", resolve(DIR, "../view"), "-I", join(DIR, "../gen"),
    "-Wl,--wrap=fstatfs,--wrap=fstatvfs,--wrap=write,--wrap=sync_file_range,--wrap=posix_fadvise,--wrap=fdatasync",
    "-o", join(BIN, "fieldrec_test"), join(DIR, "fieldrec_test.c"), resolve(DIR, "../view/fieldrec.c"), "-lpthread",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

const SCENARIOS: [string, string][] = [
  ["layout", "on-disk header and slot sizes"],
  ["collision", "an existing marker survives recording and stop"],
  ["taken", "an occupied fields filename keeps both takes"],
  ["full", "insufficient headroom creates no fields file"],
  ["unmounted", "the directory under an absent card is not a recording destination"],
  ["ioerror", "a partial failed write is the final field, never followed by a retry"],
  ["record", "DJI_nnnn pairing, headers and planes, the chroma pairs, the sidecar, the stop"],
  ["drops", "a stalled card: the ring fills, 8 of 40 fields dropped, every held field written after"],
  ["prompt", "a field goes to the card when it arrives, not at the next poll"],
  ["behind", "written fields are synced and leave the page cache a few MB behind the newest"],
  ["stale", "an old request with no recent movie creates no files"],
  ["restart", "a request older than that while DJI's clip grows: kept, and the fields file joins the clip"],
  ["noname", "DJI's clip never appears: the recording ends by itself, no sidecar"],
  ["djistop", "DJI's clip stops growing: the recording ends with it and its sidecar gets the end"],
  ["raw", "standalone raw takes the next TAKE- number in our own folder, never a DCF name, and needs no stock movie"],
  ["avc", "H.264 records raw fields under its own name and asks for a conversion in the sidecar"],
  ["preroll", "raw selected: the take starts with the field after the press, also those before the writer saw it"],
  ["preroll-avc", "H.264 selected: the same, and the sidecar asks for a conversion"],
  ["parts", "on FAT32 a take past analog_rec_part_mb goes on under the next number, each part with continues= and its own end"],
  ["parts-exfat", "on exFAT the same take stays one file"],
  ["rollover", "DJI's next clip in a new 101MEDIA: the fields join it there and no stray own file is left"],
  ["rollover-current", "with 101MEDIA already there the clip is looked for in it, not in 100MEDIA"],
];

for (const [scenario, what] of SCENARIOS) {
  test(`${scenario}: ${what}`, () => {
    const dir = mkdtempSync(join(tmpdir(), `tg-fieldrec-${scenario}-`));
    try {
      const r = spawnSync(join(BIN, "fieldrec_test"), [scenario, dir], { encoding: "utf8", timeout: 15000 });
      assert.equal(r.status, 0, `${scenario} failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
      if (scenario === "avc") assert.match(r.stderr, /65 written, 0 dropped, ring peak [1-9]/);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });
}
