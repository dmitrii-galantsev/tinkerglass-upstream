import { MOD_RELEASE_ASSET } from "../../core/src/mod/release.ts";
import { ModRepositoryError, requireGitHubModTopic } from "../../core/src/mod/source.ts";
import { MAX_BUNDLE_BYTES, MAX_BUNDLES } from "./attest.ts";
import { checkUrl, httpGet, ProxyError, type Fetched } from "./http.ts";
import { decodeSnappyBlock, SnappySizeError } from "./snappy.ts";

export const GITHUB_HOST = "github.com";
const GITHUB_API = "https://api.github.com";
const BUNDLE_ORIGIN = "https://tmaproduction.blob.core.windows.net";
export interface ForgeRelease {
  tag: string;
  releaseId: number;
  assetId: number;
  size?: number;
  sha256?: string;
  download: string;
}

export interface Forge {
  release(path: string, tag?: string): Promise<ForgeRelease>;
  stars(path: string): Promise<number>;
  /** bundles with GitHub's attestation id when it can be told (from the bundle URL) */
  attestations(path: string, sha256: string): Promise<{ bundle: unknown; githubId?: number }[]>;
  get(url: string, accept: string, max?: number, limitStatus?: number): Promise<Fetched>;
}

export interface ForgeContext {
  fetch: typeof fetch;
  signal: AbortSignal;
  timeoutMs: number;
  env: Record<string, string | undefined>;
}

export const JSON_LIMIT = 2 * 1024 * 1024;
const record = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);
const id = (value: unknown): value is number => typeof value === "number" && Number.isSafeInteger(value) && value > 0;

