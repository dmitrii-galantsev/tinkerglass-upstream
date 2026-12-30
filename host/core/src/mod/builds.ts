// Client for the mod proxy's GitHub Actions build routes (PR, branch and commit trials).
// The proxy unwraps and caches the artifact; every byte and descriptor is checked here again,
// like release downloads.
import { sha256Hex } from "../bundle.ts";
import { device } from "../contract.ts";
import { boundedBody } from "../github-mod.ts";
import { isCore, validateManifest, type Manifest, type ModMaturity } from "./manifest.ts";
import { ModProxyHttpError, modProxyUrl, repoPath, request, validTag } from "./proxy.ts";
import { githubModSource, modSource, sameModSource, type ModSource } from "./source.ts";
import proxyContract from "../../../../contract/mod-proxy.json" with { type: "json" };
import { valid } from "semver";

/** The platform repository whose builds are platform PR trials (not mod builds). */
export const PLATFORM_REPOSITORY_URL = `https://github.com/${String(proxyContract.platform_repository).toLowerCase()}`;

export type BuildKind = "mod" | "platform";
export type BuildEvent = "pull_request" | "push" | "workflow_dispatch";

export interface PullInfo {
  number: number;
  title: string;
  author: string;
  url: string;
  state: "open" | "closed";
  merged: boolean;
  draft: boolean;
}

export interface BuildDescriptor {
  schema: 1;
  repository: string;
  commit: string;
  kind: BuildKind;
  run: { id: number; event: BuildEvent; url: string; createdAt: string };
  artifact: { id: number; name: string; expiresAt: string };
  sha256: string;
  size: number;
  cachedAt: string;
  mod?: { manifest: Extract<Manifest, { schema: 3 }>; sdk: string; panel: boolean };
  platform?: {
    version: string;
    sdk: string;
    git?: string;
    built?: string;
    mods: { id: string; name: string; version: string; summary: string; maturity: ModMaturity }[];
  };
}

export type GitHubTarget =
  | { kind: "repo"; source: ModSource }
  | { kind: "release"; source: ModSource; tag: string }
  | { kind: "pull"; source: ModSource; number: number }
  | { kind: "run"; source: ModSource; run: number }
  | { kind: "ref"; source: ModSource; ref: string };

export interface ProxyFeatures { builds: boolean; discover: boolean }

export interface Discovery {
  generatedAt: string;
  stale: boolean;
  pulls: {
    repository: string; number: number; title: string; author: string; url: string;
    draft: boolean; updatedAt: string; kind: BuildKind; commit?: string;
    /** list the entry came from (client-side extra sources); proxy entries leave it unset */
    source?: string; trusted?: boolean;
  }[];
  repositories: {
    repository: string; description: string; stars: number; updatedAt: string;
    source?: string; trusted?: boolean;
  }[];
  /** client-side note when extra sources were incomplete (rate limit, network) */
  notice?: string;
}

const REF = /^(?!\/)(?!.*\/\/)(?!.*\.\.)[A-Za-z0-9._/-]{1,200}(?<!\/)$/;
const MOD_ID = /^[a-z][a-z0-9_]{1,31}$/;
const HEX40 = /^[0-9a-f]{40}$/;
const HEX64 = /^[0-9a-f]{64}$/;
const TARGET_ERROR = "Expected a github.com repository, pull request, Actions run, commit, branch or release URL.";

const record = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);

function onlyKeys(value: Record<string, unknown>, allowed: readonly string[], where: string): void {
  for (const key of Object.keys(value)) if (!allowed.includes(key)) throw new Error(`invalid ${where}: unexpected ${key}`);
}

const string = (value: unknown, where: string, max = 1024): string => {
  if (typeof value !== "string" || !value || value.length > max) throw new Error(`invalid ${where}`);
  return value;
};
const positive = (value: unknown, where: string): number => {
  if (typeof value !== "number" || !Number.isSafeInteger(value) || value <= 0) throw new Error(`invalid ${where}`);
  return value;
};

function decodeSegment(segment: string): string {
  try { return decodeURIComponent(segment); } catch { throw new Error(TARGET_ERROR); }
}

/** Parse a pasted github.com repository, release, pull request, commit or tree URL. Queries and
 *  fragments are ignored; credentials, other hosts and http are rejected. */
