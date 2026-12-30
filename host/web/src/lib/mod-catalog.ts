import { authorNames, modMaturity, supportsFirmware, type Manifest, type ModMaturity } from "#core/mod/manifest.ts";
import type { Bundle } from "#core/bundle.ts";
import { device, KNOWN_PLATFORMS, platformName } from "#core/contract.ts";
import { compareModCounts, type KnownMod } from "#core/mod/proxy.ts";
import { modSource, type ModSource } from "#core/mod/source.ts";
import { installedFrom, type InstalledMod } from "#core/mod/installed.ts";
import type { BuildDescriptor, PullInfo } from "#core/mod/builds.ts";
import { isTrusted, matchesTrust, TRUST_POLICY, type ModTrust, type TrustRole } from "#core/mod/trust.ts";
import { compare, gt, prerelease, rcompare, satisfies, valid } from "semver";

export interface LocalCheckout { id: string; directory: string; manifest?: Manifest; sha256?: string }
export type SelectedBuild = {
  key: string;
  build: BuildDescriptor;
  pull?: PullInfo;
  ref?: string;
  label: string;
  /** platform build: the in-tree mod ids chosen for the trial; mod build: empty */
  mods: string[];
};

export const buildSelectionKey = (build: Pick<BuildDescriptor, "repository" | "commit">) =>
  `${build.repository}\0${build.commit}`;

export type BuildSelectionState<M extends { id: string } = { id: string }> = {
  selectedMods: M[];
  selectedLocal: string[];
  remove: string[];
  builds: SelectedBuild[];
};

/** Remove a mod from everything except a platform build's own in-tree list. */
function dropMod<M extends { id: string }>(state: BuildSelectionState<M>, id: string): void {
  state.selectedMods = state.selectedMods.filter((mod) => mod.id !== id);
  state.selectedLocal = state.selectedLocal.filter((item) => item !== id);
  state.remove = state.remove.filter((item) => item !== id);
  state.builds = state.builds
    .filter((item) => !(item.build.kind === "mod" && item.build.mod!.manifest.id === id))
    .map((item) => item.build.kind === "platform"
      ? { ...item, mods: item.mods.filter((modId) => modId !== id) } : item);
}

/** Add a resolved build, enforcing the catalog/local/build conflict rules. */
export function addBuildSelection<M extends { id: string }>(
  input: BuildSelectionState<M>, selection: SelectedBuild,
): BuildSelectionState<M> {
  const state: BuildSelectionState<M> = {
    selectedMods: [...input.selectedMods], selectedLocal: [...input.selectedLocal],
    remove: [...input.remove], builds: [...input.builds],
  };
  if (selection.build.kind === "platform") {
    state.builds = state.builds.filter((item) => item.build.kind !== "platform");
    const available = new Set(selection.build.platform!.mods.map((mod) => mod.id));
    const chosen = [...new Set(selection.mods)].filter((id) => available.has(id));
    for (const id of chosen) dropMod(state, id);
    state.builds.push({ ...selection, mods: chosen });
    return state;
  }
  const id = selection.build.mod!.manifest.id;
  dropMod(state, id);
  state.builds.push({ ...selection, mods: [] });
  return state;
}

/** Toggle the chosen in-tree mods of a platform build. */
export function setPlatformMods<M extends { id: string }>(
  input: BuildSelectionState<M>, key: string, mods: string[],
): BuildSelectionState<M> {
  const state: BuildSelectionState<M> = {
    selectedMods: [...input.selectedMods], selectedLocal: [...input.selectedLocal],
    remove: [...input.remove], builds: [...input.builds],
  };
  const platform = state.builds.find((item) => item.key === key && item.build.kind === "platform");
  if (!platform) return state;
  const available = new Set(platform.build.platform!.mods.map((mod) => mod.id));
  const chosen = [...new Set(mods)].filter((id) => available.has(id));
  for (const id of chosen) dropMod(state, id);
  state.builds = state.builds.map((item) => item.key === key ? { ...item, mods: chosen } : item);
  return state;
}

export function removeBuildSelection<M extends { id: string }>(
  input: BuildSelectionState<M>, key: string,
): BuildSelectionState<M> {
  return { ...input, builds: input.builds.filter((item) => item.key !== key) };
}

