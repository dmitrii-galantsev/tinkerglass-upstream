import { lte, major, valid } from "semver";
import { strFromU8, strToU8, Unzip, UnzipInflate, UnzipPassThrough, zipSync } from "fflate";
import { sha256Hex, type FileEntry } from "../bundle.ts";
import { device } from "../contract.ts";
import { validateManifest, type Manifest } from "./manifest.ts";
import { validateReleaseSchema } from "../schema.ts";

export const MOD_RELEASE_ASSET = "tinkerglass-mod.zip";

export interface PanelFile {
  path: string;
  size: number;
  sha256: string;
}

export interface ModReleaseMeta {
  schema: 1;
  sdk: string;
  manifest: Manifest;
  files: FileEntry[];
  panel?: { entry: string; files: PanelFile[] };
}

export interface ModRelease {
  meta: ModReleaseMeta;
  files: Map<string, Uint8Array>;
  panel: Map<string, Uint8Array>;
}

const safePath = (path: string) =>
  path.length <= device.limits.max_path && /^[A-Za-z0-9._-]+(\/[A-Za-z0-9._-]+)*$/.test(path) &&
  !path.split("/").some((part) => part === "." || part === "..");
const object = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);

function panelFile(value: unknown): PanelFile {
  if (!object(value) || typeof value.path !== "string" || !safePath(value.path) ||
      typeof value.size !== "number" || !Number.isSafeInteger(value.size) || value.size < 0 ||
      typeof value.sha256 !== "string" || !/^[0-9a-f]{64}$/.test(value.sha256))
    throw new Error("invalid release file entry");
  return { path: value.path, size: value.size, sha256: value.sha256 };
}

export function writeModRelease(meta: ModReleaseMeta, files: Map<string, Uint8Array>, panel = new Map<string, Uint8Array>()): Uint8Array {
  const entries: Record<string, Uint8Array> = { "release.json": strToU8(JSON.stringify(meta, null, 2) + "\n") };
  for (const [path, data] of files) entries[`files/${path}`] = data;
  for (const [path, data] of panel) entries[`panel/${path}`] = data;
  return zipSync(entries, { level: 6, mtime: new Date("2026-01-01T00:00:00Z") });
}

function unzipBounded(zip: Uint8Array, maxBytes: number): { raw: Record<string, Uint8Array>; names: Set<string> } {
  const raw: Record<string, Uint8Array> = Object.create(null);
  const names = new Set<string>();
  let total = 0;
  let declaredTotal = 0;
  let failure: Error | undefined;
  const fail = (error: Error): never => {
    failure ??= error;
    throw failure;
  };
  const stream = new Unzip((file) => {
    if (!safePath(file.name) || names.has(file.name)) fail(new Error(`bad or duplicate archive entry ${file.name}`));
    names.add(file.name);
    if (names.size > device.limits.max_files || (file.compression !== 0 && file.compression !== 8) ||
        (file.size !== undefined && (!Number.isSafeInteger(file.size) || file.size < 0 || file.size > zip.length)) ||
        (file.originalSize !== undefined &&
          (!Number.isSafeInteger(file.originalSize) || file.originalSize < 0 || file.originalSize > maxBytes)) ||
        (file.size !== undefined && file.originalSize !== undefined &&
          file.compression === 0 && file.size !== file.originalSize))
      fail(new Error(`invalid archive entry sizes or compression: ${file.name}`));
    if (file.originalSize !== undefined && (declaredTotal += file.originalSize) > maxBytes)
      fail(new Error("mod archive exceeds unpacked limits"));

    const chunks: Uint8Array[] = [];
    let size = 0;
    file.ondata = (error, data, final) => {
      if (failure) throw failure;
      if (error) fail(new Error(`invalid compressed archive entry ${file.name}`));
      if (data.length) {
        if (data.length > maxBytes - size || data.length > maxBytes - total)
          fail(new Error("mod archive exceeds unpacked limits"));
        size += data.length;
        total += data.length;
        chunks.push(data);
      }
      if (final) {
        const output = new Uint8Array(size);
        let offset = 0;
        for (const chunk of chunks) {
          output.set(chunk, offset);
          offset += chunk.length;
        }
        raw[file.name] = output;
      }
    };
    file.start();
  });
  stream.register(UnzipPassThrough);
  stream.register(UnzipInflate);
  const chunkSize = 64 * 1024;
  for (let offset = 0; offset < zip.length; offset += chunkSize) {
    stream.push(zip.subarray(offset, Math.min(offset + chunkSize, zip.length)), offset + chunkSize >= zip.length);
  }
  if (!zip.length) stream.push(zip, true);
  return { raw, names };
}