export function parseGitHubTarget(input: string): GitHubTarget {
  let text = input.trim();
  if (!text || /\s/.test(text)) throw new Error(TARGET_ERROR);
  if (/^(?:www\.)?github\.com(?:\/|$)/i.test(text)) text = `https://${text}`;
  let url: URL;
  try { url = new URL(text); } catch { throw new Error(TARGET_ERROR); }
  if (url.protocol !== "https:" || (url.hostname !== "github.com" && url.hostname !== "www.github.com") ||
      url.port || url.username || url.password)
    throw new Error(TARGET_ERROR);
  if (url.pathname.includes("//")) throw new Error(TARGET_ERROR);
  const rawSegments = url.pathname.split("/").slice(1);
  if (rawSegments.at(-1) === "") rawSegments.pop();
  if (rawSegments.some((part) => part.length === 0)) throw new Error(TARGET_ERROR);
  const segments = rawSegments.map(decodeSegment);
  if (segments.length < 2) throw new Error(TARGET_ERROR);
  let source: ModSource;
  try { source = githubModSource(`https://github.com/${segments[0]}/${segments[1]}`); }
  catch { throw new Error(TARGET_ERROR); }
  const rest = segments.slice(2);
  if (!rest.length || (rest[0] === "releases" &&
      (rest.length === 1 || (rest.length === 2 && rest[1] === "latest"))))
    return { kind: "repo", source };
  if (rest[0] === "releases" && rest[1] === "tag" && rest.length === 3) {
    const tag = rest[2];
    if (!validTag(tag)) throw new Error(TARGET_ERROR);
    return { kind: "release", source, tag };
  }
  if ((rest[0] === "pull" || rest[0] === "pulls") && rest.length >= 2) {
    if (!/^[1-9]\d{0,9}$/.test(rest[1])) throw new Error(TARGET_ERROR);
    const number = Number(rest[1]);
    if (!Number.isSafeInteger(number) || number > 0x7fffffff) throw new Error(TARGET_ERROR);
    return { kind: "pull", source, number };
  }
  if (rest[0] === "actions" && rest[1] === "runs" && /^[1-9]\d*$/.test(rest[2])) {
    const run = Number(rest[2]);
    if (!Number.isSafeInteger(run)) throw new Error(TARGET_ERROR);
    return { kind: "run", source, run };
  }
  if (rest[0] === "commit" && rest.length >= 2) {
    if (!/^[0-9a-fA-F]{7,40}$/.test(rest[1])) throw new Error(TARGET_ERROR);
    return { kind: "ref", source, ref: rest[1].toLowerCase() };
  }
  if (rest[0] === "tree" && rest.length >= 2) {
    const ref = rest.slice(1).join("/");
    if (!REF.test(ref)) throw new Error(TARGET_ERROR);
    return { kind: "ref", source, ref };
  }
  throw new Error(TARGET_ERROR);
}

function validatePullInfo(value: unknown, source: ModSource, expectedNumber?: number): PullInfo {
  if (!record(value)) throw new Error("invalid pull request info");
  onlyKeys(value, ["number", "title", "author", "url", "state", "merged", "draft"], "pull request info");
  const number = positive(value.number, "pull request number");
  if (number > 0x7fffffff || expectedNumber !== undefined && number !== expectedNumber)
    throw new Error("invalid pull request number");
  if (typeof value.title !== "string" || value.title.length > 300) throw new Error("invalid pull request title");
  const author = string(value.author, "pull request author", 100);
  if (!/^[A-Za-z0-9-]{1,39}$/.test(author)) throw new Error("invalid pull request author");
  if (value.url !== `${source.url}/pull/${number}`) throw new Error("invalid pull request URL");
  if (value.state !== "open" && value.state !== "closed") throw new Error("invalid pull request state");
  if (typeof value.merged !== "boolean" || typeof value.draft !== "boolean")
    throw new Error("invalid pull request flags");
  return {
    number, title: value.title, author, url: value.url, state: value.state,
    merged: value.merged, draft: value.draft,
  };
}