/** Selecting a catalog or local mod drops builds for that mod id (keeps the selection itself). */
export function dropBuildsForMod<M extends { id: string }>(
  input: BuildSelectionState<M>, id: string,
): BuildSelectionState<M> {
  return {
    ...input,
    builds: input.builds
      .filter((item) => !(item.build.kind === "mod" && item.build.mod!.manifest.id === id))
      .map((item) => item.build.kind === "platform"
        ? { ...item, mods: item.mods.filter((modId) => modId !== id) } : item),
  };
}

export type ListedMod =
  | { kind: "local"; mod: LocalCheckout }
  | { kind: "installed"; mod: InstalledMod }
  | { kind: "remote"; mod: KnownMod & { trust?: ModTrust }; local?: LocalCheckout };

export const LOCAL_VERSION = "local";
export const INSTALLED_LOCAL_VERSION = "installed-local";

export interface VersionOption { value: string; label: string; disabled?: boolean }

/** The digest a local install of this checkout records. Release archives are built for one goggles model: a live
 *  bundle built for another model says nothing about the installed build. */
export function localCheckoutSha256(bundle: Bundle | null, id: string, platform?: string): string | undefined {
  if (platform && bundle?.meta.platform && bundle.meta.platform !== platform) return undefined;
  const bytes = bundle?.files.get(`mods/${id}/${device.files.mod_release}`);
  if (!bytes) return undefined;
  try {
    const parsed: unknown = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(bytes));
    if (parsed && typeof parsed === "object" && !Array.isArray(parsed) &&
        "local" in parsed && parsed.local === true &&
        "sha256" in parsed && typeof parsed.sha256 === "string") {
      return parsed.sha256;
    }
  } catch {
    return undefined;
  }
  return undefined;
}

/** The checkout is the installed local build: same digest, or same version when the checkout's digest is unknown
 *  (no release.json yet, or a live bundle for another goggles model). */
export function isSameLocalBuild(
  installed: Pick<InstalledMod, "version" | "local"> | undefined,
  local: Pick<LocalCheckout, "manifest" | "sha256"> | undefined,
): boolean {
  if (!installed?.local || !local) return false;
  return local.sha256 ? installed.local.sha256 === local.sha256 : installed.version === local.manifest?.version;
}

export type LocalChange = "update" | "rebuild" | "older";

/** How a local checkout differs from the installed local build of the same mod: undefined when it is that build
 *  or no local build is installed. */
export function localChange(
  installed: Pick<InstalledMod, "version" | "local"> | undefined,
  local: Pick<LocalCheckout, "manifest" | "sha256"> | undefined,
): LocalChange | undefined {
  if (!installed?.local || !local?.manifest) return undefined;
  const next = local.manifest.version;
  if (isSameLocalBuild(installed, local)) return undefined;
  const order = valid(next) && valid(installed.version) ? compare(next, installed.version) : next === installed.version ? 0 : 1;
  return order > 0 ? "update" : order === 0 ? "rebuild" : "older";
}

/** A newer version or a rebuild of the installed one. An older build is no update: like a remote downgrade, it is
 *  only offered in the dropdown, not by Update all or the update filter. */
export function hasLocalUpdate(
  installed: Pick<InstalledMod, "version" | "local"> | undefined,
  local: Pick<LocalCheckout, "manifest" | "sha256"> | undefined,
): boolean {
  const change = localChange(installed, local);
  return change === "update" || change === "rebuild";
}

/** What a card shows next to its version: a newer release, or a local build that differs from the installed one. */
export interface CardUpdate { version: string; chosen: boolean; local?: LocalChange }

export function updateBadge({ version, chosen, local }: CardUpdate): string {
  if (local === "rebuild") return chosen ? `updating to rebuilt ${version}` : "new local build";
  if (local === "older") return chosen ? `switching to older ${version}` : "older local build";
  return chosen ? `updating to ${version}` : `${version} available`;
}

/** The note and install button of a card's Keep/Install choice for a local build. */
export function localChangeText(change: LocalChange, next: string, installed: string): { note: string; install: string } {
  if (change === "rebuild") return { note: `New local build available (installed: ${installed})`, install: `Install rebuilt ${next}` };
  if (change === "older") return { note: `Older local build: ${next} (installed: ${installed})`, install: `Install ${next}` };
  return { note: `Update available: ${next} (installed: ${installed})`, install: `Install ${next}` };
}

/** The goggles models a release's archive is for, in the contract's order; none for a manifest that names none. */
export const releasePlatforms = (manifest: Manifest | undefined): string[] =>
  manifest?.schema === 3 ? KNOWN_PLATFORMS.filter((id) => id in manifest.platforms) : [];

