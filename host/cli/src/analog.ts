import { spawn } from "node:child_process";
import { constants, closeSync, copyFileSync, existsSync, fstatSync, linkSync, mkdtempSync, openSync, readSync, rmSync, writeFileSync } from "node:fs";
import { basename, dirname, extname, join, resolve } from "node:path";
import { FieldsReader, fieldPeriodUs, fieldsInfo, ffmpegArgs, frameBytes, FLD_LINES, parseSidecar, sidecarText } from "../../core/src/analog.ts";

interface ExportOpts { file: string; out?: string; check?: boolean; ffmpeg?: string; log: (s: string) => void }
interface ExportResult { info: ReturnType<typeof fieldsInfo>; out?: string; sidecar?: string }

function publish(src: string, dst: string) {
  try { linkSync(src, dst); }
  catch (e) {
    if (!["EPERM", "EOPNOTSUPP", "ENOSYS"].includes((e as NodeJS.ErrnoException).code ?? "")) throw e;
    copyFileSync(src, dst, constants.COPYFILE_EXCL);
  }
}

function radioTags(path: string, fields: string, startUs: bigint) {
  if (!existsSync(path)) return {};
  const fd = openSync(path, "r");
  try {
    const b = Buffer.alloc(8193);
    const n = readSync(fd, b);
    if (n === b.length) return {};
    const tags = parseSidecar(b.toString("utf8", 0, n));
    if (tags.tg !== "1" || tags.link !== "analog" || tags.fields !== fields) return {};
    if (tags.start !== undefined && Date.parse(tags.start) !== Number(startUs / 1_000_000n) * 1000) return {};
    return tags;
  } finally { closeSync(fd); }
}

async function encode(reader: FieldsReader, file: string, program: string, log: ExportOpts["log"]) {
  let prev = Buffer.alloc(frameBytes(FLD_LINES.pal)), buf = Buffer.alloc(prev.length);
  let field = reader.next(buf);
  if (!field) throw new Error("no complete field to export");
  const timeline = reader.timeline(field);
  const child = spawn(program, ffmpegArgs(field.lines, file), { stdio: ["pipe", "ignore", "pipe"] });
  let stderr = "", reason = "";
  child.stderr.on("data", (b) => { stderr = (stderr + b).slice(-2048); });
  child.stdin.on("error", (e) => { reason ||= e.message; });
  child.on("error", (e: NodeJS.ErrnoException) => { reason = e.code === "ENOENT" ? `${program}: ffmpeg was not found` : e.message; });
  const closed = new Promise<number | null>((ok) => child.once("close", ok));
  const write = (b: Buffer) => new Promise<void>((ok, fail) => child.stdin.write(b, (e) => e ? fail(e) : ok()));
  let reportAt = Date.now() + 5000;
  try {
    do {
      const gap = timeline.add(field), size = frameBytes(field.lines);
      for (let i = 1; i < gap; i++) await write(prev.subarray(0, size));
      await write(buf.subarray(0, size));
      [prev, buf] = [buf, prev];
      if (Date.now() >= reportAt) { log(`${timeline.info.seconds.toFixed(1)} s encoded`); reportAt = Date.now() + 5000; }
    } while ((field = reader.next(buf)));
    child.stdin.end();
    if (await closed !== 0) throw new Error(reason || stderr.trim() || "ffmpeg did not finish");
    return timeline;
  } catch (e) {
    child.stdin.destroy();
    if (child.pid && child.exitCode === null && child.signalCode === null) child.kill();
    await closed;
    throw new Error(reason || stderr.trim() || (e instanceof Error ? e.message : String(e)));
  }
}

export async function analogExport(o: ExportOpts): Promise<ExportResult> {
  const fd = openSync(o.file, "r");
  try {
    const size = fstatSync(fd).size;
    if (o.check) {
      const info = fieldsInfo(fd, size);
      o.log(`${info.fields} fields, ${info.uniquePerSecond.toFixed(2)} fields/s, ${info.dropped} sequence holes`);
      return { info };
    }
    const reader = new FieldsReader(fd, size);
    const stem = basename(o.file, extname(o.file));
    const out = resolve(o.out ?? join(dirname(o.file), `${stem}.mp4`));
    if (!/\.mp4$/i.test(out)) throw new Error("output must have the extension .mp4");
    const sidecar = `${out.slice(0, -4)}.TG.TXT`;
    for (const dest of [out, sidecar]) if (existsSync(dest)) throw new Error(`${dest} already exists; choose a new output name`);
    const source = join(dirname(o.file), `${stem}.TXT`);
    const tags = radioTags(source, basename(o.file), reader.header.startWallUs);
    const tmp = mkdtempSync(join(dirname(out), ".tg-export-"));
    try {
      const video = join(tmp, "video.mp4");
      const timeline = await encode(reader, video, o.ffmpeg ?? process.env.FFMPEG ?? "ffmpeg", o.log);
      const info = { ...timeline.info, cut: reader.cut };
      const start = reader.header.startWallUs + timeline.first - reader.header.startMonoUs;
      const mhz = Number(tags.freq_mhz);
      const text = sidecarText({
        channel: tags.channel && /^[A-Za-z]\d+$/.test(tags.channel) ? tags.channel : undefined,
        freqMhz: Number.isInteger(mhz) && mhz > 0 ? mhz : undefined,
        standard: info.lines === FLD_LINES.pal ? "PAL" : "NTSC", startUs: start,
        endUs: start + BigInt(Math.round(info.frames * fieldPeriodUs(info.lines))), fields: basename(o.file),
      });
      publish(video, out);
      writeFileSync(sidecar, text, { flag: "wx" });
      if (reader.cut) o.log(`file cut short; exported ${info.fields} complete fields`);
      return { info, out, sidecar };
    } finally { rmSync(tmp, { recursive: true, force: true }); }
  } finally { closeSync(fd); }
}
