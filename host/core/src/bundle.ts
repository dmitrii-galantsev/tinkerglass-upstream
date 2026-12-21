// Bundle: one zip with bundle.json and files/<install path>. The official
// release, PR builds and local builds all use it. Works in Node and browsers.
import { device, KNOWN_PLATFORMS, platformName } from "./contract.ts";
import { Inflate, strFromU8, strToU8, unzipSync, zipSync } from "fflate";
import { valid } from "semver";
import { validateManifest, type Manifest } from "./mod/manifest.ts";

export type Label = "exec" | "lib" | "file" | "config";

export interface FileEntry {
  path: string;      // install-relative, e.g. "mods/pcdisplay/bin/pcdisplay_bridge"
  sha256: string;
  size: number;
  mode: "0755" | "0644";
  label: Label;
}

export interface BundleMod {
  manifest: Manifest;
  files: FileEntry[];
}

export const BUNDLE_SCHEMA = 2;

export interface BundleMeta {
  schema: typeof BUNDLE_SCHEMA;
  name: "tinkerglass";
  version: string;
  sdk: string;
  /** DJI platform the bundle was built for (contract/device.json's platform or TG_PLATFORM). */
  platform?: string;
  git?: string;
  built?: string;
  runtime: { files: FileEntry[] };
  mods: BundleMod[];
}

export type Source = "official" | "preview" | "local";

export interface Bundle {
  meta: BundleMeta;
  files: Map<string, Uint8Array>;
  source: Source;
}