const goggles = ({ manifest }: { manifest?: Manifest }): string => releasePlatforms(manifest).map(platformName).join(", ");

/** A manifest that names no goggles fits any filter: nothing says where it does not run. */
export function fitsPlatforms(manifest: Manifest | undefined, wanted: readonly string[]): boolean {
  const named = releasePlatforms(manifest);
  return !wanted.length || !named.length || named.some((id) => wanted.includes(id));
}

/** The releases fitting the platform filter, per mod ID; all of a mod none of whose releases fit, so that it still
 *  counts as listed (the card is hidden by fitsPlatforms). */
export function onPlatforms<T extends { id: string; manifest?: Manifest }>(releases: T[], wanted: readonly string[]): T[] {
  const fitting = new Set(releases.filter((release) => fitsPlatforms(release.manifest, wanted)).map((release) => release.id));
  return releases.filter((release) => !fitting.has(release.id) || fitsPlatforms(release.manifest, wanted));
}

export function platformOptions(releases: { manifest?: Manifest }[]): VersionOption[] {
  const listed = new Set(releases.flatMap((release) => releasePlatforms(release.manifest)));
  return KNOWN_PLATFORMS.filter((id) => listed.has(id)).map((id) => ({ value: id, label: platformName(id) }));
}

/** The release to show after choosing a platform: of the same tag, else the newest stable one (`releases` is newest first). */
export function releaseForPlatform<T extends { tag: string; version: string; manifest?: Manifest; yanked?: string }>(
  releases: T[], platform: string, tag: string,
): T | undefined {
  const fitting = releases.filter((release) => releasePlatforms(release.manifest).includes(platform));
  const usable = fitting.filter((release) => release.yanked === undefined);
  return usable.find((release) => release.tag === tag) ?? usable.find((release) => !prerelease(release.version)) ?? usable[0] ?? fitting[0];
}

/** Dropdown entries: the releases of one mod (newest first), then its local checkout / installed local build. With
 *  `platform`, only the releases for it, their labels without goggles names (another dropdown names them). */
export function versionOptions(
  releases: (Pick<KnownMod, "tag" | "version" | "sha256"> & { yanked?: string; manifest?: Manifest })[],
  isInstalled: (release: Pick<KnownMod, "tag" | "sha256">) => boolean,
  local?: { manifest?: Manifest; sha256?: string },
  installedLocal?: Pick<InstalledMod, "version" | "local">,
  platform?: string,
): VersionOption[] {
  if (platform) releases = releases.filter((mod) => releasePlatforms(mod.manifest).includes(platform));
  const latest = releases.find((mod) => mod.yanked === undefined && !prerelease(mod.version));
  const options = releases.map((mod): VersionOption => {
    const notes = [mod === latest ? "latest" : "", isInstalled(mod) ? "installed" : ""].filter(Boolean);
    const same = releases.filter((other) => other.tag === mod.tag);
    const variants = same.map(goggles);
    const named = !platform && !!goggles(mod) && new Set(variants).size === variants.length;
    const variant = same.length < 2 ? "" : ` · ${named ? goggles(mod) : mod.sha256}`;
    return { value: modVariantKey(mod), label: `v${mod.version}${notes.length ? ` (${notes.join(", ")})` : ""}${variant}` };
  });
  if (local && installedLocal?.local && isSameLocalBuild(installedLocal, local)) {
    options.push({ value: LOCAL_VERSION, label: `v${local.manifest?.version ?? installedLocal.version} (local, installed)` });
  } else {
    if (local) {
      const rebuilt = !!installedLocal?.local && local.manifest?.version === installedLocal.version;
      options.push({
        value: LOCAL_VERSION,
        label: local.manifest ? `v${local.manifest.version} (${rebuilt ? "local, rebuilt" : "local"})` : "Local checkout",
      });
    }
    if (installedLocal?.local) {
      options.push({ value: INSTALLED_LOCAL_VERSION, label: `v${installedLocal.version} (installed, local)` });
    }
  }
  return options;
}

export const modSelectionKey = (mod: Pick<KnownMod, "source" | "id">) => `${mod.source.url}\0${mod.id}`;
export const modVariantKey = (mod: Pick<KnownMod, "tag" | "sha256">) => `${mod.tag}:${mod.sha256}`;

