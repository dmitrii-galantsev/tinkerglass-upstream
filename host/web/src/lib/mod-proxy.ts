import { announceProxiedMod, downloadProxiedMod, fetchProxiedAttestations, listKnownMods as listMods } from "#core/mod-proxy.ts";
import { modSource, type ModSource } from "#core/mod/source.ts";

export function proxyUrl(): string {
  const configured: string = import.meta.env?.VITE_TG_MOD_PROXY || "https://api.tinkerglass.org";
  const base = new URL(import.meta.env?.BASE_URL || "/", location.origin);
  return new URL(configured, base).href.replace(/\/$/, "");
}

async function marketplaceRequest<T>(request: () => Promise<T>): Promise<T> {
  try { return await request(); }
  catch (error) {
    const message = error instanceof Error ? error.message : String(error);
    throw new Error(message.replace(/\b(?:mod )?proxy\b/gi, "marketplace"), { cause: error });
  }
}

export const listKnownMods = () => marketplaceRequest(() => listMods(proxyUrl(), true));
export const loadAttestations = (digest: string) => marketplaceRequest(() => fetchProxiedAttestations(proxyUrl(), digest));
export const downloadBrowserMod = (source: ModSource, tag?: string, unattested = false) =>
  marketplaceRequest(() => downloadProxiedMod(proxyUrl(), source, tag, { unattested }));

export function downloadSelectedMod(source: ModSource, tags: Record<string, string>, unattested = false) {
  const tag = tags[source.url];
  if (!tag) throw new Error(`Select a version for ${source.url}.`);
  return downloadBrowserMod(source, tag, unattested);
}

export async function addBrowserRepository(input: string, selected: string[]): Promise<{ url: string; tag: string }> {
  const url = input.trim();
  if (/\s/.test(url)) throw new Error("Enter one repository URL at a time.");
  const source = modSource(url);
  if (selected.includes(source.url)) throw new Error("This repository is already selected.");
  const tag = await marketplaceRequest(() => announceProxiedMod(proxyUrl(), source));
  return { url: source.url, tag };
}

export type { KnownMod } from "#core/mod-proxy.ts";
