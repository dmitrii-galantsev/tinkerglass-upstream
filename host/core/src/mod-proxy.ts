import { device } from "./contract.ts";
import { boundedBody, type GitHubRelease } from "./github-mod.ts";
import { validateManifest, type Manifest } from "./mod/manifest.ts";
import { verifyModReleaseIdentity } from "./mod-identity.ts";
import { parseAttestationBundle, type SigstoreBundle } from "./mod-attestation.ts";
import { GITHUB_ACTIONS_ISSUER, verifyAttestation } from "./sigstore.ts";
import { modSource, sameModSource, type ModSource } from "./mod/source.ts";

export interface KnownMod {
  source: ModSource;
  tag: string;
  sha256: string;
  /** mod.json id of the listed release; several repositories may use the same one */
  id: string;
  name: string;
  summary: string;
  version: string;
  manifest: Extract<Manifest, { schema: 3 }>;
  downloads: number;
  stars: number | null;
  /** cached attestation bundles for this archive; not a verification result */
  attestations: number;
  yanked?: string;
}

export function compareModCounts(a: number | null, b: number | null): number {
  if (a === null) return b === null ? 0 : 1;
  if (b === null) return -1;
  return b - a;
}

export function modProxyUrl(input: string): string {
  const url = new URL(input);
  if (!["http:", "https:"].includes(url.protocol) || url.username || url.password || url.search || url.hash)
    throw new Error("mod proxy must be an HTTP(S) URL without credentials, query or fragment");
  return url.href.replace(/\/$/, "");
}

async function request(url: string, method: "GET" | "POST" = "GET"): Promise<Response> {
  let response: Response;
  try {
    response = await fetch(url, { method, mode: "cors", credentials: "omit", cache: "no-store", redirect: "error" });
  } catch (error) {
    throw new Error("cannot reach the mod proxy", { cause: error });
  }
  if (!response.ok) {
    const text = new TextDecoder().decode(await boundedBody(response, 4096));
    let message = `HTTP ${response.status}`;
    try {
      const value: unknown = JSON.parse(text);
      if (value && typeof value === "object" && "error" in value && typeof value.error === "string")
        message = value.error;
    } catch { message += `: ${text.slice(0, 200)}`; }
    throw new Error(`mod proxy: ${message}`);
  }
  return response;
}

export async function listKnownMods(proxy: string, allReleases = false): Promise<KnownMod[]> {
  const base = modProxyUrl(proxy);
  const response = await request(`${base}/mods`);
  const value: unknown = JSON.parse(new TextDecoder().decode(await boundedBody(response, 16 * 1024 * 1024)));
  if (!value || typeof value !== "object" || !("mods" in value) || !Array.isArray(value.mods))
    throw new Error("invalid mod proxy listing");
  const mods = value.mods.flatMap((item: unknown) => {
    if (!item || typeof item !== "object" || !("url" in item) || typeof item.url !== "string" ||
        !("releases" in item) || !Array.isArray(item.releases) || !item.releases.length ||
        !("downloads" in item) || typeof item.downloads !== "number" || !Number.isSafeInteger(item.downloads) || item.downloads < 0 ||
        !("stars" in item) || !(item.stars === null || typeof item.stars === "number" && Number.isSafeInteger(item.stars) && item.stars >= 0) ||
        ("yanked" in item && typeof item.yanked !== "string"))
      throw new Error("invalid mod proxy listing entry");
    const source = modSource(item.url);
    if (source.url !== item.url || source.owner.includes("/")) throw new Error("invalid mod proxy source");
    const downloads = item.downloads, stars = item.stars;
    const modYank = "yanked" in item && typeof item.yanked === "string" ? item.yanked : undefined;
    const latest = "latest" in item && typeof item.latest === "string"
      ? item.releases.find((release: unknown) => !!release && typeof release === "object" && "tag" in release && release.tag === item.latest)
      : undefined;
    const releases: unknown[] = allReleases ? item.releases : [latest ?? item.releases[0]];
    const tags = new Set<string>();
    return releases.map((release) => {
      if (!release || typeof release !== "object" || !("tag" in release) ||
          typeof release.tag !== "string" || !/^v?\d[0-9A-Za-z.+-]{0,63}$/.test(release.tag) ||
          !("sha256" in release) || typeof release.sha256 !== "string" || !/^[0-9a-f]{64}$/.test(release.sha256) ||
          !("manifest" in release) ||
          !release.manifest || typeof release.manifest !== "object" ||
          !("id" in release.manifest) || typeof release.manifest.id !== "string" || !/^[a-z][a-z0-9_]{1,31}$/.test(release.manifest.id) ||
          !("name" in release.manifest) || typeof release.manifest.name !== "string" ||
          !("summary" in release.manifest) || typeof release.manifest.summary !== "string" ||
          !("version" in release.manifest) || typeof release.manifest.version !== "string" ||
          ("yanked" in release && typeof release.yanked !== "string"))
        throw new Error("invalid mod proxy release listing");
      if (tags.has(release.tag)) throw new Error("duplicate mod proxy release tag");
      tags.add(release.tag);
      const manifest = validateManifest(release.manifest, "mod proxy release listing");
      if (manifest.schema !== 3 ||
          (manifest.description !== undefined && typeof manifest.description !== "string") ||
          (manifest.license !== undefined && typeof manifest.license !== "string"))
        throw new Error("invalid mod proxy release listing");
      const yanked = modYank ?? ("yanked" in release && typeof release.yanked === "string" ? release.yanked : undefined);
      const attestations = "attestations" in release && typeof release.attestations === "number" &&
        Number.isSafeInteger(release.attestations) && release.attestations > 0 ? release.attestations : 0;
      return {
        source, tag: release.tag, attestations, id: manifest.id, name: manifest.name, summary: manifest.summary,
        sha256: release.sha256,
        version: manifest.version, manifest, downloads, stars,
        ...(yanked !== undefined ? { yanked } : {}),
      };
    });
  });
  return mods;
}