export function isInstalledRelease(mod: KnownMod, installed: InstalledMod[]): boolean {
  return installed.some((item) => item.id === mod.id && item.release?.identity.source === mod.source.url &&
    item.release.identity.tag === mod.tag && item.release.identity.sha256 === mod.sha256);
}

export function availableUpdates(mod: InstalledMod, choices: KnownMod[]): KnownMod[] {
  if (!mod.release || !valid(mod.version)) return [];
  const updates = choices.filter((choice) => choice.id === mod.id &&
    choice.source.url === mod.release!.identity.source && choice.yanked === undefined &&
    !prerelease(choice.version) && gt(choice.version, mod.version));
  if (!updates.length) return [];
  updates.sort((a, b) => rcompare(a.version, b.version) || a.tag.localeCompare(b.tag) || a.sha256.localeCompare(b.sha256));
  return updates.filter((choice) => choice.version === updates[0].version);
}

/** Installed without a release (legacy, or incompatible with this tinkerglass): replaced by a marketplace release, or removed. */
export const needsReplacement = (mod: InstalledMod): boolean => !mod.release && !mod.local;

/** Installed without a release source (an install from before the marketplace). */
export const isLegacyMod = (mod: InstalledMod): boolean => needsReplacement(mod) && !mod.incompatible;

export function marketplaceSelection(
  mod: KnownMod, selected: boolean, installed: InstalledMod[], requests: KnownMod[], removed: string[],
): { requests: KnownMod[]; removed: string[] } {
  const previous = installed.find((item) => item.id === mod.id);
  const next = requests.filter((item) => item.id !== mod.id);
  // unselecting a mod that is installed from this source, locally, or without a release removes it
  if (selected) return { requests: next, removed: previous && (needsReplacement(previous) || !!previous.local || previous.release?.identity.source === mod.source.url)
    ? [...new Set([...removed, mod.id])] : removed };
  return {
    requests: isInstalledRelease(mod, installed) ? next : [...next, mod],
    removed: removed.filter((id) => id !== mod.id),
  };
}

/** Installed as an alpha release from the same repository: its other alpha releases are offered too. */
const isInstalledAlpha = (mod: KnownMod, installed: InstalledMod[]): boolean =>
  installed.some(({ id, release }) => id === mod.id && !!release &&
    release.identity.source === mod.source.url && modMaturity(release.manifest) === "alpha");

/** `showAlpha` false leaves out alpha releases, except of mods installed as alpha. */
export function catalogChoices<T extends KnownMod & { trusted: boolean }>(
  mods: T[], installed: InstalledMod[], allowUntrusted: boolean, platform: string, firmware: string, allowUnknown = false, sdk = device.sdk,
  showAlpha = true,
): T[] {
  const permitted = mods.filter((mod) => allowUntrusted || mod.trusted || installedFrom(installed, mod.source.url, mod.id));
  const listed = showAlpha ? permitted : permitted.filter((mod) => modMaturity(mod.manifest) !== "alpha" || isInstalledAlpha(mod, installed));
  const compatible = compatibleReleases(listed, platform, firmware, allowUnknown, sdk);
  const selected = new Set(compatible);
  return mods.filter((mod) => selected.has(mod) || permitted.includes(mod) && isInstalledRelease(mod, installed))
    .sort((a, b) => rcompare(a.version, b.version) || a.tag.localeCompare(b.tag));
}

export function compatibleManifest(manifest: Manifest, platform: string, firmware: string, allowUnknown = false, sdk = device.sdk): boolean {
  if (!firmware) return allowUnknown;
  if (manifest.schema === 2) return !manifest.firmware || manifest.firmware.includes(firmware);
  if (!satisfies(sdk, manifest.sdk)) return false;
  const normalized = firmware.split(".").map((part) => String(Number(part))).join(".");
  if (!valid(normalized)) throw new Error("The connected goggles have an invalid firmware version.");
  return supportsFirmware(manifest, platform, firmware);
}

export function compatibleReleases<T extends KnownMod>(mods: T[], platform: string, firmware: string, allowUnknown = false, sdk = device.sdk): T[] {
  return mods.filter((mod) => mod.yanked === undefined &&
    compatibleManifest(mod.manifest, platform, firmware, allowUnknown, sdk))
    .sort((a, b) => rcompare(a.version, b.version) || a.tag.localeCompare(b.tag));
}

