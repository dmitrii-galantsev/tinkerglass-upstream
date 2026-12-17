// A synthetic fields file for the Analog mod's reader and export tests: the header, then per field its 32-byte
// header and planes, as mods/analog/view/fieldrec.c writes them.
import { writeFileSync } from "node:fs";
import { FLD_CHROMA_W, FLD_CHROMA_VSUB, FLD_FIELD_HEADER, FLD_FILE_HEADER, FLD_W, fieldPeriodUs } from "../src/analog.ts";

export interface FieldsSpec {
  /** NTSC 240 or PAL 288 rows */
  lines?: number;
  count: number;
  /** field index -> how many periods its timestamp is after the one before (a ring drop leaves a gap) */
  gaps?: Record<number, number>;
  startMonoUs?: number;
  startWallUs?: bigint;
  /** field index -> how many lines the decoder marked as noise */
  torn?: Record<number, number>;
  /** the field's counter; the mod's skips one number per field its ring dropped */
  seqOf?: (i: number) => number;
}

export function fieldsBytes(spec: FieldsSpec): { bytes: Buffer; fields: number; frames: number; lines: number } {
  const lines = spec.lines ?? 240;
  const period = fieldPeriodUs(lines);
  const planes = FLD_W * lines + 2 * FLD_CHROMA_W * (lines / FLD_CHROMA_VSUB);
  const bytes = Buffer.alloc(FLD_FILE_HEADER + spec.count * (FLD_FIELD_HEADER + planes));
  bytes.write("TGFIELDS", 0, "latin1");
  bytes.writeUInt32LE(1, 8);
  bytes.writeUInt32LE(FLD_W, 12);
  bytes.writeUInt32LE(FLD_CHROMA_W, 16);
  bytes.writeUInt32LE(FLD_CHROMA_VSUB, 20);
  bytes.writeBigUInt64LE(BigInt(spec.startWallUs ?? 1765200000000000n), 24);
  bytes.writeBigUInt64LE(BigInt(spec.startMonoUs ?? 5_000_000_000), 32);

  let off = FLD_FILE_HEADER;
  let at = Number(spec.startMonoUs ?? 5_000_000_000);
  let frames = 0;
  for (let i = 0; i < spec.count; i++) {
    const gap = i === 0 ? 1 : (spec.gaps?.[i] ?? 1);
    if (i > 0) at += Math.round(gap * period);
    frames += gap;
    bytes.writeUInt32LE(0x31444c46, off);
    bytes.writeUInt32LE(spec.seqOf ? spec.seqOf(i) : i, off + 4);
    bytes.writeUInt32LE(lines, off + 8);
    bytes.writeUInt32LE(2 | (i & 1), off + 12); // CLEAR | LOWER
    bytes.writeBigUInt64LE(BigInt(at), off + 16);
    bytes.writeUInt32LE(spec.torn?.[i] ?? 0, off + 24);
    const y = off + FLD_FIELD_HEADER;
    for (let l = 0; l < lines; l++)
      for (let x = 0; x < FLD_W; x++) bytes[y + l * FLD_W + x] = (l + x + i) & 0xff;
    const cb = y + FLD_W * lines, cr = cb + FLD_CHROMA_W * (lines / FLD_CHROMA_VSUB);
    for (let j = 0; j < lines / FLD_CHROMA_VSUB; j++)
      for (let x = 0; x < FLD_CHROMA_W; x++) {
        bytes[cb + j * FLD_CHROMA_W + x] = (10 + 2 * j) & 0xff;
        bytes[cr + j * FLD_CHROMA_W + x] = (200 - 2 * j) & 0xff;
      }
    off += FLD_FIELD_HEADER + planes;
  }
  return { bytes, fields: spec.count, frames, lines };
}

export function writeFields(path: string, spec: FieldsSpec): { fields: number; frames: number; lines: number } {
  const b = fieldsBytes(spec);
  writeFileSync(path, b.bytes);
  return { fields: b.fields, frames: b.frames, lines: b.lines };
}
