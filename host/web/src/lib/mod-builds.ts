import {
  buildArchiveUrl, discoverBuilds, downloadBuildArchive, proxyFeatures, resolveBuild,
  type BuildDescriptor, type Discovery, type ProxyFeatures, type PullInfo,
} from "#core/mod/builds.ts";
import type { ModSource } from "#core/mod/source.ts";
import { marketplaceRequest, proxyUrl } from "./mod-proxy.ts";
import { withExtraSources, type ExtraSource } from "./extra-sources.ts";

let featuresCache: { proxy: string; value: Promise<ProxyFeatures> } | undefined;

/** Capabilities of the configured marketplace, cached for this page. */
export function features(): Promise<ProxyFeatures> {
  const proxy = proxyUrl();
  if (featuresCache?.proxy !== proxy) {
    const value = marketplaceRequest(() => proxyFeatures(proxy));
    featuresCache = { proxy, value };
    value.catch(() => { if (featuresCache?.value === value) featuresCache = undefined; });
  }
  return featuresCache.value;
}

export function resolveBrowserBuild(source: ModSource, target: { pull: number } | { ref: string }):
  Promise<{ build: BuildDescriptor; pull?: PullInfo }> {
  return marketplaceRequest(() => resolveBuild(proxyUrl(), source, target));
}

export function downloadBrowserBuild(build: BuildDescriptor): Promise<Uint8Array> {
  return marketplaceRequest(() => downloadBuildArchive(proxyUrl(), build));
}

export async function discover(sources?: ExtraSource[]): Promise<Discovery> {
  // a proxy that says it has no discovery is not asked: the request would only fail
  if ((await features().catch(() => null))?.discover === false) {
    const notice = "This mod proxy does not list pull request builds.";
    return withExtraSources({ pulls: [], repositories: [], stale: false, generatedAt: new Date().toISOString(), notice }, sources);
  }
  const base = await marketplaceRequest(() => discoverBuilds(proxyUrl())).catch((error) => {
    if (!sources?.length) throw error;
    return { pulls: [], repositories: [], stale: false, generatedAt: new Date().toISOString(), notice: String(error) };
  });
  return withExtraSources(base, sources);
}

export function buildArchiveLink(build: BuildDescriptor): string {
  return buildArchiveUrl(proxyUrl(), build);
}

export type { BuildDescriptor, Discovery, ProxyFeatures, PullInfo };