/** Whether a release built with SDK `release` loads with this app's SDK `app`: the loader's rule, same
 *  major and no newer than the app (docs/mods.md, "Version compatibility"). */
export function sdkCompatible(release: string, app: string = device.sdk): boolean {
  return valid(release) === release && valid(app) === app && major(release) === major(app) && lte(release, app);
}

/** Unpack untrusted release data with bounded sizes before validating every listed file. */
export async function readModRelease(zip: Uint8Array, tag?: string): Promise<ModRelease> {
  const maxBytes = device.limits.ram_bytes;
  if (zip.length > maxBytes) throw new Error("mod archive exceeds size limit");
  const { raw, names } = unzipBounded(zip, maxBytes);
  if (!raw["release.json"]) throw new Error("release.json missing");
  const value: unknown = JSON.parse(strFromU8(raw["release.json"]));
  validateReleaseSchema(value);
  if (!sdkCompatible(value.sdk))
    throw new Error(`release.json: SDK ${value.sdk} is not compatible with ${device.sdk} (same major, not newer)`);
  const manifest = validateManifest(value.manifest, "release manifest");
  if (manifest.schema !== 3) throw new Error("standalone mod requires a schema 3 manifest");
  if (tag !== undefined && tag !== manifest.version && tag !== `v${manifest.version}`)
    throw new Error(`release tag ${tag} does not match mod version ${manifest.version}`);
  if (!!manifest.web?.panel !== (value.panel !== undefined))
    throw new Error("release panel must match the manifest");
  const files = new Map<string, Uint8Array>();
  const entries: FileEntry[] = [];
  const seen = new Set<string>();
  const root = `mods/${manifest.id}/`;
  for (const item of value.files) {
    const file = panelFile(item);
    if (!object(item) || seen.has(file.path) || !file.path.startsWith(root))
      throw new Error(`invalid mod file ${file.path}`);
    seen.add(file.path);
    const relative = file.path.slice(root.length);
    const preload = relative === `${manifest.id}.so` && !!manifest.build?.preload;
    const bin = relative.startsWith("bin/") && !!manifest.build?.bins &&
      Object.hasOwn(manifest.build.bins, relative.slice(4));
    const asset = relative.startsWith("assets/") && !!manifest.assets?.length;
    if (!(preload || bin || asset) ||
        item.mode !== (bin ? "0755" : "0644") || item.label !== (bin ? "exec" : preload ? "lib" : "file"))
      throw new Error(`invalid mode, label or path for ${file.path}`);
    const data = raw[`files/${file.path}`];
    if (!data || data.length !== file.size || await sha256Hex(data) !== file.sha256)
      throw new Error(`hash mismatch for ${file.path}`);
    files.set(file.path, data);
    entries.push({ ...file, mode: bin ? "0755" : "0644", label: bin ? "exec" : preload ? "lib" : "file" });
  }
  if (manifest.build?.preload && !seen.has(`${root}${manifest.id}.so`)) throw new Error("preload library missing");
  for (const bin of Object.keys(manifest.build?.bins ?? {}))
    if (!seen.has(`${root}bin/${bin}`)) throw new Error(`binary ${bin} missing`);

  let panelMeta: ModReleaseMeta["panel"];
  const panel = new Map<string, Uint8Array>();
  if (value.panel !== undefined) {
    if (!object(value.panel) || typeof value.panel.entry !== "string" || !Array.isArray(value.panel.files))
      throw new Error("invalid panel metadata");
    const panelEntries = value.panel.files.map(panelFile);
    for (const file of panelEntries) {
      if (panel.has(file.path)) throw new Error(`duplicate panel file ${file.path}`);
      const data = raw[`panel/${file.path}`];
      if (!data || data.length !== file.size || await sha256Hex(data) !== file.sha256)
        throw new Error(`hash mismatch for panel/${file.path}`);
      panel.set(file.path, data);
    }
    if (!panel.has(value.panel.entry)) throw new Error("panel entry missing");
    panelMeta = { entry: value.panel.entry, files: panelEntries };
  }
  const expected = new Set(["release.json", ...entries.map((f) => `files/${f.path}`), ...[...panel.keys()].map((p) => `panel/${p}`)]);
  for (const name of names) if (!expected.has(name)) throw new Error(`unlisted archive entry ${name}`);
  return { meta: { schema: 1, sdk: value.sdk, manifest, files: entries, ...(panelMeta ? { panel: panelMeta } : {}) }, files, panel };
}
