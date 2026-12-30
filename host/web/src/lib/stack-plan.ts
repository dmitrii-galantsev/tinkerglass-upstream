// The stack site's install table: one row per mod, where it comes from, and what each choice does to the goggles.
import { compareBuild, valid } from "semver";
import type { Bundle } from "#core/bundle.ts";
import type { InstalledMod } from "#core/mod/installed.ts";
import { isCore } from "#core/mod/manifest.ts";
import type { KnownMod } from "#core/mod/proxy.ts";
import { TRUST_POLICY } from "#core/mod/trust.ts";
import { needsReplacement } from "./mod-catalog.ts";

export type SourceKind = "original" | "unreleased" | "fork" | "other";
export interface Source { kind: SourceKind; repository: string; href: string }
export const SOURCE_LABELS: Record<SourceKind, string> = {
  original: "Original", unreleased: "Original, unreleased", fork: "Fork", other: "Other author",
};

export type Verb = "Install" | "Upgrade" | "Downgrade" | "Reinstall" | "Switch";
export type Choice = "keep" | "skip" | "change" | "uninstall" | "build";
export interface Candidate { key: string; version: string; source: Source; release?: KnownMod }
export interface Row {
  id: string; name: string; summary: string;
  installed: { version: string; kind: SourceKind | null } | null;
  /** what can be put on: this site's build first, then a release */
  candidates: Candidate[];
  /** it cannot stay as it is: from before the marketplace, or built for another tinkerglass */
  outdated: boolean;
}

const ORG = `https://github.com/${TRUST_POLICY.org}/`;
const releaseKind = (url: string): SourceKind => url.startsWith(ORG) ? "original" : "other";
const repositoryName = (url: string) => url.replace("https://github.com/", "");

export interface FactSource {
  id: string; path: string | null;
  source: { url: string; ref: string | null; rev: string } | null;
  last: { repo: string | null } | null;
}

/** Where the site's build of a mod comes from: a pinned release or branch, or this site's own tree. */
export function siteSource(fact: FactSource | undefined, repo: string, head: string | null): Source {
  if (fact?.source) {
    const { url, ref, rev } = fact.source;
    const kind = !url.startsWith(ORG) ? "fork" : /^v\d/.test(ref ?? "") ? "original" : "unreleased";
    return { kind, repository: repositoryName(url), href: `${url}/tree/${rev}` };
  }
  return { kind: fact?.last?.repo?.startsWith(ORG) ? "original" : "fork", repository: repositoryName(repo),
    href: fact?.path ? `${repo}/tree/${head ?? "HEAD"}/${fact.path}` : repo };
}

export const newer = (a: string, b: string) => !!valid(a) && !!valid(b) && compareBuild(a, b) > 0;

export function verbFor(installed: Row["installed"], to: Pick<Candidate, "version" | "source">): Verb {
  if (!installed) return "Install";
  if (installed.kind && installed.kind !== to.source.kind) return "Switch";
  if (newer(to.version, installed.version)) return "Upgrade";
  return newer(installed.version, to.version) ? "Downgrade" : "Reinstall";
}

/** `releases`: the newest one that fits these goggles, per repository and mod. */
export function planRows(bundled: Bundle["meta"]["mods"], installed: readonly InstalledMod[], releases: readonly KnownMod[],
  sources: (id: string) => Source, chosen: readonly KnownMod[] = []): Row[] {
  const candidate = (release: KnownMod): Candidate => ({ key: `${release.source.url} ${release.tag}`, version: release.version, release,
    source: { kind: releaseKind(release.source.url), repository: repositoryName(release.source.url),
      href: `${release.source.url}/releases/tag/${encodeURIComponent(release.tag)}` } });
  const rows = bundled.map(({ manifest }): Row => {
    const site: Candidate = { key: "site", version: manifest.version, source: sources(manifest.id) };
    const on = installed.find((mod) => mod.id === manifest.id);
    const own = on?.release?.identity.source;
    const others = releases.filter((mod) => mod.id === manifest.id && (mod.source.url.startsWith(ORG) || mod.source.url === own))
      // the same release a second time says nothing
      .filter((mod) => !(site.source.kind === "original" && releaseKind(mod.source.url) === "original" && !newer(mod.version, site.version)));
    return { id: manifest.id, name: manifest.name, summary: manifest.summary, outdated: !!on && needsReplacement(on),
      installed: on ? { version: on.version, kind: on.local ? site.source.kind : own ? releaseKind(own) : null } : null,
      candidates: [site, ...others.map(candidate)] };
  });
  const listed = new Set(rows.map((row) => row.id));
  for (const on of installed.filter((mod) => !listed.has(mod.id))) {
    listed.add(on.id);
    const own = on.release?.identity.source ?? on.incompatible?.source;
    const manifest = on.release?.manifest ?? on.local?.meta.manifest;
    const picked = chosen.find((mod) => mod.id === on.id);
    const update = releases.find((mod) => mod.id === on.id && mod.source.url === own && (newer(mod.version, on.version) || needsReplacement(on)));
    rows.push({ id: on.id, name: manifest?.name ?? on.id, summary: manifest?.summary ?? "", outdated: needsReplacement(on),
      installed: { version: on.version, kind: own ? releaseKind(own) : null },
      candidates: [...new Set([picked, update])].flatMap((mod) => mod ? [candidate(mod)] : []) });
  }
  for (const mod of chosen.filter((item) => !listed.has(item.id)))
    rows.push({ id: mod.id, name: mod.manifest.name, summary: mod.manifest.summary, installed: null, outdated: false, candidates: [candidate(mod)] });
  return rows;
}

/** What this site's platform is to the installed one. Build names carry no order, so the versions of the core modules and of the
 *  mods built with them decide; when they disagree or are all the same, it is another build and nothing more is known. */
export function platformVerb(bundle: Bundle, installed: { version: string; mods: readonly InstalledMod[] } | null,
  core: readonly { id: string; version: string }[] = []): Verb | "Keep" {
  if (!installed) return "Install";
  if (installed.version === bundle.meta.version) return "Keep";
  const on = new Map([...core.filter((mod) => isCore(mod.id)), ...installed.mods.filter((mod) => mod.local)].map((mod) => [mod.id, mod.version]));
  const pairs = bundle.meta.mods.flatMap(({ manifest }) => on.has(manifest.id) ? [{ to: manifest.version, from: on.get(manifest.id)! }] : []);
  const up = pairs.some(({ to, from }) => newer(to, from)), down = pairs.some(({ to, from }) => newer(from, to));
  if (up === down) return "Switch";
  return up ? "Upgrade" : "Downgrade";
}

/** "Upgrade 2 mods, uninstall 1" */
export function summarize(verbs: readonly (Verb | "Uninstall")[]): string {
  const order = ["Install", "Upgrade", "Downgrade", "Switch", "Reinstall", "Uninstall"] as const;
  const parts = order.flatMap((verb) => {
    const n = verbs.filter((item) => item === verb).length;
    return n ? [{ verb, n }] : [];
  });
  return parts.map(({ verb, n }, i) => `${i ? verb.toLowerCase() : verb} ${n}${i ? "" : n === 1 ? " mod" : " mods"}`).join(", ");
}