/** Resolve a repository without counting an archive download. */
export async function announceProxiedMod(proxy: string, input: ModSource): Promise<string> {
  const source = modSource(input.url);
  if (!sameModSource(source, input)) throw new Error("invalid mod source");
  const repo = new URL(source.url);
  const response = await request(`${modProxyUrl(proxy)}/mods/${repo.hostname}${repo.pathname}`, "POST");
  const value: unknown = JSON.parse(new TextDecoder().decode(await boundedBody(response, 16 * 1024 * 1024)));
  if (!value || typeof value !== "object" || !("url" in value) || value.url !== source.url ||
      !("latest" in value) || typeof value.latest !== "string" ||
      !/^v?\d[0-9A-Za-z.+-]{0,63}$/.test(value.latest) ||
      !("releases" in value) || !Array.isArray(value.releases))
    throw new Error("invalid mod proxy announcement");
  const release: unknown = value.releases.find((item: unknown) =>
    !!item && typeof item === "object" && "tag" in item && item.tag === value.latest);
  if (!release || typeof release !== "object" || !("sha256" in release) ||
      typeof release.sha256 !== "string" || !/^[0-9a-f]{64}$/.test(release.sha256))
    throw new Error("invalid mod proxy announcement");
  const yanked = "yanked" in value ? value.yanked : "yanked" in release ? release.yanked : undefined;
  if (yanked !== undefined) {
    if (typeof yanked !== "string") throw new Error("invalid mod proxy announcement");
    throw new Error(`mod proxy: yanked: ${yanked}`);
  }
  return value.latest;
}

export interface ProxiedDownloadOptions {
  /** install without a valid attestation (the marketplace is then trusted for who built the archive) */
  unattested?: boolean;
}

/**
 * The proxy supplies release identity; archive contents are verified against it locally. Unless
 * `unattested`, the hash of the downloaded bytes must also be attested by a Sigstore signature that
 * GitHub Actions issued for this repository and release tag, so the proxy cannot substitute an archive.
 */
export async function downloadProxiedMod(proxy: string, input: ModSource, tag?: string, options: ProxiedDownloadOptions = {}): Promise<GitHubRelease> {
  const source = modSource(input.url);
  if (!sameModSource(source, input))
    throw new Error("invalid mod source");
  const repo = new URL(source.url);
  const base = `${modProxyUrl(proxy)}/mods/${repo.hostname}${repo.pathname}`;
  const response = await request(`${base}/-/releases/${encodeURIComponent(tag ?? "latest")}/archive`);
  const resolved = response.headers.get("x-mod-tag");
  const sha256 = response.headers.get("x-mod-sha256");
  const releaseId = response.headers.get("x-mod-release-id");
  const assetId = response.headers.get("x-mod-asset-id");
  if (tag && resolved !== tag) throw new Error("mod proxy returned a different release tag");
  const positiveId = (value: string | null) =>
    value && /^[1-9]\d*$/.test(value) && Number.isSafeInteger(Number(value)) ? Number(value) : null;
  const release = positiveId(releaseId);
  const asset = positiveId(assetId);
  if (release === null || asset === null) throw new Error("mod proxy returned invalid release identity");
  const archive = await boundedBody(response, device.limits.ram_bytes);
  const verified = await verifyModReleaseIdentity(source, {
    schema: 1, source: source.url, tag: resolved, releaseId: release, assetId: asset, sha256,
  }, archive);
  if (options.unattested) return verified;
  const expect = { issuer: GITHUB_ACTIONS_ISSUER, repository: source.url, ref: `refs/tags/${verified.tag}` };
  const reasons: string[] = [];
  for (const { bundle } of await fetchProxiedAttestations(proxy, verified.digest)) {
    const verdict = await verifyAttestation(bundle, verified.digest, expect);
    if (verdict.verified) return { ...verified, attestation: verdict };
    reasons.push(verdict.error ?? "not verified");
  }
  throw new Error(`${source.url}@${verified.tag} has no valid attestation (${reasons.join("; ") || "none stored"})`);
}

/** The proxy's stored bundles for an archive digest; each one is checked to attest that digest. */
export async function fetchProxiedAttestations(proxy: string, digest: string): Promise<{ bundle: SigstoreBundle; githubId?: number }[]> {
  if (!/^[0-9a-f]{64}$/.test(digest)) throw new Error("invalid archive digest");
  const response = await request(`${modProxyUrl(proxy)}/attestations/sha256/${digest}`);
  const value: unknown = JSON.parse(new TextDecoder().decode(await boundedBody(response, 16 * 1024 * 1024)));
  if (!value || typeof value !== "object" || !("bundles" in value) || !Array.isArray(value.bundles))
    throw new Error("invalid mod proxy attestation set");
  const ids: unknown = "githubIds" in value ? value.githubIds : [];
  return value.bundles.map((bundle: unknown, i) => {
    const id = Array.isArray(ids) ? ids[i] : undefined;
    return { bundle: parseAttestationBundle(bundle, digest),
      ...(typeof id === "number" && Number.isSafeInteger(id) && id > 0 ? { githubId: id } : {}) };
  });
}
