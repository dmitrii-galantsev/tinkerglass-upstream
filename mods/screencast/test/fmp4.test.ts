// The remuxer against a real Annex B stream: the box tree parses back, the init segment carries
// the stream's SPS and PPS, the fragments carry every access unit once, and ffprobe reads the
// result (skipped by name where there is no ffmpeg).
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { accessUnits } from "../web/replay.ts";
import { annexBToSamples, avcC, boxTree, findBox, initSegment, mediaSegment, parseBoxes, patchAvcCLevel, patchInitLevel, type Box } from "../web/viewer/fmp4.ts";

/** A real H.264 Annex B clip, or null where ffmpeg is missing. */
function clip(): Uint8Array | null {
  const dir = mkdtempSync(join(tmpdir(), "tg-fmp4-"));
  const file = join(dir, "clip.h264");
  const enc = spawnSync("ffmpeg", ["-v", "error", "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=30",
    "-t", "1", "-c:v", "libx264", "-profile:v", "high", "-level", "5.2", "-g", "15",
    "-x264-params", "bframes=0:keyint=15:min-keyint=15:scenecut=0", "-pix_fmt", "yuv420p", "-f", "h264", file, "-y"]);
  if (enc.status !== 0) return null;
  return new Uint8Array(readFileSync(file));
}

const haveFfmpeg = spawnSync("ffmpeg", ["-version"], { stdio: "ignore" }).status === 0;
const haveFfprobe = spawnSync("ffprobe", ["-version"], { stdio: "ignore" }).status === 0;
const recorded = haveFfmpeg ? clip() : null;

/** Three access units with SPS, PPS and an IDR slice: what a recording without ffmpeg still carries. */
const synthetic = accessUnits(Uint8Array.from([
  0, 0, 0, 1, 0x67, 0x64, 0x00, 0x34, 0xac, 0, 0, 0, 1, 0x68, 0xee, 0x3c,
  0, 0, 0, 1, 0x65, 0xb8, 1, 2, 3, 0, 0, 0, 1, 0x61, 0x9a, 4, 0, 0, 0, 1, 0x61, 0x9a, 5,
]));

const aus = recorded ? accessUnits(recorded) : synthetic;
const converted = annexBToSamples(aus.map((data, i) => ({ data, ptsUs: 7_000_000 + i * 33_333 })));
const init = initSegment({ sps: converted.sps!, pps: converted.pps!, w: 1920, h: 1080 });
const GROUP = 15;
const segments = Array.from({ length: Math.ceil(converted.samples.length / GROUP) }, (_, i) =>
  mediaSegment(converted.samples.slice(i * GROUP, (i + 1) * GROUP), i + 1, { epochUs: 7_000_000 }));

const cat = (...parts: Uint8Array[]) => {
  const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
  let at = 0;
  for (const p of parts) { out.set(p, at); at += p.length; }
  return out;
};
const kids = (data: Uint8Array, b: Box) => {
  const list = parseBoxes(data, b.data, b.start + b.size);
  // sample entries and avcC's payloads are boxes too, but only structural boxes are checked here
  return list;
};

/** Every structural box of a segment: the sizes of a container's children add up to its payload. */
function checkTree(data: Uint8Array, fail: (why: string) => void) {
  const walk = (b: Box) => {
    if (b.type === "mdat") return;
    const list = parseBoxes(data, b.data, b.start + b.size);
    if (!list.length) return;
    assert.equal(list.reduce((n, c) => n + c.size, 0), b.size - (b.data - b.start), `${b.type} children add up`);
    for (const c of list) if (b.type !== "stsd" && b.type !== "avc1" && c.type !== "mdat") walk(c);
  };
  for (const b of parseBoxes(data)) walk(b);
  assert.equal(parseBoxes(data).reduce((n, b) => n + b.size, 0), data.length, "top-level boxes cover the buffer");
}

/** The trun sample entries of one moof. */
function samples(data: Uint8Array) {
  const moof = parseBoxes(data).find((b) => b.type === "moof")!;
  const traf = kids(data, moof).find((b) => b.type === "traf")!;
  const trun = kids(data, traf).find((b) => b.type === "trun")!;
  const dv = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const n = dv.getUint32(trun.data + 4);
  const firstFlags = dv.getUint32(trun.data + 12 + 8);
  const firstCto = dv.getUint32(trun.data + 12 + 12);
  let at = trun.data + 12 + 4;
  const sizes: number[] = [];
  for (let i = 0; i < n; i++) { sizes.push(dv.getUint32(at)); at += 16; }
  return { n, firstFlags, firstCto, sizes, dataOffset: dv.getInt32(trun.data + 8) };
}

test("the init and every fragment parse back as boxes whose sizes add up", () => {
  checkTree(init, () => {});
  for (const s of segments) checkTree(s, () => {});
  const tree = boxTree(init).map((n) => n.type);
  assert.deepEqual(tree, ["ftyp", "moov"]);
});

