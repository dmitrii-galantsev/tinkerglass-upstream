import { authorNames, modMaturity, supportsFirmware, type Manifest, type ModMaturity } from "#core/mod/manifest.ts";
import { compareModCounts, type KnownMod } from "#core/mod-proxy.ts";
import type { ModSource } from "#core/mod/source.ts";
import { rcompare, satisfies, valid } from "semver";

export type ListedMod =
  | { kind: "local"; mod: { id: string; directory: string; manifest?: Manifest } }
  | { kind: "remote"; mod: KnownMod };

export function compatibleManifest(manifest: Manifest, platform: string, firmware: string): boolean {
  if (manifest.schema === 2) return !manifest.firmware || manifest.firmware.includes(firmware);
  if (!firmware) return false;
  const normalized = firmware.split(".").map((part) => String(Number(part))).join(".");
  if (!valid(normalized)) throw new Error("The connected goggles have an invalid firmware version.");
  return supportsFirmware(manifest, platform, firmware);
}

export function compatibleReleases(mods: KnownMod[], platform: string, firmware: string): KnownMod[] {
  return mods.filter((mod) => mod.yanked === undefined && compatibleManifest(mod.manifest, platform, firmware))
    .sort((a, b) => rcompare(a.version, b.version) || a.tag.localeCompare(b.tag));
}

export function catalogReleases(mods: KnownMod[], platform: string, firmware: string, tags: Record<string, string>): KnownMod[] {
  const grouped = new Map<string, KnownMod[]>();
  for (const mod of compatibleReleases(mods, platform, firmware)) {
    const releases = grouped.get(mod.source.url) ?? [];
    releases.push(mod);
    grouped.set(mod.source.url, releases);
  }
  return [...grouped.values()].map((releases) => releases.find((mod) => mod.tag === tags[mod.source.url]) ?? releases[0]);
}

export function spdxLicenseUrl(license: string): string | null {
  if (!/^[A-Za-z0-9][A-Za-z0-9.-]*$/.test(license) ||
      /^(?:LicenseRef-|DocumentRef-|NONE$|NOASSERTION$)/i.test(license)) return null;
  return `https://spdx.org/licenses/${license}.html`;
}

export function safeModLink(value: string | undefined): string | null {
  if (!value) return null;
  try {
    const url = new URL(value);
    return (url.protocol === "https:" || url.protocol === "http:") && !url.username && !url.password ? url.href : null;
  } catch { return null; }
}

export function isGitHubSource(source: ModSource | undefined, url: string | null): boolean {
  return !!source || !!url && new URL(url).hostname === "github.com";
}

export function filterMods(
  mods: ListedMod[], query: string, origin: "all" | "local" | "remote",
  status: "all" | ModMaturity, sort: "name" | "stars" | "downloads" | "attestations" | "author",
  attested: "all" | "yes" | "no" = "all",
): ListedMod[] {
  const terms = query.toLocaleLowerCase().trim().split(/\s+/).filter(Boolean);
  return mods.filter(({ kind, mod }) => {
    if (origin !== "all" && kind !== origin) return false;
    const manifest = mod.manifest;
    if (status !== "all" && (!manifest || modMaturity(manifest) !== status)) return false;
    const count = kind === "remote" ? mod.attestations : 0;
    if (attested === "yes" && !count || attested === "no" && count) return false;
    const text = [
      mod.id, manifest?.name, manifest?.summary, manifest?.description, manifest?.version,
      manifest?.license, ...(manifest ? authorNames(manifest) : []),
      ...(manifest?.schema === 3 ? Object.entries(manifest.platforms).flat() : manifest?.firmware ?? []),
      ...(manifest?.capabilities ?? []), manifest?.schema === 3 ? manifest.sdk : undefined,
      ...Object.entries(manifest?.requires ?? {}).flat(), ...Object.entries(manifest?.conflicts ?? {}).flat(),
      kind === "remote" ? mod.source.url : undefined,
    ].filter((value): value is string => typeof value === "string").join(" ").toLocaleLowerCase();
    return terms.every((term) => text.includes(term));
  }).sort((a, b) => {
    if (sort === "attestations") {
      const order = compareModCounts(a.kind === "remote" ? a.mod.attestations : null, b.kind === "remote" ? b.mod.attestations : null);
      if (order) return order;
    }
    if (sort === "stars" || sort === "downloads") {
      const order = compareModCounts(a.kind === "remote" ? a.mod[sort] : null, b.kind === "remote" ? b.mod[sort] : null);
      if (order) return order;
    }
    if (sort === "author") {
      const aAuthor = a.mod.manifest && authorNames(a.mod.manifest)[0];
      const bAuthor = b.mod.manifest && authorNames(b.mod.manifest)[0];
      if (!aAuthor && bAuthor) return 1;
      if (aAuthor && !bAuthor) return -1;
      if (aAuthor && bAuthor) {
        const order = aAuthor.localeCompare(bAuthor);
        if (order) return order;
      }
    }
    return (a.mod.manifest?.name ?? a.mod.id).localeCompare(b.mod.manifest?.name ?? b.mod.id)
      || a.mod.id.localeCompare(b.mod.id)
      || a.kind.localeCompare(b.kind)
      || (a.kind === "remote" && b.kind === "remote" ? a.mod.source.url.localeCompare(b.mod.source.url) : 0);
  });
}

export const maturityLabel = (maturity: ModMaturity) =>
  maturity === "eol" ? "End of Life" : maturity[0].toUpperCase() + maturity.slice(1);
