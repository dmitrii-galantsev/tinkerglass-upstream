import { prerelease, valid } from "semver";
import { strFromU8, strToU8, zipSync } from "fflate";
import { readZipBounded, safeZipPath as safePath, sha256Hex, type FileEntry } from "../bundle.ts";
export { readZipBounded };
import { device, KNOWN_PLATFORMS } from "../contract.ts";
import { validateManifest, type Manifest } from "./manifest.ts";
import { validateReleaseSchema } from "../schema.ts";

export const MOD_RELEASE_ASSET = "tinkerglass-mod.zip";

/** The release asset with the build for one goggles model; the Goggles 3's keeps the name from before there were others. */
export const modReleaseAsset = (platform: string): string =>
  platform === device.platform ? MOD_RELEASE_ASSET : `tinkerglass-mod-${platform}.zip`;

/** The manifests of a mod's archives, one for each goggles model. A build has one model's addresses and limits compiled
 *  in, so its archive names that model only: every reader then refuses it on the others. */
export function platformManifests(manifest: Manifest, only?: string): { platform: string; manifest: Manifest }[] {
  if (manifest.schema !== 3) throw new Error("standalone mods require manifest schema 3");
  const { platforms } = manifest;
  const ids = only === undefined ? Object.keys(platforms) : [only];
  return ids.map((platform) => {
    if (!Object.hasOwn(platforms, platform)) throw new Error(`${manifest.id} does not list platform ${platform}`);
    if (!KNOWN_PLATFORMS.includes(platform)) throw new Error(`${manifest.id} lists platform ${platform}, which this tinkerglass cannot build for; known: ${KNOWN_PLATFORMS.join(", ")}`);
    return { platform, manifest: { ...manifest, platforms: { [platform]: platforms[platform] } } };
  });
}

/** A release's mod archives: `tinkerglass-mod.zip`, or `tinkerglass-mod-<variant>.zip` for several variants. */
export const isModArchiveName = (name: string) => name === MOD_RELEASE_ASSET || /^tinkerglass-mod-.+\.zip$/.test(name);

/** A release tag the marketplace accepts: a stable SemVer version such as `v1.2.3` or `1.2.3`, at most 64 characters. */
export function isStableTag(tag: string): boolean {
  const version = tag.replace(/^v/, "");
  return tag.length <= 64 && /^v?\d/.test(tag) && !!valid(version) && !prerelease(version);
}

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
  images: Map<string, Uint8Array>;
  panel: Map<string, Uint8Array>;
}

const object = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);

function panelFile(value: unknown): PanelFile {
  if (!object(value) || typeof value.path !== "string" || !safePath(value.path) ||
      typeof value.size !== "number" || !Number.isSafeInteger(value.size) || value.size < 0 ||
      typeof value.sha256 !== "string" || !/^[0-9a-f]{64}$/.test(value.sha256))
    throw new Error("invalid release file entry");
  return { path: value.path, size: value.size, sha256: value.sha256 };
}

export function writeModRelease(
  meta: ModReleaseMeta,
  files: Map<string, Uint8Array>,
  panel = new Map<string, Uint8Array>(),
  images = new Map<string, Uint8Array>(),
): Uint8Array {
  const entries: Record<string, Uint8Array> = { "release.json": strToU8(JSON.stringify(meta, null, 2) + "\n") };
  for (const [path, data] of files) entries[`files/${path}`] = data;
  for (const [path, data] of panel) entries[`panel/${path}`] = data;
  for (const [path, data] of images) entries[`images/${path}`] = data;
  return zipSync(entries, { level: 6, mtime: new Date(2026, 0, 1, 0, 0, 0) });
}


/** Whether a release built with SDK `release` loads with this app's SDK `app`: the loader's rule, same
 *  major and no newer than the app (docs/mods.md, "Version compatibility"). The device's sdk_fits takes
 *  exactly three decimal components within INT_MAX and no suffix, so anything semver alone would accept
 *  beyond that (a prerelease, an overflowing component) is refused here rather than at commit. */
export function sdkCompatible(release: string, app: string = device.sdk): boolean {
  const parts = (s: string) => /^\d+\.\d+\.\d+$/.test(s) ? s.split(".").map(Number) : undefined;
  const r = parts(release), a = parts(app);
  if (!r || !a || r.some((n) => n > 0x7fffffff) || a.some((n) => n > 0x7fffffff)) return false;
  if (r[0] !== a[0]) return false;
  return r[1] !== a[1] ? r[1] < a[1] : r[2] <= a[2];
}

/** A release this host cannot load: built with an incompatible SDK, or a release.json or manifest that this host's
 *  schemas reject (an older or newer format). */
export class IncompatibleModError extends Error {}

const incompatible = (error: unknown) =>
  new IncompatibleModError(error instanceof Error ? error.message : String(error), { cause: error });

/** Unpack untrusted release data with bounded sizes before validating every listed file. */
export async function readModRelease(zip: Uint8Array, tag?: string): Promise<ModRelease> {
  const maxBytes = device.limits.archive_bytes;
  if (zip.length > maxBytes) throw new Error("mod archive exceeds size limit");
  const { raw, names } = readZipBounded(zip, maxBytes);
  if (!raw["release.json"]) throw new Error("release.json missing");
  const value: unknown = JSON.parse(strFromU8(raw["release.json"]));
  try { validateReleaseSchema(value); }
  catch (error) { throw incompatible(error); }
  if (!sdkCompatible(value.sdk))
    throw new IncompatibleModError(`release.json: SDK ${value.sdk} is not compatible with ${device.sdk} (same major, not newer)`);
  let manifest: Manifest;
  try { manifest = validateManifest(value.manifest, "release manifest"); }
  catch (error) { throw incompatible(error); }
  if (manifest.schema !== 3) throw new IncompatibleModError("standalone mod requires a schema 3 manifest");
  if (tag !== undefined && tag !== manifest.version && tag !== `v${manifest.version}`)
    throw new Error(`release tag ${tag} does not match mod version ${manifest.version}`);
  if (!!manifest.web?.panel !== (value.panel !== undefined))
    throw new Error("release panel must match the manifest");
  const images = new Map<string, Uint8Array>();
  const imagePaths = manifest.images ?? [];
  for (const path of imagePaths) {
    if (!safePath(path)) throw new Error(`invalid release image path ${path}`);
    const data = raw[`images/${path}`];
    if (!data) throw new Error(`release image missing: ${path}`);
    images.set(path, data);
  }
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
    const asset = relative.startsWith("assets/") && (
      !!manifest.assets?.length ||
      !!manifest.build?.images && Object.hasOwn(manifest.build.images, relative.slice(7))
    );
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
  const expected = new Set([
    "release.json", ...entries.map((f) => `files/${f.path}`), ...[...panel.keys()].map((p) => `panel/${p}`),
    ...[...images.keys()].map((p) => `images/${p}`),
  ]);
  for (const name of names) if (!expected.has(name)) throw new Error(`unlisted archive entry ${name}`);
  return {
    meta: { schema: 1, sdk: value.sdk, manifest, files: entries, ...(panelMeta ? { panel: panelMeta } : {}) },
    files, images, panel,
  };
}
