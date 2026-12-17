// `tg analog-export` on the host: a synthetic fields file in, a constant-rate 59.94 fps video and the RotorCut
// sidecar out (host/cli/src/analog.ts). The video is checked with ffprobe when ffmpeg is on this machine.
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, readdirSync, rmSync, statSync, truncateSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { after, test } from "node:test";
import { parseSidecar } from "../../core/src/analog.ts";
import { fieldsBytes, writeFields } from "../../core/test/fieldsfile.ts";
import { analogExport } from "../src/analog.ts";

const DIR = mkdtempSync(join(tmpdir(), "tg-analog-cli-"));
after(() => rmSync(DIR, { recursive: true, force: true }));

const HAVE = ["ffmpeg", "ffprobe"].every((p) => spawnSync(p, ["-version"], { stdio: "ignore" }).status === 0);
const check = (name: string, run: () => void) => test(name, { skip: HAVE ? false : "needs ffmpeg and ffprobe" }, run);

/** What the encoded video is, from its own stream header */
function probeVideo(file: string) {
  const r = spawnSync("ffprobe", ["-v", "error", "-select_streams", "v:0", "-count_frames",
    "-show_entries", "stream=nb_read_frames,r_frame_rate,width,height,pix_fmt", "-of", "json", file], { encoding: "utf8" });
  assert.equal(r.status, 0, r.stderr);
  const s = JSON.parse(r.stdout).streams[0];
  return { frames: Number(s.nb_read_frames), rate: String(s.r_frame_rate), width: Number(s.width), height: Number(s.height), pix: String(s.pix_fmt) };
}

const freshDir = () => mkdtempSync(join(DIR, "run-"));

test("--check reports the fields without ffmpeg", async () => {
  const dir = freshDir();
  const file = join(dir, "DJI_1757.TG.FLD");
  const built = writeFields(file, { count: 30, gaps: { 12: 2 }, startMonoUs: 2000000 });
  const lines: string[] = [];
  const r = await analogExport({ file, check: true, log: (s) => lines.push(s) });
  assert.equal(r.info.fields, 30);
  assert.equal(r.info.frames, built.frames);
  assert.equal(r.info.biggestGap, 2);
  assert.ok(lines.some((l) => l.includes("30 fields")), lines.join("\n"));
});

test("a file that is not one is refused, with ffmpeg never run", async () => {
  const dir = freshDir();
  const file = join(dir, "bogus.FLD");
  writeFileSync(file, Buffer.alloc(100));
  await assert.rejects(analogExport({ file, log: () => {} }), /not a fields file/);
});

test("ffmpeg that is not there is named", async () => {
  const dir = freshDir();
  const file = join(dir, "x.TG.FLD");
  writeFields(file, { count: 2 });
  await assert.rejects(analogExport({ file, ffmpeg: "/nonexistent/ffmpeg", log: () => {} }), /\/nonexistent\/ffmpeg: ffmpeg was not found/);
});

check("an existing video is never replaced", async () => {
  const dir = freshDir(), file = join(dir, "clip.FLD"), out = join(dir, "video.mp4");
  writeFields(file, { count: 1 });
  writeFileSync(out, "original");
  await assert.rejects(analogExport({ file, out, log: () => {} }));
  assert.equal(readFileSync(out, "utf8"), "original");
});

check("a corrupt second field leaves neither a partial video nor a marker", async () => {
  const dir = freshDir(), file = join(dir, "bad.FLD");
  const b = fieldsBytes({ count: 2 }).bytes;
  b.writeUInt32LE(0, 56 + 32 + 230400);
  writeFileSync(file, b);
  await assert.rejects(analogExport({ file, log: () => {} }), /field magic/);
  assert.deepEqual(readdirSync(dir), ["bad.FLD"]);
});

