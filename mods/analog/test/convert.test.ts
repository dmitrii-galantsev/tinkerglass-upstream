// The converter on the host (convert_test.c, hwenc.c's fake encoder): the queue on the card, the check before the
// raw fields go, a stop, a kill, a full card, and the MP4's times against tg analog-export's timeline.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { closeSync, fstatSync, mkdtempSync, openSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { FieldsReader, frameBytes, FLD_LINES } from "../../../host/core/src/analog.ts";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const ROOT = resolve(DIR, "../../..");
const BIN = mkdtempSync(join(tmpdir(), "tg-convert-"));

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-pthread", "-DFIELD_REC_TEST",
    "-I", join(ROOT, "device/sdk"), "-I", resolve(DIR, "../view"), "-I", join(DIR, "../gen"),
    "-Wl,--wrap=fstatvfs,--wrap=fdatasync,--wrap=unlinkat,--wrap=openat,--wrap=posix_fadvise",
    "-o", join(BIN, "convert_test"), join(DIR, "convert_test.c"), resolve(DIR, "../view/convert.c"), resolve(DIR, "../view/hwenc.c"), "-lpthread",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

const SCENARIOS: [string, string][] = [
  ["queue", "oldest first; no convert=1, converted= or three failures: skipped; a cut take without end= converts its complete fields"],
  ["holes", "a take with holes: the sidecar counts pictures and holes"],
  ["delete", "keep_raw off: the fields go after a verified MP4"],
  ["keep", "keep_raw on: the fields stay"],
  ["syncfail", "a failed sync of the MP4: raw kept, no MP4, a failure line, none after the third"],
  ["order", "the fields never go before the sidecar is synced; an MP4 already there is checked and finished"],
  ["verify", "a truncated MP4, an unpublished fragment, a flipped sample size, a count or a duration off: refused"],
  ["kill", "killed mid-take: the next start resumes at the last fragment and makes the same MP4 as a run that was not killed"],
  ["stop", "a stop: out within 300 ms, a consistent part, no failure, resumed and finished by the next start"],
  ["params", "a resumed encoder with other parameters: the take is converted again from the start"],
  ["closed", "the preload gone: the converter ends"],
  ["tries", "three tries that crashed before they published anything: the take is given up and reported"],
  ["cut", "tries cut after they published fragments are not failures: a long take converts across sessions"],
  ["readstop", "a stop while a part is read back keeps the part and counts no try"],
  ["failstop", "an encoder failure while a stop comes: a stop, no failure line"],
  ["checkstop", "a stop during the check keeps the part; the next start only checks it"],
  ["noencoder", "an encoder that cannot start: a failure of the take, given up after three"],
  ["early", "a stop before the libraries load: they are not loaded"],
  ["pace", "after a stall the pace starts again"],
  ["reclaim", "keep_raw off: fields of a converted take whose MP4 checks out are removed, others kept"],
  ["logcap", "service.log is cut at its limit when the service does not run"],
  ["cache", "the MP4's pages are dropped behind the writer and the read-back"],
  ["drain", "the converter reads what the preload sent before it ends, so its last lines arrive"],
  ["full", "too little space: no part file, raw kept, not a failure"],
];

function scenario(name: string, dir: string, env: NodeJS.ProcessEnv = {}) {
  const r = spawnSync(join(BIN, "convert_test"), [name, dir], { encoding: "utf8", timeout: 30000, env: { ...process.env, ...env } });
  assert.equal(r.status, 0, `${name} failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
  return r;
}

for (const [name, what] of SCENARIOS) {
  test(`${name}: ${what}`, () => {
    const dir = mkdtempSync(join(tmpdir(), `tg-convert-${name}-`));
    try {
      const r = scenario(name, dir);
      if (name === "kill") assert.match(r.stderr, /TAKE-0001: resumed at field 30\n/);
      if (name === "stop") assert.match(r.stderr, /TAKE-0001: resumed at field \d+\n/);
      if (name === "params") assert.match(r.stderr, /resumed at field 30\n[\s\S]*parameters differ, from the start/);
    } finally { rmSync(dir, { recursive: true, force: true }); }
  });
}

const ffprobe = spawnSync("ffprobe", ["-version"], { stdio: "ignore" }).status === 0;

test("the MP4's picture times are tg analog-export's timeline, NTSC and PAL", { skip: !ffprobe }, () => {
  const dir = mkdtempSync(join(tmpdir(), "tg-convert-timing-"));
  try {
    scenario("timing", dir);
    // TAKE-0003: a field that comes late just before a dropped one keeps its place; the repeat goes to the hole
    for (const [take, lines, units] of [["TAKE-0001", FLD_LINES.ntsc, 1001], ["TAKE-0002", FLD_LINES.pal, 1], ["TAKE-0003", FLD_LINES.pal, 1]] as const) {
      const fd = openSync(join(dir, `${take}.TG.FLD`), "r");
      const expected: number[] = [];
      try {
        const reader = new FieldsReader(fd, fstatSync(fd).size);
        const buf = Buffer.alloc(frameBytes(FLD_LINES.pal));
        let m = reader.next(buf);
        const timeline = reader.timeline(m!);
        for (let frames = 0; m; m = reader.next(buf)) { frames += timeline.add(m); expected.push(frames - 1); }
      } finally { closeSync(fd); }
      const info = JSON.parse(execFileSync("ffprobe", ["-v", "error", "-show_streams", "-show_packets", "-of", "json", join(dir, `${take}.MP4`)], { encoding: "utf8" }));
      assert.equal(info.streams[0].time_base, lines === FLD_LINES.pal ? "1/50" : "1/60000");
      assert.deepEqual(info.packets.map((p: { pts: number }) => p.pts / units), expected, take);
      assert.ok(expected.at(-1)! > expected.length - 1, "the take has holes");
      if (take === "TAKE-0003") assert.deepEqual(expected.slice(0, 4), [0, 1, 2, 4]);
    }
  } finally { rmSync(dir, { recursive: true, force: true }); }
});

const codecs = ffprobe && spawnSync("ffmpeg", ["-version"], { stdio: "ignore" }).status === 0;
test("playable: geometry, aspect, hole and decoded pixels with a real H.264 picture", { skip: !codecs }, () => {
  const dir = mkdtempSync(join(tmpdir(), "tg-convert-play-"));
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
    scenario("timing", dir, { TG_FAKE_ENC_BUFFER: fixture });
    const file = join(dir, "TAKE-0001.MP4");
    const info = JSON.parse(execFileSync("ffprobe", ["-v", "error", "-show_streams", "-show_packets", "-of", "json", file], { encoding: "utf8" }));
    assert.equal(info.streams[0].codec_name, "h264");
    assert.equal(info.streams[0].display_aspect_ratio, "4:3");
    assert.equal(info.packets.length, 70);
    const hashes = ff("-i", file, "-fps_mode", "passthrough", "-f", "framemd5", "pipe:1").toString().split("\n").filter(l => l.startsWith("0,"));
    const expected = execFileSync("ffmpeg", ["-v", "error", "-f", "h264", "-i", "pipe:0", "-f", "framemd5", "pipe:1"], { input: au, encoding: "utf8" }).trim().split(",").at(-1)!.trim();
    assert.equal(hashes.length, 70);
    assert.ok(hashes.every(l => l.endsWith(expected)));
  } finally { rmSync(dir, { recursive: true, force: true }); }
});
