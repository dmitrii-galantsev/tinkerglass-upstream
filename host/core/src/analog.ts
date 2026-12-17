import { readSync } from "node:fs";

export const FLD_MAGIC = "TGFIELDS";
export const FLD_VERSION = 1;
export const FLD_FIELD_MAGIC = 0x31444c46; // "FLD1"
export const FLD_FILE_HEADER = 56;
export const FLD_FIELD_HEADER = 32;
export const FLD_W = 640;
export const FLD_CHROMA_W = 320;
export const FLD_CHROMA_VSUB = 2;
export const FLD_LINES = { ntsc: 240, pal: 288 } as const;

export function fieldPeriodUs(lines: number): number {
  return lines === FLD_LINES.pal ? 1e6 / 50 : (1001 / 60000) * 1e6;
}

export function frameBytes(lines: number): number {
  return FLD_W * lines + 2 * FLD_CHROMA_W * (lines / FLD_CHROMA_VSUB);
}

export interface FieldsHeader {
  version: number;
  width: number;
  chromaWidth: number;
  chromaVSub: number;
  startWallUs: bigint;
  startMonoUs: bigint;
}

export interface FieldMeta {
  seq: number;
  lines: number;
  flags: number;
  tUs: bigint;
  torn: number;
}

const view = (b: Uint8Array) => new DataView(b.buffer, b.byteOffset, b.byteLength);

export function parseHeader(b: Uint8Array): FieldsHeader {
  if (b.length < FLD_FILE_HEADER) throw new Error(`a fields file header is ${FLD_FILE_HEADER} bytes, not ${b.length}`);
  const magic = String.fromCharCode(...b.subarray(0, 8));
  if (magic !== FLD_MAGIC) throw new Error(`not a fields file: "${magic}" where "${FLD_MAGIC}" belongs`);
  const d = view(b);
  const version = d.getUint32(8, true);
  if (version !== FLD_VERSION) throw new Error(`fields file version ${version}, this reads ${FLD_VERSION}`);
  const h: FieldsHeader = {
    version,
    width: d.getUint32(12, true),
    chromaWidth: d.getUint32(16, true),
    chromaVSub: d.getUint32(20, true),
    startWallUs: d.getBigUint64(24, true),
    startMonoUs: d.getBigUint64(32, true),
  };
  if (h.width !== FLD_W || h.chromaWidth !== FLD_CHROMA_W || h.chromaVSub !== FLD_CHROMA_VSUB)
    throw new Error(`fields of ${h.width}x? with chroma ${h.chromaWidth}/${h.chromaVSub}: not the 640-wide 4:2:0 of the mod`);
  return h;
}

export function parseFieldHeader(b: Uint8Array, at = 0): FieldMeta {
  if (b.length < at + FLD_FIELD_HEADER) throw new Error("a field header runs past the end of the file");
  const d = view(b);
  const magic = d.getUint32(at, true);
  if (magic !== FLD_FIELD_MAGIC) throw new Error(`field magic ${magic.toString(16)}, not FLD1`);
  const lines = d.getUint32(at + 8, true);
  if (lines !== FLD_LINES.ntsc && lines !== FLD_LINES.pal)
    throw new Error(`a field of ${lines} lines: the mod writes 240 (NTSC) or 288 (PAL)`);
  return {
    seq: d.getUint32(at + 4, true),
    lines,
    flags: d.getUint32(at + 12, true),
    tUs: d.getBigUint64(at + 16, true),
    torn: d.getUint32(at + 24, true),
  };
}

export class FieldsReader {
  readonly header: FieldsHeader;
  private offset: number;
  private readonly fd: number;
  private readonly size: number;
  private readonly head = new Uint8Array(FLD_FIELD_HEADER);
  private lines = 0;
  cut = false;

  constructor(fd: number, size: number) {
    this.fd = fd;
    this.size = size;
    const b = new Uint8Array(FLD_FILE_HEADER);
    if (size < FLD_FILE_HEADER || readSync(fd, b, 0, FLD_FILE_HEADER, 0) !== FLD_FILE_HEADER)
      throw new Error(`not a fields file: ${size} bytes`);
    this.header = parseHeader(b);
    this.offset = FLD_FILE_HEADER;
  }

  timeline(first: FieldMeta): FieldTimeline {
    const stride = FLD_FIELD_HEADER + frameBytes(first.lines);
    const count = Math.floor((this.size - FLD_FILE_HEADER) / stride);
    const at = FLD_FILE_HEADER + (count - 1) * stride;
    if (readSync(this.fd, this.head, 0, FLD_FIELD_HEADER, at) !== FLD_FIELD_HEADER) throw new Error(`short read at ${at}`);
    const last = parseFieldHeader(this.head);
    const target = Math.round(Number(last.tUs - first.tUs) / fieldPeriodUs(first.lines)) + 1;
    const repeats = Math.max(0, target - count);
    return new FieldTimeline(repeats, Math.min(repeats, Math.max(0, last.seq - first.seq + 1 - count)));
  }