check("the video is constant rate at the field rate, and the sidecar marks it analog", async () => {
  const dir = freshDir();
  const file = join(dir, "DJI_1757.TG.FLD");
  const built = writeFields(file, { count: 24, gaps: { 5: 3 }, startMonoUs: 1000000 });
  // the mod's own sidecar beside the clip: its radio keys go into the exported one
  writeFileSync(join(dir, "DJI_1757.TG.TXT"), "tg=1\nlink=analog\nfields=DJI_1757.TG.FLD\nchannel=R2\nfreq_mhz=5695\n");

  const r = await analogExport({ file, log: () => {} });
  assert.equal(r.info.fields, 24);
  assert.equal(r.info.frames, built.frames);
  assert.equal(r.out, join(dir, "DJI_1757.TG.mp4"));
  assert.ok(statSync(r.out!).size > 1000);

  const v = probeVideo(r.out!);
  assert.equal(v.rate, "60000/1001");
  assert.equal(v.frames, built.frames);
  assert.equal(v.width, 1440);
  assert.equal(v.height, 1080);
  assert.equal(v.pix, "yuv420p");

  const side = parseSidecar(readFileSync(r.sidecar!, "utf8"));
  assert.equal(side.tg, "1");
  assert.equal(side.link, "analog");
  assert.equal(side.channel, "R2");
  assert.equal(side.freq_mhz, "5695");
  assert.equal(side.standard, "NTSC");
  assert.equal(side.fields, "DJI_1757.TG.FLD");
  assert.ok(side.start && side.start.endsWith("Z"), side.start);
  assert.ok(side.end && side.end.endsWith("Z"), side.end);
  // the sidecar's length is the video's: one frame per 1001/60000 s
  const span = (Date.parse(side.end!) - Date.parse(side.start!)) / 1000;
  assert.ok(Math.abs(span - (built.frames * 1001) / 60000) < 1, `${span} s for ${built.frames} frames`);
});

check("a copy cut in the middle of a field still makes its video", async () => {
  const dir = freshDir();
  const file = join(dir, "DJI_1759.TG.FLD");
  const built = writeFields(file, { count: 12 });
  truncateSync(file, statSync(file).size - 100);        /* what a pull of a recording being written gives */
  const lines: string[] = [];
  const r = await analogExport({ file, out: join(dir, "cut.mp4"), log: (s) => lines.push(s) });
  assert.equal(r.info.fields, 11);
  assert.equal(probeVideo(r.out!).frames, 11);
  assert.ok(lines.some((l) => l.includes("cut")), lines.join("\n"));
  assert.ok(built.fields === 12);
});

check("a marker from another take cannot supply the radio tags", async () => {
  const dir = freshDir(), file = join(dir, "DJI_1757.TG.FLD");
  writeFields(file, { count: 2 });
  for (const [i, stamp] of ["fields=TG_other.FLD", "fields=DJI_1757.TG.FLD\nstart=2019-01-01T12:00:00Z"].entries()) {
    writeFileSync(join(dir, "DJI_1757.TG.TXT"), `tg=1\nlink=analog\n${stamp}\nchannel=R2\nfreq_mhz=5695\n`);
    const r = await analogExport({ file, out: join(dir, `out${i}.mp4`), log: () => {} });
    const marker = parseSidecar(readFileSync(r.sidecar!, "utf8"));
    assert.equal(marker.channel, undefined);
    assert.equal(marker.freq_mhz, undefined);
  }
});

check("PAL fields make a 50 fps video", async () => {
  const dir = freshDir();
  const file = join(dir, "PAL.TG.FLD");
  writeFields(file, { count: 10, lines: 288 });
  const r = await analogExport({ file, out: join(dir, "pal.mp4"), log: () => {} });
  const v = probeVideo(r.out!);
  assert.equal(v.rate, "50/1");
  assert.equal(v.frames, 10);
  assert.equal(v.height, 1080);
  assert.equal(parseSidecar(readFileSync(r.sidecar!, "utf8")).standard, "PAL");
});