export function validateBuildDescriptor(value: unknown, source: ModSource, commit?: string): BuildDescriptor {
  if (!sameModSource(modSource(source.url), source)) throw new Error("invalid build source");
  if (!record(value)) throw new Error("invalid build descriptor");
  onlyKeys(value, ["schema", "repository", "commit", "kind", "run", "artifact", "sha256", "size", "cachedAt",
    "mod", "platform"], "build descriptor");
  if (value.schema !== 1 || value.repository !== source.url) throw new Error("invalid build descriptor");
  const sha = value.commit;
  if (typeof sha !== "string" || !HEX40.test(sha) || commit !== undefined && sha !== commit)
    throw new Error("invalid build commit");
  if (value.kind !== "mod" && value.kind !== "platform") throw new Error("invalid build kind");
  if (!record(value.run)) throw new Error("invalid build run");
  onlyKeys(value.run, ["id", "event", "url", "createdAt"], "build run");
  const runId = positive(value.run.id, "build run id");
  if (!["pull_request", "push", "workflow_dispatch"].includes(String(value.run.event)))
    throw new Error("invalid build run event");
  if (value.run.url !== `${source.url}/actions/runs/${runId}`) throw new Error("invalid build run URL");
  string(value.run.createdAt, "build run time", 64);
  if (!record(value.artifact)) throw new Error("invalid build artifact");
  onlyKeys(value.artifact, ["id", "name", "expiresAt"], "build artifact");
  positive(value.artifact.id, "build artifact id");
  string(value.artifact.name, "build artifact name", 100);
  string(value.artifact.expiresAt, "build artifact expiry", 64);
  if (typeof value.sha256 !== "string" || !HEX64.test(value.sha256)) throw new Error("invalid build archive digest");
  if (typeof value.size !== "number" || !Number.isSafeInteger(value.size) || value.size < 0 ||
      value.size > device.limits.archive_bytes) throw new Error("invalid build archive size");
  string(value.cachedAt, "build cached time", 64);
  const run = {
    id: runId, event: value.run.event as BuildEvent,
    url: value.run.url as string, createdAt: value.run.createdAt as string,
  };
  const artifact = {
    id: value.artifact.id as number, name: value.artifact.name as string,
    expiresAt: value.artifact.expiresAt as string,
  };
  const digest = value.sha256 as string;
  const size = value.size as number;
  const cachedAt = value.cachedAt as string;
  if (value.kind === "mod") {
    if (!record(value.mod) || value.platform !== undefined) throw new Error("invalid mod build descriptor");
    onlyKeys(value.mod, ["manifest", "sdk", "panel"], "mod build");
    const manifest = validateManifest(value.mod.manifest, "build mod manifest");
    if (manifest.schema !== 3 || isCore(manifest.id)) throw new Error("invalid mod build manifest");
    if (typeof value.mod.sdk !== "string" || valid(value.mod.sdk) !== value.mod.sdk)
      throw new Error("invalid mod build SDK");
    if (typeof value.mod.panel !== "boolean") throw new Error("invalid mod build panel flag");
    return {
      schema: 1, repository: source.url, commit: sha, kind: "mod",
      run, artifact, sha256: digest, size, cachedAt,
      mod: { manifest, sdk: value.mod.sdk, panel: value.mod.panel },
    };
  }
  if (!record(value.platform) || value.mod !== undefined) throw new Error("invalid platform build descriptor");
  onlyKeys(value.platform, ["version", "sdk", "git", "built", "mods"], "platform build");
  if (typeof value.platform.version !== "string" || valid(value.platform.version) !== value.platform.version ||
      typeof value.platform.sdk !== "string" || valid(value.platform.sdk) !== value.platform.sdk)
    throw new Error("invalid platform build version or SDK");
  if (value.platform.git !== undefined) string(value.platform.git, "platform build git", 100);
  if (value.platform.built !== undefined) string(value.platform.built, "platform build time", 64);
  if (!Array.isArray(value.platform.mods) || value.platform.mods.length > 128)
    throw new Error("invalid platform build mods");
  const mods: NonNullable<BuildDescriptor["platform"]>["mods"] = [];
  const ids = new Set<string>();
  for (const item of value.platform.mods) {
    if (!record(item)) throw new Error("invalid platform build mod");
    onlyKeys(item, ["id", "name", "version", "summary", "maturity"], "platform build mod");
    const id = item.id;
    if (typeof id !== "string" || !MOD_ID.test(id) || isCore(id) || ids.has(id))
      throw new Error("invalid platform build mod id");
    ids.add(id);
    const name = string(item.name, "platform build mod name", 300);
    if (typeof item.version !== "string" || valid(item.version) !== item.version)
      throw new Error("invalid platform build mod version");
    const summary = string(item.summary, "platform build mod summary", 2000);
    if (!["stable", "alpha", "beta", "eol"].includes(String(item.maturity)))
      throw new Error("invalid platform build mod maturity");
    mods.push({ id, name, version: item.version, summary, maturity: item.maturity as ModMaturity });
  }
  const platform = value.platform;
  return {
    schema: 1, repository: source.url, commit: sha, kind: "platform",
    run, artifact, sha256: digest, size, cachedAt,
    platform: {
      version: platform.version as string, sdk: platform.sdk as string,
      ...(typeof platform.git === "string" ? { git: platform.git } : {}),
      ...(typeof platform.built === "string" ? { built: platform.built } : {}),
      mods,
    },
  };
}

