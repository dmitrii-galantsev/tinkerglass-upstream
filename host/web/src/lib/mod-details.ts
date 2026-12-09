import type { Bundle } from "#core/bundle.ts";
import type { Manifest } from "#core/mod/manifest.ts";
import type { InstalledMods } from "#core/mod-installed.ts";
import type { KnownMod } from "#core/mod-proxy.ts";
import { modSource, type ModSource } from "#core/mod/source.ts";
import { compatibleReleases } from "#web/mod-catalog.ts";

export type ModDetailsTarget =
  | { kind: "local"; directory: string }
  | { kind: "remote"; source: string; tag?: string }
  | { kind: "installed"; id: string };

export type ModDetails = {
  manifest: Manifest; origin: string; source?: ModSource; tag?: string; digest?: string;
  stars?: number | null; downloads?: number; attestations?: number; yanked?: string;
  versions?: { tag: string; version: string }[];
};

export async function loadModDetails(target: ModDetailsTarget, deps: {
  locals: { id: string; directory: string }[]; platform: string; firmware: string;
  listKnownMods: () => Promise<KnownMod[]>; loadBundle: () => Promise<Bundle>;
  installedSnapshot: () => Promise<InstalledMods | null>; currentBundle: () => Bundle | null;
}): Promise<ModDetails> {
  checkTarget(target);
  if (target.kind === "remote") {
    const [mods, bundle] = await Promise.all([deps.listKnownMods(), deps.loadBundle()]);
    const releases = mods.filter((item) => item.source.url === target.source);
    if (!releases.length) throw new Error("This repository is not in the marketplace catalog.");
    const compatible = compatibleReleases(releases, deps.platform, deps.firmware);
    const mod = target.tag ? releases.find((item) => item.tag === target.tag) : compatible[0];
    if (!mod) throw new Error(target.tag ? "This release is not in the marketplace catalog." : "No compatible release is available.");
    return { manifest: mod.manifest, origin: "Remote", source: mod.source, tag: mod.tag, digest: mod.sha256,
      stars: mod.stars, downloads: mod.downloads, attestations: mod.attestations, yanked: mod.yanked,
      versions: compatible.map(({ tag, version }) => ({ tag, version })) };
  }
  if (target.kind === "local") {
    const local = deps.locals.find((item) => item.directory === target.directory);
    if (!local) throw new Error("This local checkout is not available on this server.");
    const bundle = await deps.loadBundle();
    const mod = bundle.meta.mods.find((item) => item.manifest.id === local.id);
    if (!mod) throw new Error("Local mod details are missing from the current bundle.");
    return { manifest: mod.manifest, origin: "Local checkout" };
  }
  const snapshot = await deps.installedSnapshot();
  const mod = snapshot?.mods.find((item) => item.id === target.id);
  if (!mod) throw new Error("This mod is not installed on the connected goggles.");
  const fallback = deps.currentBundle()?.meta.mods.find((item) => item.manifest.id === mod.id && item.manifest.version === mod.version)?.manifest;
  const manifest = mod.release?.manifest ?? mod.local?.meta.manifest ?? fallback;
  if (!manifest) throw new Error("No metadata is available for this installed mod.");
  return { manifest, origin: "Installed", ...(mod.release ? {
    source: modSource(mod.release.identity.source), tag: mod.release.identity.tag, digest: mod.release.identity.sha256,
  } : {}) };
}

/** Route parameters are untrusted: accept only what a link to a canonical source can produce. */
function checkTarget(target: ModDetailsTarget): void {
  if (target.kind === "remote") {
    const parsed = modSource(target.source);
    if (parsed.url !== target.source || parsed.owner.includes("/")) throw new Error("Invalid mod repository.");
    if (target.tag !== undefined && !/^v?\d[0-9A-Za-z.+-]{0,63}$/.test(target.tag)) throw new Error("Invalid release tag.");
  } else if (target.kind === "local") {
    if (target.directory === "." || target.directory === ".." || /[\/\0]/.test(target.directory))
      throw new Error("Invalid local mod directory.");
  } else if (!/^[a-z][a-z0-9_]{1,31}$/.test(target.id)) throw new Error("Invalid mod ID.");
}