test("avcC holds the stream's SPS and PPS", () => {
  const c = avcC(init)!;
  assert.equal(c[0], 1);
  assert.equal((c[5] & 0x1f), 1, "one SPS");
  const spsLen = (c[6] << 8) | c[7];
  assert.deepEqual([...c.subarray(8, 8 + spsLen)], [...converted.sps!]);
  const at = 8 + spsLen;
  assert.equal(c[at], 1, "one PPS");
  const ppsLen = (c[at + 1] << 8) | c[at + 2];
  assert.deepEqual([...c.subarray(at + 3, at + 3 + ppsLen)], [...converted.pps!]);
});

test("every access unit is one sample and the stamps of tfdt strictly increase", () => {
  let count = 0;
  let last = -1;
  for (const s of segments) {
    const moof = parseBoxes(s).find((b) => b.type === "moof")!;
    const traf = kids(s, moof).find((b) => b.type === "traf")!;
    const tfdt = kids(s, traf).find((b) => b.type === "tfdt")!;
    const t = Number(new DataView(s.buffer, s.byteOffset).getBigUint64(tfdt.data + 4));
    assert.ok(t > last, `tfdt ${t} after ${last}`);
    last = t;
    count += samples(s).n;
  }
  assert.equal(count, converted.samples.length);
});

test("the first sample of the first fragment is a sync sample", () => {
  assert.equal(samples(segments[0]).firstFlags, 0x02000000);
  assert.ok(samples(segments[1]).firstFlags === 0x02000000, "each fragment starts at a key frame here");
  assert.equal(samples(segments[0]).firstCto, 0, "the composition offset is zero, not the flags");
});

test("one fragment can carry every sample: the count matches", () => {
  const one = mediaSegment(converted.samples, 1, { epochUs: 7_000_000 });
  assert.equal(samples(one).n, converted.samples.length);
});

test("the samples carry lengths and no start code, and the mdat sizes match", () => {
  for (const s of segments) {
    const { sizes, dataOffset } = samples(s);
    const moof = parseBoxes(s).find((b) => b.type === "moof")!;
    const mdat = parseBoxes(s).find((b) => b.type === "mdat")!;
    assert.equal(sizes.reduce((a, b) => a + b, 0), mdat.size - 8);
    assert.equal(moof.size + 8, dataOffset);
    const payload = s.subarray(mdat.data, mdat.start + mdat.size);
    for (let i = 0, at = 0; i < sizes.length; i++) {
      const sample = payload.subarray(at, at + sizes[i]);
      at += sizes[i];
      for (let j = 0; j < sample.length; j++) assert.ok(!(sample[j] === 0 && sample[j + 1] === 0 && sample[j + 2] === 1),
        "no Annex B start code inside a sample");
      let p = 0;
      while (p + 4 <= sample.length) { const n = new DataView(sample.buffer, sample.byteOffset).getUint32(p); p += 4 + n; }
      assert.equal(p, sample.length, "length-prefixed NAL units fill the sample");
    }
  }
});

test("the level patch changes exactly the level byte in avcC and the SPS", () => {
  const c = avcC(init)!;
  const patched = patchAvcCLevel(c);
  assert.equal(c[3] === 52 || c[3] === 42, true, `stream level ${c[3]}`);
  assert.equal(patched[3], 42);
  const spsLen = (c[6] << 8) | c[7];
  assert.equal(patched[8 + 3], 42, "the SPS inside avcC");
  for (let i = 0; i < c.length; i++) if (i !== 3 && i !== 8 + 3) assert.equal(patched[i], c[i], `byte ${i} untouched`);
  const whole = patchInitLevel(init);
  assert.equal(whole.length, init.length);
  assert.equal(parseBoxes(whole).reduce((n, b) => n + b.size, 0), whole.length);
});

test("ffprobe reads the remuxed stream with the right frame count", { skip: !haveFfprobe && "no ffprobe on this machine" }, () => {
  const dir = mkdtempSync(join(tmpdir(), "tg-fmp4-out-"));
  const file = join(dir, "out.mp4");
  writeFileSync(file, cat(init, ...segments));
  const r = spawnSync("ffprobe", ["-v", "error", "-count_frames", "-select_streams", "v:0",
    "-show_entries", "stream=nb_read_frames,codec_name", "-of", "json", file], { encoding: "utf8" });
  assert.equal(r.status, 0, r.stderr);
  const stream = JSON.parse(r.stdout).streams[0];
  assert.equal(stream.codec_name, "h264");
  assert.equal(Number(stream.nb_read_frames), converted.samples.length);
});


test("tkhd has its spec size and reads back the picture size", () => {
  const tkhd = findBox(init, "moov", "trak", "tkhd")!;
  assert.equal(tkhd.size, 92, "version 0 tkhd is 92 bytes");
  const dv = new DataView(init.buffer, init.byteOffset);
  assert.equal(dv.getUint32(tkhd.start + 84) >>> 16, 1920);
  assert.equal(dv.getUint32(tkhd.start + 88) >>> 16, 1080);
});

test("a delta sample is flagged as depending on others, in the flags field", () => {
  const one = mediaSegment(converted.samples.slice(1, 3), 1, { epochUs: 7_000_000 });
  const moof = parseBoxes(one).find((b) => b.type === "moof")!;
  const traf = kids(one, moof).find((b) => b.type === "traf")!;
  const trun = kids(one, traf).find((b) => b.type === "trun")!;
  assert.equal(new DataView(one.buffer, one.byteOffset).getUint32(trun.data + 12 + 8), 0x01010000);
});
