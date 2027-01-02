// A site with mods of its own (tools/site) and trust in them: it was built with their digests, as with its platform bundle's.
import type { KnownMod } from "#core/mod/proxy.ts";
import { summaryTrust, type ModTrust } from "#core/mod/trust.ts";

/** what the site calls itself. Its marketplace is a set of files: nothing can be added to it. */
export const SITE_LABEL: string | undefined = import.meta.env?.VITE_TG_SITE || undefined;
/** the archives it vouches for, by sha256 */
export const SITE_MODS: ReadonlySet<string> = new Set(JSON.parse(import.meta.env?.VITE_TG_SITE_MODS || "[]") as string[]);

export const withSite = (trust: ModTrust, digest: string, site = SITE_MODS): ModTrust =>
  site.has(digest) ? { ...trust, site: true } : trust;

/** What the listing claims about a mod, for filtering; installs verify (`trustOf`). */
export const claimedTrust = (mod: Pick<KnownMod, "attestations" | "source" | "tag" | "sha256">, site = SITE_MODS): ModTrust =>
  withSite(summaryTrust(mod.attestations ?? [], mod.source, mod.tag), mod.sha256, site);