export async function proxyFeatures(proxy: string): Promise<ProxyFeatures> {
  const response = await request(`${modProxyUrl(proxy)}/health`, "GET");
  let value: unknown;
  try { value = JSON.parse(new TextDecoder().decode(await boundedBody(response, 64 * 1024))); }
  catch { return { builds: false, discover: false }; }
  if (!record(value) || !record(value.features) || typeof value.features.builds !== "boolean" ||
      typeof value.features.discover !== "boolean") return { builds: false, discover: false };
  return { builds: value.features.builds, discover: value.features.discover };
}

/** Resolve the CI build of a pull request or git ref through the proxy (cached by the proxy). */
export async function resolveBuild(proxy: string, source: ModSource, target: { pull: number } | { ref: string }):
  Promise<{ build: BuildDescriptor; pull?: PullInfo }> {
  if (!sameModSource(modSource(source.url), source)) throw new Error("invalid build source");
  let body: { pull: number } | { ref: string };
  if ("pull" in target) {
    if (!Number.isSafeInteger(target.pull) || target.pull <= 0 || target.pull > 0x7fffffff)
      throw new Error("invalid pull request number");
    body = { pull: target.pull };
  } else {
    const ref = target.ref;
    if (ref !== "HEAD" && !REF.test(ref) && !/^[0-9a-fA-F]{7,39}$/.test(ref))
      throw new Error("invalid git reference");
    body = { ref };
  }
  const response = await request(`${modProxyUrl(proxy)}${repoPath(source)}/-/builds`, "POST", body);
  let value: unknown;
  try { value = JSON.parse(new TextDecoder().decode(await boundedBody(response, 16 * 1024 * 1024))); }
  catch { throw new Error("invalid build response"); }
  if (!record(value) || !("build" in value)) throw new Error("invalid build response");
  onlyKeys(value, ["build", "pull"], "build response");
  const expectedCommit = "ref" in target && /^[0-9a-fA-F]{40}$/.test(target.ref) ? target.ref.toLowerCase() : undefined;
  const build = validateBuildDescriptor(value.build, source, expectedCommit);
  const pull = value.pull !== undefined
    ? validatePullInfo(value.pull, source, "pull" in target ? target.pull : undefined) : undefined;
  return { build, ...(pull ? { pull } : {}) };
}

export function buildArchiveUrl(proxy: string, build: BuildDescriptor): string {
  const source = modSource(build.repository);
  return `${modProxyUrl(proxy)}${repoPath(source)}/-/builds/${build.commit}/archive`;
}

