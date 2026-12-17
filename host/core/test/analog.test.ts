// The Analog mod's fields file on the host: the headers it checks, the reader, the constant-rate plan, the ffmpeg
// command and the RotorCut sidecar (host/core/src/analog.ts). The file itself is written by the C writer,
// tested in mods/analog/test/fieldrec.test.ts; here it is synthesised.
import assert from "node:assert/strict";
import { closeSync, mkdtempSync, openSync, readSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { after, test } from "node:test";
import {
  FLD_LINES, FieldsReader, FieldTimeline, fieldPeriodUs, fieldsInfo, ffmpegArgs, frameBytes, parseFieldHeader,
  parseHeader, parseSidecar, sidecarText,
} from "../src/analog.ts";
import { fieldsBytes, type FieldsSpec, writeFields } from "./fieldsfile.ts";

const DIR = mkdtempSync(join(tmpdir(), "tg-analog-core-"));
after(() => rmSync(DIR, { recursive: true, force: true }));

const withFile = (spec: Parameters<typeof fieldsBytes>[0], run: (path: string, b: ReturnType<typeof fieldsBytes>) => void) => {
  const b = fieldsBytes(spec);
  const path = join(DIR, `f${Math.random().toString(16).slice(2)}.FLD`);
  writeFileSync(path, b.bytes);
  try { run(path, b); } finally { rmSync(path, { force: true }); }
};

test("a field period: 59.94 NTSC, 50 PAL", () => {
  assert.ok(Math.abs(fieldPeriodUs(FLD_LINES.ntsc) - 16683.3333) < 0.001);
  assert.equal(fieldPeriodUs(FLD_LINES.pal), 20000);
  assert.equal(frameBytes(240), 230400);
  assert.equal(frameBytes(288), 276480);
});

test("the header says what it is, and a foreign file is refused", () => {
  withFile({ count: 2 }, (path) => {
    const b = new Uint8Array(56);
    const fd = openSync(path, "r");
    try {
      readSync(fd, b, 0, 56, 0);
    } finally { closeSync(fd); }
    const h = parseHeader(b);
    assert.equal(h.version, 1);
    assert.equal(h.width, 640);
    assert.equal(h.chromaWidth, 320);
    assert.equal(h.chromaVSub, 2);
  });
  assert.throws(() => parseHeader(new Uint8Array(56)), /not a fields file/);
  assert.throws(() => parseHeader(new Uint8Array(10)), /header is 56 bytes/);
  const bad = fieldsBytes({ count: 1 }).bytes;
  bad.writeUInt32LE(2, 8);
  assert.throws(() => parseHeader(bad), /version 2/);
});

test("a field header runs past the end of the buffer", () => {
  assert.throws(() => parseFieldHeader(new Uint8Array(40), 10), /past the end/);
  const b = Buffer.alloc(32);
  b.writeUInt32LE(0x31444c46, 0);
  b.writeUInt32LE(241, 8);
  assert.throws(() => parseFieldHeader(b), /241 lines/);
  b.writeUInt32LE(242, 8);
  assert.throws(() => parseFieldHeader(b), /242 lines/);
});

test("the reader gives every field's planes, and refuses a cut-off one", () => {
  const spec: FieldsSpec = { count: 3, torn: { 1: 4 } };
  withFile(spec, (path) => {
    const size = statSync(path).size;
    const fd = openSync(path, "r");
    try {
      const r = new FieldsReader(fd, size);
      const dst = Buffer.alloc(frameBytes(240));
      const a = r.next(dst);
      assert.ok(a && a.seq === 0 && a.lines === 240 && a.flags === 2 && a.torn === 0);
      assert.equal(dst[0], 0);
      assert.equal(dst[239 * 640 + 639], (239 + 639) & 0xff);
      const cb = 640 * 240;
      assert.equal(dst[cb + 7], 10);
      assert.equal(dst[cb + 320 + 7], 12);
      const b = r.next(dst);
      assert.ok(b && b.seq === 1 && b.torn === 4);
      assert.equal(r.next(dst)?.seq, 2);
      assert.equal(r.next(dst), null);
    } finally { closeSync(fd); }
  });
  // one byte short of the last field's planes
  const b = fieldsBytes({ count: 2 }).bytes;
  const path = join(DIR, "short.FLD");
  writeFileSync(path, b.subarray(0, b.length - 1));
  const fd = openSync(path, "r");
  try {
    const r = new FieldsReader(fd, b.length - 1);
    const dst = Buffer.alloc(frameBytes(240));
    r.next(dst);
    assert.equal(r.next(dst), null);
    assert.equal(r.cut, true);
  } finally {
    closeSync(fd);
    rmSync(path, { force: true });
  }
});

test("the reader refuses a standard change inside one file", () => {
  const b = fieldsBytes({ count: 1 }).bytes;
  const more = fieldsBytes({ count: 1, lines: 288 }).bytes;
  const path = join(DIR, "mixed.FLD");
  const both = Buffer.concat([b, more.subarray(56)]);
  writeFileSync(path, both);
  const fd = openSync(path, "r");
  try {
    const r = new FieldsReader(fd, both.length);
    const dst = Buffer.alloc(frameBytes(288));
    r.next(dst);
    assert.throws(() => r.next(dst), /288 lines after 240/);
  } finally {
    closeSync(fd);
    rmSync(path, { force: true });
  }
});

test("a gap is bounded by the number of missing frames", () => {
  const t = new FieldTimeline(0);
  const at = (seq: number, tUs: bigint) => t.add({ seq, tUs, lines: 288, flags: 0, torn: 0 });
  [0n, 31000n, 40000n, 71000n, 80000n].forEach((n, seq) => at(seq, n));
  assert.equal(t.info.frames, 5);
  assert.throws(() => at(5, 1n), /out of order/);
  assert.throws(() => at(5, 100_000_000n), /one minute/);
});

test("a field that arrives late before a ring drop leaves the drop its repeat", () => {
  const t = new FieldTimeline(1, 1);
  const gaps = [[0, 0n], [1, 31000n], [2, 40000n], [4, 80000n]].map(([seq, tUs]) =>
    t.add({ seq: Number(seq), tUs: BigInt(tUs), lines: 288, flags: 0, torn: 0 }));
  assert.deepEqual(gaps, [1, 1, 1, 2]);
  assert.equal(t.info.frames, 5);
  assert.equal(t.info.dropped, 1);
});

test("the reader holds back one repeat per hole in the sequence", () => {
  const file = join(DIR, "jitter-drop.FLD"), b = fieldsBytes({ lines: 288, count: 4 }).bytes;
  const at = (i: number) => 56 + (32 + frameBytes(288)) * i;
  [[0, 0n], [1, 31000n], [2, 40000n], [4, 80000n]].forEach(([seq, tUs], i) => {
    b.writeUInt32LE(Number(seq), at(i) + 4);
    b.writeBigUInt64LE(BigInt(tUs), at(i) + 16);
  });
  writeFileSync(file, b);
  const fd = openSync(file, "r");
  try {
    const r = new FieldsReader(fd, b.length), dst = Buffer.alloc(frameBytes(288));
    let m = r.next(dst);
    const t = r.timeline(m!), gaps: number[] = [];
    for (; m; m = r.next(dst)) gaps.push(t.add(m));
    assert.deepEqual(gaps, [1, 1, 1, 2]);
  } finally { closeSync(fd); }
});

test("arrival jitter within a complete PAL take does not extend its duration", () => {
  const file = join(DIR, "jitter.FLD"), b = fieldsBytes({ lines: 288, count: 5 }).bytes;
  [0n, 31000n, 40000n, 71000n, 80000n].forEach((n, i) => b.writeBigUInt64LE(n, 56 + (32 + frameBytes(288)) * i + 16));
  writeFileSync(file, b);
  const fd = openSync(file, "r");
  try { assert.equal(fieldsInfo(fd, b.length).frames, 5); } finally { closeSync(fd); }
});

test("what a file holds, without making the video of it", () => {
  const path = join(DIR, "info.FLD");
  const spec: FieldsSpec = { count: 24, gaps: { 10: 3 }, startMonoUs: 1000000 };
  const built = writeFields(path, spec);
  const fd = openSync(path, "r");
  try {
    const info = fieldsInfo(fd, statSync(path).size);
    assert.equal(info.fields, 24);
    assert.equal(info.lines, 240);
    assert.equal(info.frames, built.frames);
    assert.equal(info.frames, 24 + 2);       // the gap of 3 repeats the field before it twice
    assert.equal(info.biggestGap, 3);
    assert.equal(info.dropped, 0);            // the counter has no holes: the gap is the decoder's, not the ring's
    assert.ok(Math.abs(info.seconds - 26 / (60000 / 1001)) < 15e-4, `${info.seconds} s`);
    // the gap costs fields per second: that is what the recording looks like, and the export repeats the field before it
    assert.ok(Math.abs(info.uniquePerSecond - 24 / info.seconds) < 1e-6, `${info.uniquePerSecond} fields/s`);
    assert.ok(info.uniquePerSecond < 60000 / 1001, `${info.uniquePerSecond} fields/s`);
  } finally {
    closeSync(fd);
    rmSync(path, { force: true });
  }
});

test("the ffmpeg command: the file's own size and rate in, 1440x1080 out", () => {
  const ntsc = ffmpegArgs(240, "x.mp4");
  assert.equal(ntsc[ntsc.indexOf("-video_size") + 1], "640x240");
  assert.equal(ntsc[ntsc.indexOf("-framerate") + 1], "60000/1001");
  assert.equal(ntsc[ntsc.indexOf("-pixel_format") + 1], "yuv420p");
  const vf = ntsc[ntsc.indexOf("-vf") + 1];
  assert.ok(vf.includes("scale=1440:1080") && vf.includes("setsar=1"), vf);
  assert.equal(ntsc.at(-1), "x.mp4");
  const pal = ffmpegArgs(288, "y.mp4");
  assert.equal(pal[pal.indexOf("-video_size") + 1], "640x288");
  assert.equal(pal[pal.indexOf("-framerate") + 1], "50");
});

test("the sidecar: RotorCut's keys, the start and end on the goggles' clock", () => {
  const text = sidecarText({
    channel: "R2", freqMhz: 5695, standard: "NTSC",
    startUs: 1765200000000000n,
    endUs: 1765200060000000n,
    fields: "DJI_1757.TG.FLD",
  });
  const k = parseSidecar(text);
  assert.equal(k.tg, "1");
  assert.equal(k.link, "analog");
  assert.equal(k.channel, "R2");
  assert.equal(k.freq_mhz, "5695");
  assert.equal(k.standard, "NTSC");
  assert.match(k.start!, /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$/);
  assert.equal(Date.parse(k.start!), 1765200000000);
  assert.equal(Date.parse(k.end!), 1765200060000);
  assert.equal(k.fields, "DJI_1757.TG.FLD");
  const open = parseSidecar(sidecarText({ standard: "PAL", startUs: 1765200000000000n, fields: "x.FLD" }));
  assert.equal(open.end, undefined);
  assert.equal(open.channel, undefined);
});

test("the counter's holes are the fields the mod's own ring dropped", () => {
  const path = join(DIR, "dropped.FLD");
  writeFields(path, { count: 12, seqOf: (i) => (i < 5 ? i : i + 3) });
  const fd = openSync(path, "r");
  try {
    const info = fieldsInfo(fd, statSync(path).size);
    assert.equal(info.fields, 12);
    assert.equal(info.dropped, 3);
  } finally {
    closeSync(fd);
    rmSync(path, { force: true });
  }
});