export function catalogReleases(mods: KnownMod[], variants: Record<string, string>): KnownMod[] {
  const grouped = new Map<string, KnownMod[]>();
  for (const mod of mods) {
    const key = modSelectionKey(mod);
    const releases = grouped.get(key) ?? [];
    releases.push(mod);
    grouped.set(key, releases);
  }
  return [...grouped.entries()].map(([key, releases]) =>
    releases.find((mod) => modVariantKey(mod) === variants[key]) ?? releases[0]);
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

type OneOrMany<T extends string> = T | "all" | readonly T[];

/** A marketplace release that is not trusted: shown only with untrusted mods allowed, after the rest. */
export const isUntrustedItem = (item: ListedMod): boolean =>
  item.kind === "remote" && !!item.mod.trust && !isTrusted(item.mod.trust);

type Listed = Pick<KnownMod, "source" | "id">;

const orgOwned = (mod: Listed, org: string) => mod.source.owner.toLowerCase() === org.toLowerCase();

/** The owner a card names under its title: the manifest's name and authors are the publisher's own claim, so a fork
 *  can copy both. Only the organization's own mods need no label. */
export const sourceLabel = (mod: Listed, org = TRUST_POLICY.org): string | null =>
  orgOwned(mod, org) ? null : mod.source.owner;

/** One release per mod ID, so that forks of a mod share a card: from the repository `preferred` names for the ID,
 *  else the organization's, else the first listed. Keeps the order of the first release of each ID. */
export function mergeRepositories<T extends Listed>(
  mods: readonly T[], preferred: (id: string) => string | undefined, org = TRUST_POLICY.org,
): T[] {
  const merged = new Map<string, T>();
  for (const mod of mods) {
    const kept = merged.get(mod.id);
    if (!kept) { merged.set(mod.id, mod); continue; }
    const wanted = preferred(mod.id);
    const rank = (item: T) => item.source.url === wanted ? 0 : orgOwned(item, org) ? 1 : 2;
    if (rank(mod) < rank(kept)) merged.set(mod.id, mod);
  }
  return [...merged.values()];
}

/** Dropdown entries: every repository that lists this mod ID, the organization's first. */
export function repositoryOptions(mods: readonly Listed[], id: string, org = TRUST_POLICY.org): VersionOption[] {
  const sources = new Map<string, Listed>();
  for (const mod of mods) if (mod.id === id) sources.set(mod.source.url, mod);
  return [...sources.values()]
    .sort((a, b) => Number(orgOwned(b, org)) - Number(orgOwned(a, org)) || a.source.url.localeCompare(b.source.url))
    .map((mod) => ({ value: mod.source.url, label: `${mod.source.owner}/${mod.source.repo}` }));
}

/** The owner of the repository of an installed mod that this release, with the same ID but from another repository,
 *  would replace. */
export function replacedOwner(mod: Listed, installed: readonly InstalledMod[]): string | null {
  const other = installed.find((item) => item.id === mod.id && item.release && item.release.identity.source !== mod.source.url);
  if (!other?.release) return null;
  try { return modSource(other.release.identity.source).owner; }
  catch { return other.release.identity.source; }
}

/** The values a filter allows; null when it allows everything ("all", or nothing checked). */
const allowed = <T extends string>(value: OneOrMany<T>): readonly T[] | null =>
  typeof value === "string" ? value === "all" ? null : [value as T] : value.length ? value : null;

/** The manifest of the listed entry itself, whatever version its card shows. */
export const listedManifest = (item: ListedMod): Manifest | undefined =>
  item.kind === "installed" ? item.mod.release?.manifest ?? item.mod.local?.meta.manifest : item.mod.manifest;

/** A filter takes one value or several; a mod passes when it matches any of them. `manifestOf`: what a card shows,
 *  so that the search finds what can be read on it. */
export function filterMods(
  mods: ListedMod[], query: string, origin: OneOrMany<"local" | "remote">,
  status: OneOrMany<ModMaturity>, sort: "name" | "stars" | "downloads" | "attestations" | "author",
  attested: "all" | "yes" | "no" = "all",
  trust: OneOrMany<TrustRole> = "all",
  untrusted: (item: ListedMod) => boolean = isUntrustedItem,
  manifestOf: (item: ListedMod) => Manifest | undefined = listedManifest,
): ListedMod[] {
  const origins = allowed(origin), statuses = allowed(status), trusts = allowed(trust);
  const terms = query.toLocaleLowerCase().trim().split(/\s+/).filter(Boolean);
  return mods.filter((item) => {
    const { kind, mod } = item;
    const local = item.kind === "remote" ? item.local : undefined;
    const itemOrigin = kind === "installed" ? (mod.release ? "remote" : "local") : kind;
    const hasLocal = kind === "remote" && !!local;
    if (origins && !origins.some((wanted) => wanted === itemOrigin || wanted === "local" && hasLocal)) return false;
    const manifest = manifestOf(item);
    if (statuses && (!manifest || !statuses.includes(modMaturity(manifest)))) return false;
    const count = kind === "remote" ? mod.attestations?.length : 0;
    if (attested === "yes" && !count || attested === "no" && count) return false;
    if (trusts && !(kind === "remote" && mod.trust && trusts.some((wanted) => matchesTrust(mod.trust!, wanted)))) return false;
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
    const group = Number(untrusted(a)) - Number(untrusted(b));
    if (group) return group;
    if (sort === "attestations") {
      const order = compareModCounts(a.kind === "remote" ? a.mod.attestations?.length ?? null : null, b.kind === "remote" ? b.mod.attestations?.length ?? null : null);
      if (order) return order;
    }
    if (sort === "stars" || sort === "downloads") {
      const order = compareModCounts(a.kind === "remote" ? a.mod[sort] : null, b.kind === "remote" ? b.mod[sort] : null);
      if (order) return order;
    }
    if (sort === "author") {
      const aManifest = manifestOf(a), bManifest = manifestOf(b);
      const aAuthor = aManifest && authorNames(aManifest)[0];
      const bAuthor = bManifest && authorNames(bManifest)[0];
      if (!aAuthor && bAuthor) return 1;
      if (aAuthor && !bAuthor) return -1;
      if (aAuthor && bAuthor) {
        const order = aAuthor.localeCompare(bAuthor);
        if (order) return order;
      }
    }
    return (manifestOf(a)?.name ?? a.mod.id).localeCompare(manifestOf(b)?.name ?? b.mod.id)
      || a.mod.id.localeCompare(b.mod.id)
      || a.kind.localeCompare(b.kind)
      || (a.kind === "remote" && b.kind === "remote" ? a.mod.source.url.localeCompare(b.mod.source.url) : 0);
  });
}

export const maturityLabel = (maturity: ModMaturity) =>
  maturity === "eol" ? "End of Life" : maturity[0].toUpperCase() + maturity.slice(1);

/** Repositories of the mods preselected on the first installation. */
export const DEFAULT_MODS = [
  "https://github.com/tinkerglass-org/tinkerglass-mod-analog",
  "https://github.com/tinkerglass-org/tinkerglass-mod-osd-fonts",
  "https://github.com/tinkerglass-org/tinkerglass-mod-background",
  "https://github.com/tinkerglass-org/tinkerglass-mod-sounds",
];

export type TrySelection = BuildSelectionState<KnownMod>;

export function keepInstalled(state: TrySelection, id: string, removing = false): TrySelection {
  const remove = state.remove.filter(item => item !== id);
  if (removing) remove.push(id);
  return { ...dropBuildsForMod(state, id), remove, selectedMods: state.selectedMods.filter(m => m.id !== id),
    selectedLocal: state.selectedLocal.filter(item => item !== id) };
}

export function chooseReleases(state: TrySelection, mods: KnownMod[]): TrySelection {
  for (const mod of mods) {
    state = keepInstalled(state, mod.id);
    state.selectedMods.push(mod);
  }
  return state;
}

export function toggleRelease(state: TrySelection, installed: InstalledMod[], mod: KnownMod, selected: boolean, stack: boolean) {
  if (stack && selected && state.selectedMods.some(m => m.id === mod.id)) return keepInstalled(state, mod.id);
  const next = marketplaceSelection(mod, selected, installed, state.selectedMods, state.remove);
  return { ...keepInstalled(state, mod.id), selectedMods: next.requests, remove: next.removed };
}

export function changeVersion(state: TrySelection, installed: InstalledMod[], mod: KnownMod) {
  const chosen = state.selectedMods.some(m => modSelectionKey(m) === modSelectionKey(mod));
  const current = installed.some(m => m.id === mod.id && m.release?.identity.source === mod.source.url);
  if (!chosen && (!current || state.remove.includes(mod.id) || state.selectedLocal.includes(mod.id))) return state;
  return isInstalledRelease(mod, installed) ? keepInstalled(state, mod.id) : chooseReleases(state, [mod]);
}