export function makeForge(ctx: ForgeContext): Forge {
  const api = GITHUB_API;
  const origins = new Set([api, `https://${GITHUB_HOST}`]);
  const allowedOrigins = new Set([...origins, BUNDLE_ORIGIN,
    "https://objects.githubusercontent.com", "https://release-assets.githubusercontent.com"]);
  const token = ctx.env.TG_PROXY_TOKEN_GITHUB_COM || ctx.env.GITHUB_TOKEN || undefined;
  const header = ["authorization", `Bearer ${token ?? ""}`] as [string, string];

  const get = (url: string, accept: string, max = JSON_LIMIT, limitStatus = 502, auth = true) =>
    httpGet(url, {
      fetch: ctx.fetch, signal: ctx.signal, timeoutMs: ctx.timeoutMs, accept, max, limitStatus, allowedOrigins,
      ...(auth && token && origins.has(checkUrl(url).origin) ? { auth: header } : {}),
    });
  const getBundle = (url: string) => httpGet(url, {
    fetch: ctx.fetch, signal: ctx.signal, timeoutMs: ctx.timeoutMs, accept: "application/x-snappy",
    max: MAX_BUNDLE_BYTES, limitStatus: 413, allowedOrigins: new Set([BUNDLE_ORIGIN]),
  });

  async function json(url: string, notFound = "not found upstream"): Promise<unknown> {
    const res = await get(url, "application/json");
    if (res.status === 404) throw new ProxyError(404, notFound);
    if (res.status !== 200) throw new ProxyError(502, `forge answered HTTP ${res.status}`, true);
    try { return JSON.parse(new TextDecoder().decode(res.body)); } catch { throw new ProxyError(502, "forge sent invalid JSON"); }
  }

  const sizeOf = (value: unknown) => {
    if (value === undefined || value === null) return undefined;
    if (typeof value !== "number" || !Number.isSafeInteger(value) || value < 0) throw new ProxyError(502, "invalid asset size");
    return value;
  };
  const shaOf = (value: unknown) => {
    if (value === undefined || value === null) return undefined;
    if (typeof value !== "string" || !/^sha256:[0-9a-f]{64}$/.test(value)) throw new ProxyError(502, "invalid asset digest");
    return value.slice(7);
  };

  const forge: Forge = {
    get,
    async release(path, tag) {
      const repository = await json(`${api}/repos/${path}`, "repository not found");
      try { requireGitHubModTopic(repository, `https://${GITHUB_HOST}/${path}`); }
      catch (error) {
        if (error instanceof ModRepositoryError) throw new ProxyError(422, error.message);
        throw error;
      }
      const base = `${api}/repos/${path}/releases`;
      const r = await json(tag === undefined ? `${base}/latest` : `${base}/tags/${encodeURIComponent(tag)}`, "release not found");
      if (!record(r) || typeof r.url !== "string" || typeof r.tag_name !== "string" || !id(r.id) || !Array.isArray(r.assets) ||
          typeof r.draft !== "boolean" || typeof r.prerelease !== "boolean")
        throw new ProxyError(502, "invalid release response");
      const releaseUrl = checkUrl(r.url);
      const releasePath = /^\/repos\/([^/]+\/[^/]+)\/releases\/([0-9]+)$/.exec(releaseUrl.pathname);
      if (releaseUrl.origin !== api || releaseUrl.search || releaseUrl.hash || !releasePath ||
          releasePath[2] !== String(r.id))
        throw new ProxyError(502, "invalid release identity");
      if (releasePath[1].toLowerCase() !== path)
        throw new ProxyError(422, "repository moved; select the new source explicitly");
      if (r.draft || r.prerelease) throw new ProxyError(422, "release is not stable");
      const all = r.assets.filter(record);
      const found = all.filter((a) => a.name === MOD_RELEASE_ASSET);
      if (found.length !== 1 || all.length !== 1) throw new ProxyError(422, `release must have exactly one ${MOD_RELEASE_ASSET} asset`);
      const asset = found[0];
      if (!id(asset.id) || asset.state !== "uploaded")
        throw new ProxyError(422, "release asset is not uploaded");
      const download = `${api}/repos/${path}/releases/assets/${asset.id}`;
      return {
        tag: r.tag_name, releaseId: r.id, assetId: asset.id, download,
        ...(sizeOf(asset.size) !== undefined ? { size: sizeOf(asset.size)! } : {}),
        ...(shaOf(asset.digest) ? { sha256: shaOf(asset.digest)! } : {}),
      };
    },
    async stars(path) {
      const r = await json(`${api}/repos/${path}`);
      const n = record(r) ? r.stargazers_count : undefined;
      if (typeof n !== "number" || !Number.isSafeInteger(n) || n < 0) throw new ProxyError(502, "invalid star count");
      return n;
    },
    async attestations(path, sha256) {
      let next: string | undefined = `${api}/repos/${path}/attestations/sha256:${sha256}?per_page=100`;
      const seen = new Set<string>();
      const bundles: { bundle: unknown; githubId?: number }[] = [];
      let bytes = 0;
      const add = (bundle: unknown, githubId?: number) => {
        bytes += Buffer.byteLength(JSON.stringify(bundle));
        if (bundles.push({ bundle, ...(githubId !== undefined ? { githubId } : {}) }) > MAX_BUNDLES || bytes > MAX_BUNDLE_BYTES) throw new ProxyError(413, "too many attestations");
      };
      for (let page = 0; next; page++) {
        if (page >= 10) throw new ProxyError(502, "too many attestation pages");
        if (seen.has(next)) throw new ProxyError(502, "attestation pagination loop");
        seen.add(next);
        const res = await get(next, "application/json");
        if (res.status === 404 && page === 0) return [];
        if (res.status !== 200) throw new ProxyError(502, `forge answered HTTP ${res.status}`);
        let body: unknown;
        try { body = JSON.parse(new TextDecoder().decode(res.body)); } catch { throw new ProxyError(502, "forge sent invalid JSON"); }
        if (!record(body) || !Array.isArray(body.attestations)) throw new ProxyError(502, "invalid attestation response");
        for (const item of body.attestations) {
          if (!record(item)) throw new ProxyError(502, "invalid attestation entry");
          if (item.bundle !== undefined && item.bundle !== null) add(item.bundle);
          else if (typeof item.bundle_url === "string") {
            let bundleUrl: URL;
            try { bundleUrl = checkUrl(item.bundle_url); }
            catch { throw new ProxyError(502, "invalid attestation bundle URL"); }
            if (bundleUrl.origin !== BUNDLE_ORIGIN || bundleUrl.hash || !/\/[A-Za-z0-9._-]+\.json\.sn$/.test(bundleUrl.pathname))
              throw new ProxyError(502, "invalid attestation bundle URL");
            const file = await getBundle(bundleUrl.href);
            if (file.status !== 200) throw new ProxyError(502, `bundle download answered HTTP ${file.status}`);
            const githubId = Number(/\/(\d+)\.json\.sn$/.exec(bundleUrl.pathname)?.[1]);
            try { add(JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(decodeSnappyBlock(file.body, MAX_BUNDLE_BYTES))), Number.isSafeInteger(githubId) && githubId > 0 ? githubId : undefined); }
            catch (error) {
              if (error instanceof ProxyError) throw error;
              if (error instanceof SnappySizeError) throw new ProxyError(413, "attestation bundle exceeds size limit");
              throw new ProxyError(502, "invalid bundle JSON");
            }
          } else throw new ProxyError(502, "attestation entry has no bundle");
        }
        const link = /<([^>]+)>\s*;\s*rel="?next"?/.exec(res.headers.get("link") ?? "");
        next = link ? new URL(link[1], res.url).href : undefined;
      }
      return bundles;
    },
  };
  return forge;
}