/** Download and verify a build archive; on a cache miss (404) ask the proxy to resolve it once. */
export async function downloadBuildArchive(proxy: string, input: BuildDescriptor): Promise<Uint8Array> {
  const source = modSource(input.repository);
  if (!sameModSource(modSource(source.url), source)) throw new Error("invalid build source");
  let build = input;
  const get = async () => {
    try { return await request(buildArchiveUrl(proxy, build), "GET"); }
    catch (error) {
      if (!(error instanceof ModProxyHttpError) || error.status !== 404) throw error;
      const fresh = await resolveBuild(proxy, source, { ref: build.commit });
      if (fresh.build.sha256 !== build.sha256) throw new Error("build artifact changed; add the URL again");
      build = fresh.build;
      return request(buildArchiveUrl(proxy, build), "GET");
    }
  };
  const response = await get();
  const kind = response.headers.get("x-build-kind");
  const commit = response.headers.get("x-build-commit");
  const digest = response.headers.get("x-build-sha256");
  if (kind !== build.kind || commit !== build.commit || digest !== build.sha256)
    throw new Error("build archive does not match its descriptor");
  const body = await boundedBody(response, device.limits.archive_bytes);
  if (body.length !== build.size || await sha256Hex(body) !== build.sha256)
    throw new Error("build archive digest mismatch");
  return body;
}

export async function discoverBuilds(proxy: string): Promise<Discovery> {
  const response = await request(`${modProxyUrl(proxy)}/discover`, "GET");
  let value: unknown;
  try { value = JSON.parse(new TextDecoder().decode(await boundedBody(response, 4 * 1024 * 1024))); }
  catch { throw new Error("invalid discovery response"); }
  if (!record(value)) throw new Error("invalid discovery response");
  onlyKeys(value, ["generatedAt", "stale", "pulls", "repositories"], "discovery response");
  const generatedAt = string(value.generatedAt, "discovery time", 64);
  if (typeof value.stale !== "boolean" || !Array.isArray(value.pulls) || !Array.isArray(value.repositories))
    throw new Error("invalid discovery response");
  const pulls = value.pulls.map((item) => {
    if (!record(item)) throw new Error("invalid discovered pull request");
    onlyKeys(item, ["repository", "number", "title", "author", "url", "draft", "updatedAt", "kind"], "discovered pull request");
    const repository = string(item.repository, "discovered repository", 200);
    const parsed = githubModSource(`https://github.com/${repository}`);
    if (`${parsed.owner}/${parsed.repo}` !== repository) throw new Error("invalid discovered repository");
    const number = positive(item.number, "discovered pull request number");
    if (number > 0x7fffffff) throw new Error("invalid discovered pull request number");
    if (typeof item.title !== "string" || item.title.length > 300) throw new Error("invalid discovered pull request title");
    const author = string(item.author, "discovered pull request author", 100);
    if (!/^[A-Za-z0-9-]{1,39}$/.test(author)) throw new Error("invalid discovered pull request author");
    if (item.url !== `https://github.com/${repository}/pull/${number}`) throw new Error("invalid discovered pull request URL");
    if (typeof item.draft !== "boolean" || (item.kind !== "mod" && item.kind !== "platform"))
      throw new Error("invalid discovered pull request flags");
    string(item.updatedAt, "discovered pull request time", 64);
    return {
      repository, number, title: item.title, author, url: item.url, draft: item.draft,
      updatedAt: item.updatedAt as string, kind: item.kind as BuildKind,
    };
  });
  const repositories = value.repositories.map((item) => {
    if (!record(item)) throw new Error("invalid discovered repository");
    onlyKeys(item, ["repository", "description", "stars", "updatedAt"], "discovered repository");
    const repository = string(item.repository, "discovered repository", 200);
    const parsed = githubModSource(`https://github.com/${repository}`);
    if (`${parsed.owner}/${parsed.repo}` !== repository) throw new Error("invalid discovered repository");
    if (typeof item.description !== "string" || item.description.length > 300)
      throw new Error("invalid discovered repository description");
    if (typeof item.stars !== "number" || !Number.isSafeInteger(item.stars) || item.stars < 0)
      throw new Error("invalid discovered repository stars");
    string(item.updatedAt, "discovered repository time", 64);
    return { repository, description: item.description, stars: item.stars, updatedAt: item.updatedAt as string };
  });
  return { generatedAt, stale: value.stale, pulls, repositories };
}

export function buildLabel(build: BuildDescriptor, pull?: PullInfo, ref?: string): string {
  const source = modSource(build.repository);
  const name = `${source.owner}/${source.repo}`;
  if (pull) return `PR #${pull.number} · ${name} @ ${build.commit.slice(0, 7)}`;
  return `${name} @ ${build.commit.slice(0, 7)}${ref ? ` (${ref})` : ""}`;
}