export async function sha256Hex(data: Uint8Array): Promise<string> {
  const d = await crypto.subtle.digest("SHA-256", data as BufferSource);
  return [...new Uint8Array(d)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

export function writeBundle(meta: BundleMeta, files: Map<string, Uint8Array>): Uint8Array {
  const entries: Record<string, Uint8Array> = { "bundle.json": strToU8(JSON.stringify(meta, null, 2) + "\n") };
  for (const [p, data] of files) entries[`files/${p}`] = data;
  return zipSync(entries, { level: 6, mtime: new Date("2026-01-01T00:00:00Z") });
}

export const safeZipPath = (path: string) =>
  path.length <= device.limits.max_path && /^[A-Za-z0-9._-]+(\/[A-Za-z0-9._-]+)*$/.test(path) &&
  !path.split("/").some((part) => part === "." || part === "..");

interface ZipEntry {
  compression: number;
  flags: number;
  compressedSize: number;
  originalSize: number;
  dataOffset: number;
}

function zipEntries(zip: Uint8Array): Map<string, ZipEntry> {
  const view = new DataView(zip.buffer, zip.byteOffset, zip.byteLength);
  const invalid = () => new Error("invalid archive entry sizes or compression");
  const has = (offset: number, size: number, limit = zip.length) =>
    Number.isSafeInteger(offset) && Number.isSafeInteger(size) && offset >= 0 && size >= 0 && offset + size <= limit;
  const u16 = (offset: number) => view.getUint16(offset, true);
  const u32 = (offset: number) => view.getUint32(offset, true);
  if (zip.length < 22) throw invalid();
  const minEnd = Math.max(0, zip.length - 22 - 0xffff);
  let end = -1;
  for (let offset = zip.length - 22; offset >= minEnd; offset--) {
    if (u32(offset) === 0x06054b50 && has(offset, 22) && offset + 22 + u16(offset + 20) === zip.length) {
      end = offset;
      break;
    }
  }
  if (end < 0 || u16(end + 4) !== 0 || u16(end + 6) !== 0 ||
      u16(end + 8) !== u16(end + 10) || u16(end + 10) === 0xffff)
    throw invalid();
  const count = u16(end + 10);
  const directorySize = u32(end + 12);
  const directoryOffset = u32(end + 16);
  if (directorySize === 0xffffffff || directoryOffset === 0xffffffff ||
      !has(directoryOffset, directorySize, end))
    throw invalid();

  const decoder = new TextDecoder("utf-8", { fatal: true });
  const entries = new Map<string, ZipEntry>();
  const ranges: { start: number; end: number }[] = [];
  let offset = directoryOffset;
  for (let i = 0; i < count; i++) {
    if (!has(offset, 46, directoryOffset + directorySize) || u32(offset) !== 0x02014b50)
      throw invalid();
    const flags = u16(offset + 8);
    const compression = u16(offset + 10);
    const crc = u32(offset + 16);
    const compressedSize = u32(offset + 20);
    const originalSize = u32(offset + 24);
    const nameLength = u16(offset + 28);
    const extraLength = u16(offset + 30);
    const commentLength = u16(offset + 32);
    const disk = u16(offset + 34);
    const localOffset = u32(offset + 42);
    const headerSize = 46 + nameLength + extraLength + commentLength;
    if (disk !== 0 || compressedSize === 0xffffffff || originalSize === 0xffffffff ||
        localOffset === 0xffffffff || !has(offset, headerSize, directoryOffset + directorySize))
      throw invalid();
    let name: string;
    try { name = decoder.decode(zip.subarray(offset + 46, offset + 46 + nameLength)); }
    catch { throw invalid(); }
    if (entries.has(name) || !has(localOffset, 30, directoryOffset))
      throw invalid();

    const localNameLength = u16(localOffset + 26);
    const localExtraLength = u16(localOffset + 28);
    const dataOffset = localOffset + 30 + localNameLength + localExtraLength;
    if (u32(localOffset) !== 0x04034b50 ||
        !has(localOffset, 30 + localNameLength + localExtraLength, directoryOffset) ||
        !has(dataOffset, compressedSize, directoryOffset) ||
        u16(localOffset + 6) !== flags || u16(localOffset + 8) !== compression)
      throw invalid();
    let localName: string;
    try { localName = decoder.decode(zip.subarray(localOffset + 30, localOffset + 30 + localNameLength)); }
    catch { throw invalid(); }
    if (localName !== name) throw invalid();
    const descriptor = (flags & 0x8) !== 0;
    const localCrc = u32(localOffset + 14);
    const localCompressedSize = u32(localOffset + 18);
    const localOriginalSize = u32(localOffset + 22);
    if (descriptor
      ? (localCrc !== 0 && localCrc !== crc) ||
        (localCompressedSize !== 0 && localCompressedSize !== compressedSize) ||
        (localOriginalSize !== 0 && localOriginalSize !== originalSize)
      : localCrc !== crc || localCompressedSize !== compressedSize || localOriginalSize !== originalSize)
      throw invalid();

    entries.set(name, { compression, flags, compressedSize, originalSize, dataOffset });
    ranges.push({ start: localOffset, end: dataOffset + compressedSize });
    offset += headerSize;
  }
  if (offset !== directoryOffset + directorySize) throw invalid();
  ranges.sort((a, b) => a.start - b.start);
  for (let i = 1; i < ranges.length; i++)
    if (ranges[i - 1].end > ranges[i].start) throw invalid();
  return entries;
}

export function readZipBounded(zip: Uint8Array, maxBytes: number): { raw: Record<string, Uint8Array>; names: Set<string> } {
  const expected = zipEntries(zip);
  if (expected.size > device.limits.max_files) throw new Error("mod archive exceeds unpacked limits");
  let declaredTotal = 0;
  for (const [name, entry] of expected) {
    if (!safeZipPath(name)) throw new Error(`bad or duplicate archive entry ${name}`);
    if (entry.compression !== 0 && entry.compression !== 8)
      throw new Error(`invalid archive entry compression: ${name}`);
    if (entry.originalSize > maxBytes || (declaredTotal += entry.originalSize) > maxBytes)
      throw new Error("mod archive exceeds unpacked limits");
    if (entry.compression === 0 && entry.compressedSize !== entry.originalSize)
      throw new Error(`invalid archive entry sizes or compression: ${name}`);
  }
  const raw: Record<string, Uint8Array> = Object.create(null);
  const names = new Set<string>();
  for (const [name, entry] of expected) {
    names.add(name);
    const compressed = zip.subarray(entry.dataOffset, entry.dataOffset + entry.compressedSize);
    if (entry.compression === 0) {
      if (compressed.length !== entry.originalSize)
        throw new Error(`invalid archive entry sizes: ${name}`);
      raw[name] = compressed.slice();
      continue;
    }
    const output = new Uint8Array(entry.originalSize);
    let written = 0;
    let failure: Error | undefined;
    const inflate = new Inflate((chunk) => {
      if (failure) throw failure;
      if (chunk.length > entry.originalSize - written || chunk.length > maxBytes - written) {
        failure = new Error("mod archive exceeds unpacked limits");
        throw failure;
      }
      output.set(chunk, written);
      written += chunk.length;
    });
    try {
      const chunkSize = 4 * 1024;
      for (let offset = 0; offset < compressed.length; offset += chunkSize)
        inflate.push(compressed.subarray(offset, Math.min(offset + chunkSize, compressed.length)),
          offset + chunkSize >= compressed.length);
      if (!compressed.length) inflate.push(compressed, true);
    } catch (error) {
      if (failure) throw failure;
      throw new Error(`invalid compressed archive entry ${name}`, { cause: error });
    }
    if (failure) throw failure;
    if (written !== entry.originalSize) throw new Error(`invalid archive entry sizes: ${name}`);
    raw[name] = output;
  }
  return { raw, names };
}

/** Parse and verify a bundle zip: manifests valid, every listed file present
 *  with the right size and sha256, nothing outside the lists. With `maxBytes` the archive is
 *  unpacked through the bounded reader, so an untrusted zip bomb cannot exhaust memory. */
export async function readBundle(zip: Uint8Array, source: Source, opts: { maxBytes?: number } = {}): Promise<Bundle> {
  let raw: Record<string, Uint8Array>;
  if (opts.maxBytes !== undefined) {
    if (zip.length > opts.maxBytes) throw new Error("bundle archive exceeds size limit");
    try { raw = readZipBounded(zip, opts.maxBytes).raw; }
    catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      if (/exceeds/.test(message)) throw error;
      throw new Error("not a valid zip file", { cause: error });
    }
  } else {
    try { raw = unzipSync(zip); } catch { throw new Error("not a valid zip file"); }
  }
  const metaBytes = raw["bundle.json"];
  if (!metaBytes) throw new Error("bundle.json missing — not a tinkerglass bundle");
  const meta = JSON.parse(strFromU8(metaBytes)) as BundleMeta;
  if (meta.schema !== BUNDLE_SCHEMA || meta.name !== "tinkerglass") throw new Error("unsupported bundle format: use the installer and bundle from the same release");
  if (meta.platform !== undefined && !KNOWN_PLATFORMS.includes(meta.platform)) throw new Error("this bundle is for goggles this tinkerglass does not know");
  // the device's index parser takes at most 63 bytes for the SDK token: a longer one would plan an index
  // it cannot commit, and the failure would only show after the upload
  if (typeof meta.sdk !== "string" || valid(meta.sdk) !== meta.sdk || meta.sdk.length > 63)
    throw new Error("invalid mod SDK version");
  for (const m of meta.mods) validateManifest(m.manifest, `bundle mod ${m.manifest?.id}`);

  const files = new Map<string, Uint8Array>();
  const all = [...meta.runtime.files, ...meta.mods.flatMap((m) => m.files)];
  const seen = new Set<string>();
  for (const f of all) {
    if (f.mode !== "0644" && f.mode !== "0755") throw new Error(`invalid file mode for ${f.path}`);
    if (seen.has(f.path)) throw new Error(`duplicate file ${f.path}`);
    seen.add(f.path);
    if (!/^[A-Za-z0-9._-]+(\/[A-Za-z0-9._-]+)*$/.test(f.path) || f.path.split("/").some((s) => s === "." || s === ".."))
      throw new Error(`bad path ${f.path}`);
    const data = raw[`files/${f.path}`];
    if (!data) throw new Error(`bundle lacks ${f.path}`);
    if (data.length !== f.size || (await sha256Hex(data)) !== f.sha256) throw new Error(`hash mismatch for ${f.path}`);
    files.set(f.path, data);
  }
  for (const name of Object.keys(raw))
    if (name.startsWith("files/") && !name.endsWith("/") && !seen.has(name.slice(6))) throw new Error(`unlisted file ${name}`);
  return { meta, files, source };
}

/** The file name of a platform's bundle in the site (static/bundle) and, with the version, in out/:
 *  the Goggles 3's has no suffix. */
export const bundleFileName = (platform: string, version?: string): string =>
  `tinkerglass${version ? `-${version}` : ""}${platform === device.platform ? "" : `-${platform}`}.zip`;

/** Refuses a bundle built for other goggles: its native code has their paths and symbols in it.
 *  A bundle from before bundles named their platform passes; its files decide then. */
export function requireBundleFor(bundle: Bundle, platform: string): void {
  if (bundle.meta.platform && bundle.meta.platform !== platform)
    throw new Error(`this tinkerglass build is for ${platformName(bundle.meta.platform)}, the goggles are ${platformName(platform)}`);
}