  next(dst: Uint8Array): FieldMeta | null {
    if (this.offset >= this.size) return null;
    if (this.size - this.offset < FLD_FIELD_HEADER) { this.cut = true; return null; }
    if (readSync(this.fd, this.head, 0, FLD_FIELD_HEADER, this.offset) !== FLD_FIELD_HEADER) throw new Error(`short read at ${this.offset}`);
    const meta = parseFieldHeader(this.head);
    this.offset += FLD_FIELD_HEADER;
    const n = frameBytes(meta.lines);
    if (this.offset + n > this.size) { this.cut = true; return null; }
    if (this.lines && meta.lines !== this.lines)
      throw new Error(`a field of ${meta.lines} lines after ${this.lines}: the standards changed inside the file`);
    this.lines = meta.lines;
    if (dst.length < n) throw new Error(`a frame buffer of ${dst.length} bytes cannot hold ${n}`);
    if (readSync(this.fd, dst, 0, n, this.offset) !== n) throw new Error(`a short read at ${this.offset}`);
    this.offset += n;
    return meta;
  }
}

export class FieldTimeline {
  private repeats: number;
  private held: number;

  /** repeats: the frames the file's time span has over its fields; held: those of them that stand for
   *  fields the ring dropped (holes in the sequence), spent only there, so that a field arriving late
   *  before a hole does not take its repeat. */
  constructor(repeats: number, held = 0) { this.repeats = repeats; this.held = held; }

  first = 0n;
  private last = 0n;
  private seq = 0;
  info = { fields: 0, lines: 0, frames: 0, seconds: 0, uniquePerSecond: 0, dropped: 0, biggestGap: 1 };

  add(m: FieldMeta): number {
    const i = this.info, period = fieldPeriodUs(m.lines);
    if (!i.fields) this.first = m.tUs;
    if (i.fields && (m.tUs < this.last || m.seq <= this.seq)) throw new Error("field timestamps or sequence out of order");
    if (i.fields && m.tUs - this.last > 60_000_000n) throw new Error("field gap exceeds one minute");
    const elapsed = Number(m.tUs - this.first);
    const hole = i.fields ? Math.min(this.held, m.seq - this.seq - 1) : 0;
    const fill = hole + Math.min(this.repeats - this.held, Math.max(0, Math.round(elapsed / period) - i.frames - hole));
    const gap = 1 + fill;
    this.held -= hole;
    this.repeats -= fill;
    if (i.fields) i.dropped += m.seq - this.seq - 1;
    i.frames += gap;
    i.fields++;
    i.lines = m.lines;
    i.biggestGap = Math.max(i.biggestGap, gap);
    i.seconds = (elapsed + period) / 1e6;
    i.uniquePerSecond = i.fields / i.seconds;
    this.last = m.tUs;
    this.seq = m.seq;
    return gap;
  }
}

export function fieldsInfo(fd: number, size: number) {
  const r = new FieldsReader(fd, size);
  const dst = Buffer.alloc(frameBytes(FLD_LINES.pal));
  let m = r.next(dst);
  const timeline = m ? r.timeline(m) : new FieldTimeline(0);
  for (; m; m = r.next(dst)) timeline.add(m);
  return { ...timeline.info, cut: r.cut };
}

export function ffmpegArgs(lines: number, out: string): string[] {
  const pal = lines === FLD_LINES.pal;
  return [
    "-n", "-hide_banner", "-loglevel", "error",
    "-f", "rawvideo", "-pixel_format", "yuv420p",
    "-video_size", `${FLD_W}x${lines}`, "-framerate", pal ? "50" : "60000/1001",
    "-i", "pipe:0",
    "-vf", "scale=1440:1080:flags=bicubic,setsar=1",
    "-c:v", "libx264", "-preset", "medium", "-crf", "23", "-g", pal ? "50" : "60",
    "-pix_fmt", "yuv420p", "-movflags", "+faststart",
    out,
  ];
}

const iso = (us: bigint) => new Date(Number(us / 1000n)).toISOString().replace(/\.\d{3}Z$/, "Z");

export interface Sidecar {
  channel?: string;
  freqMhz?: number;
  standard: "NTSC" | "PAL";
  startUs: bigint;
  endUs?: bigint;
  fields: string;
}

export function sidecarText(s: Sidecar): string {
  const lines = ["tg=1", "link=analog"];
  if (s.channel) lines.push(`channel=${s.channel}`);
  if (s.freqMhz) lines.push(`freq_mhz=${s.freqMhz}`);
  lines.push(`standard=${s.standard}`, `start=${iso(s.startUs)}`);
  if (s.endUs !== undefined) lines.push(`end=${iso(s.endUs)}`);
  lines.push(`fields=${s.fields}`);
  return `${lines.join("\n")}\n`;
}

export function parseSidecar(text: string): Record<string, string> {
  const out: Record<string, string> = Object.create(null);
  for (const line of text.split("\n")) {
    const s = line.trim();
    if (!s || s.startsWith("#")) continue;
    const i = s.indexOf("=");
    if (i > 0) out[s.slice(0, i).trim().toLowerCase()] = s.slice(i + 1).trim();
  }
  return out;
}
