// The fields writer on the host (fieldrec_test.c): the file's headers and planes, the chroma pairs, the counter,
// the sidecar, and what ends a recording: the request file gone, DJI's clip gone, a full ring.
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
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
    "-I", join(ROOT, "device/sdk"), "-I", resolve(DIR, "../view"),
    "-Wl,--wrap=fstatfs,--wrap=fstatvfs,--wrap=write,--wrap=sync_file_range,--wrap=posix_fadvise",
    "-o", join(BIN, "fieldrec_test"), join(DIR, "fieldrec_test.c"), resolve(DIR, "../view/fieldrec.c"), resolve(DIR, "../view/hwenc.c"), "-lpthread",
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
  ["avc", "standalone MP4 owns its name, timer and end marker"],
  ["fallback", "an encoder that cannot start: the take records raw fields under the same number and says so"],
  ["preroll", "raw selected: the take starts with the field after the press, also those before the writer saw it"],
  ["standby", "H.264 selected: the encoder waits before the press, the take starts at the press, a new one waits after"],
  ["crash", "an encoder killed mid-take leaves the picture able to record again"],
  ["avc-backlog", "stopping drains every accepted field and reports those the ring rejected"],
];

for (const [scenario, what] of SCENARIOS) {
  test(`${scenario}: ${what}`, () => {
    const dir = mkdtempSync(join(tmpdir(), `tg-fieldrec-${scenario}-`));
    try {
      const r = spawnSync(join(BIN, "fieldrec_test"), [scenario, dir], { encoding: "utf8", timeout: 15000 });
      assert.equal(r.status, 0, `${scenario} failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
      if (scenario === "avc") assert.match(r.stderr, /65 pictures[\s\S]+65 written, 0 dropped, ring peak [1-9]/);
      if (scenario === "avc-backlog") assert.match(r.stderr, /32 pictures[\s\S]+request ended, 32 written, 8 dropped, ring peak 32 of 32/);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });
}

test("power lost mid-take: the MP4 plays up to its last synced fragment", { skip: !["ffprobe"].every(p => spawnSync(p, ["-version"], { stdio: "ignore" }).status === 0) }, async () => {
  const dir = mkdtempSync(join(tmpdir(), "tg-hold-"));
  try {
    const child = spawn(join(BIN, "fieldrec_test"), ["hold", dir], { stdio: ["ignore", "pipe", "pipe"] });
    let out = "";
    await new Promise<void>((ok, fail) => {
      const timer = setTimeout(() => fail(new Error(`no hold: ${out}`)), 10000);
      child.stdout.on("data", (b) => { out += b; if (out.includes("held")) { clearTimeout(timer); ok(); } });
    });
    child.kill("SIGKILL");
    await new Promise((ok) => child.once("close", ok));
    const info = JSON.parse(execFileSync("ffprobe", ["-v", "error", "-show_packets", "-of", "json", join(dir, "TINKERGLASS/ANALOG/TAKE-0001.MP4")], { encoding: "utf8" }));
    assert.ok(info.packets.length >= 60 && info.packets.length <= 100, `${info.packets.length} pictures`);
  } finally { rmSync(dir, { recursive: true, force: true }); }
});

const codecs = ["ffmpeg", "ffprobe"].every(p => spawnSync(p, ["-version"], { stdio: "ignore" }).status === 0);
for (const [scenario, count] of [["avc", 65], ["crash", 30], ["torn", 30]] as const) {
  test(`playable ${scenario}: frame count, hole, geometry and decoded pixels`, { skip: !codecs }, () => {
    const dir = mkdtempSync(join(tmpdir(), "tg-mux-"));
    try {
      const ff = (...args: string[]) => execFileSync("ffmpeg", ["-v", "error", "-xerror", ...args]);
      const au = ff("-f", "lavfi", "-i", "testsrc2=size=640x480:rate=60000/1001", "-frames:v", "1", "-c:v", "libx264", "-f", "h264", "pipe:1");
      const starts = Array.from(au.toString("latin1").matchAll(/\x00\x00\x00?\x01/g), m => ({ offset: m.index!, len: m[0].length }));
      const data: Buffer[] = [], extra: Buffer[] = [];
      starts.forEach(({ offset, len }, i) => {
        const nal = au.subarray(offset, starts[i + 1]?.offset ?? au.length);
        if (![7, 8].includes(nal[len] & 31)) { data.push(nal); return; }
        const record = Buffer.alloc((20 + nal.length + 3) & ~3);
        [record.length, 1, 1, 0x7f000001, nal.length].forEach((v, i) => record.writeUInt32LE(v, i * 4));
        nal.copy(record, 20); extra.push(record);
      });
      assert.equal(extra.length, 2);
      const payload = Buffer.concat(data), size = Buffer.alloc(4);
      size.writeUInt32LE(payload.length);
      const fixture = join(dir, "output-buffer");
      writeFileSync(fixture, Buffer.concat([size, payload, Buffer.alloc((-payload.length) & 3), ...extra]));
      const r = spawnSync(join(BIN, "fieldrec_test"), [scenario, dir], { encoding: "utf8", timeout: 15000, env: { ...process.env, TG_FAKE_ENC_BUFFER: fixture } });
      assert.equal(r.status, 0, `${r.stdout}${r.stderr}`);
      const file = join(dir, "TINKERGLASS/ANALOG/TAKE-0008.MP4");
      const info = JSON.parse(execFileSync("ffprobe", ["-v", "error", "-show_streams", "-show_packets", "-of", "json", file], { encoding: "utf8" }));
      assert.equal(info.streams[0].codec_name, "h264");
      assert.equal(info.streams[0].display_aspect_ratio, "4:3");
      assert.equal(info.streams[0].time_base, "1/60000");
      assert.equal(info.packets.length, count);
      assert.deepEqual(info.packets.map((p: { pts: number }) => p.pts), Array.from({ length: count }, (_, i) => (i + (i >= 9 ? 2 : 0)) * 1001));
      const hashes = ff("-i", file, "-fps_mode", "passthrough", "-f", "framemd5", "pipe:1").toString().split("\n").filter(l => l.startsWith("0,"));
      const expected = execFileSync("ffmpeg", ["-v", "error", "-f", "h264", "-i", "pipe:0", "-f", "framemd5", "pipe:1"], { input: au, encoding: "utf8" }).trim().split(",").at(-1)!.trim();
      assert.equal(hashes.length, count);
      assert.ok(hashes.every(l => l.endsWith(expected)));
    } finally { rmSync(dir, { recursive: true, force: true }); }
  });
}
