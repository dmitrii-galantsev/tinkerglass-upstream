// Resolution, validation and archive serving for GitHub Actions build artifacts (pull requests,
// commits and branches) of mod and platform repositories. The proxy unwraps the artifact zip,
// validates the inner archive with the same readers as installs, caches the bytes and pins the
// first successful run for a commit.
import { Readable } from "node:stream";
import { isCore, modMaturity } from "../../core/src/mod/manifest.ts";
import { MOD_RELEASE_ASSET, readModRelease, readZipBounded } from "../../core/src/mod/release.ts";
import { readBundle } from "../../core/src/bundle.ts";
import { checkPlatformBundle, localBuildRelease, localPlatformBundle } from "../../core/src/mod/plan.ts";
import { device } from "../../core/src/contract.ts";
import {
  ModRepositoryError, requireGitHubModTopic, type ModSource,
} from "../../core/src/mod/source.ts";
import type { BuildDescriptor, BuildEvent, BuildKind, PullInfo } from "../../core/src/mod/builds.ts";
import proxyContract from "../../../contract/mod-proxy.json" with { type: "json" };
import type { ProxyConfig } from "./config.ts";
import type { Forge } from "./forge.ts";
import { ProxyError } from "./http.ts";
import { sha256, type BuildRow, type Store } from "./store.ts";
import { valid } from "semver";

export interface BuildRepo { key: string; path: string; source: ModSource; }

export interface BuildContext {
  store: Store;
  forge: Forge;
  config: ProxyConfig;
  now: () => number;
  log: (line: string) => void;
  hasToken: boolean;
  flight<T>(key: string, run: () => Promise<T>): Promise<T>;
}

export function buildsEnabled(ctx: Pick<BuildContext, "hasToken" | "config">): boolean {
  return ctx.hasToken && ctx.config.buildCacheBytes > 0;
}

const HEX40 = /^[0-9a-f]{40}$/;
const MAX_REQUEST_BYTES = 4096;
const REF = /^(?!\/)(?!.*\/\/)(?!.*\.\.)[A-Za-z0-9._/-]{1,200}(?<!\/)$/;
const PLATFORM_ARTIFACTS: readonly string[] = proxyContract.build_artifacts.platform;
const MOD_ARTIFACT: string = proxyContract.build_artifacts.mod;
const RUNNING = new Set(["queued", "in_progress", "waiting", "requested", "pending"]);
const EVENTS = new Set<BuildEvent>(["pull_request", "push", "workflow_dispatch"]);

const record = (value: unknown): value is Record<string, unknown> =>
  !!value && typeof value === "object" && !Array.isArray(value);
const iso = (ctx: BuildContext) => new Date(ctx.now()).toISOString();
const json = (status: number, body: unknown) =>
  new Response(JSON.stringify(body), { status, headers: { "content-type": "application/json", "cache-control": "no-store" } });

async function readBody(request: Request): Promise<{ pull: number } | { ref: string }> {
  const contentType = request.headers.get("content-type");
  if (contentType && !contentType.toLowerCase().startsWith("application/json"))
    throw new ProxyError(400, "build request must be JSON");
  if (!request.body) throw new ProxyError(400, "build request has no body");
  const reader = request.body.getReader();
  const chunks: Uint8Array[] = [];
  let size = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    size += value.length;
    if (size > MAX_REQUEST_BYTES) {
      await reader.cancel().catch(() => {});
      throw new ProxyError(413, "build request body exceeds size limit");
    }
    chunks.push(value);
  }
  const bytes = new Uint8Array(size);
  let offset = 0;
  for (const chunk of chunks) { bytes.set(chunk, offset); offset += chunk.length; }
  let value: unknown;
  try { value = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(bytes)); }
  catch { throw new ProxyError(400, "build request body is not JSON"); }
  if (!record(value)) throw new ProxyError(400, "build request must be an object");
  const keys = Object.keys(value);
  if (keys.length !== 1 || !["pull", "ref"].some((key) => key === keys[0]))
    throw new ProxyError(400, "build request needs exactly one of pull or ref");
  if (keys[0] === "pull") {
    const pull = value.pull;
    if (typeof pull !== "number" || !Number.isSafeInteger(pull) || pull < 1 || pull > 0x7fffffff)
      throw new ProxyError(400, "invalid pull request number");
    return { pull };
  }
  const ref = value.ref;
  if (typeof ref !== "string" || ref.length > 200 || (ref !== "HEAD" && !REF.test(ref)))
    throw new ProxyError(400, "invalid git reference");
  return { ref };
}

async function repoMeta(ctx: BuildContext, value: unknown, repo: BuildRepo): Promise<{
  id: number; kind: BuildKind;
}> {
  if (!record(value) || typeof value.full_name !== "string" || typeof value.id !== "number" ||
      !Number.isSafeInteger(value.id) || value.id <= 0 || typeof value.private !== "boolean" ||
      typeof value.fork !== "boolean" || !Array.isArray(value.topics) || !value.topics.every((t) => typeof t === "string"))
    throw new ProxyError(502, "invalid repository response");
  if (value.full_name.toLowerCase() !== repo.path)
    throw new ProxyError(422, "repository moved; select the new source explicitly");
  if (value.private) throw new ProxyError(422, "private repositories are not served");
  const platformRepo = String(proxyContract.platform_repository).toLowerCase();
  const parent = record(value.source) && typeof value.source.full_name === "string"
    ? value.source.full_name.toLowerCase() : undefined;
  if (value.full_name.toLowerCase() === platformRepo || parent === platformRepo)
    return { id: value.id, kind: "platform" };
  try {
    requireGitHubModTopic(value, repo.source.url);
    return { id: value.id, kind: "mod" };
  } catch (error) {
    if (!(error instanceof ModRepositoryError)) throw error;
    // Forks do not inherit their upstream's topic; accept one whose upstream has it.
    if (value.fork && parent && /^[a-z0-9_.-]+\/[a-z0-9._-]+$/.test(parent)) {
      try {
        const upstream = await ctx.forge.api(`/repos/${parent}`, "upstream repository not found");
        if (record(upstream) && upstream.private !== true) {
          requireGitHubModTopic(upstream, `https://github.com/${parent}`);
          return { id: value.id, kind: "mod" };
        }
      } catch (upstreamError) {
        if (!(upstreamError instanceof ModRepositoryError) &&
            !(upstreamError instanceof ProxyError && upstreamError.status === 404)) throw upstreamError;
      }
    }
    throw new ProxyError(422, error.message);
  }
}

async function resolvePull(ctx: BuildContext, repo: BuildRepo, number: number):
  Promise<{ sha: string; pull: PullInfo }> {
  const value = await ctx.forge.api(`/repos/${repo.path}/pulls/${number}`, "pull request not found");
  if (!record(value) || !record(value.base) || !record(value.base.repo) || !record(value.head) ||
      !record(value.user) || typeof value.base.repo.full_name !== "string" ||
      typeof value.head.sha !== "string" || !HEX40.test(value.head.sha) ||
      typeof value.title !== "string" || typeof value.user.login !== "string" ||
      typeof value.html_url !== "string" || (value.state !== "open" && value.state !== "closed") ||
      typeof value.merged !== "boolean" || typeof value.draft !== "boolean")
    throw new ProxyError(502, "invalid pull request response");
  if (value.number !== number) throw new ProxyError(502, "pull request number changed");
  if (value.base.repo.full_name.toLowerCase() !== repo.path)
    throw new ProxyError(422, `pull request belongs to ${value.base.repo.full_name}`);
  const pullUrl = `${repo.source.url}/pull/${number}`;
  if (value.html_url.toLowerCase() !== pullUrl)
    throw new ProxyError(502, "invalid pull request URL");
  if (!/^[A-Za-z0-9-]{1,39}$/.test(value.user.login))
    throw new ProxyError(502, "invalid pull request author");
  const title = value.title.length > 300 ? value.title.slice(0, 300) : value.title;
  const pull: PullInfo = {
    number, title, author: value.user.login, url: pullUrl,
    state: value.state, merged: value.merged, draft: value.draft,
  };
  return { sha: value.head.sha, pull };
}

async function resolveCommit(ctx: BuildContext, repo: BuildRepo, ref: string): Promise<string> {
  const encoded = ref === "HEAD" ? "HEAD" : ref.split("/").map(encodeURIComponent).join("/");
  const value = await ctx.forge.api(`/repos/${repo.path}/commits/${encoded}`, "ref not found", {
    404: { status: 404, message: "ref not found" },
    409: { status: 422, message: "repository has no commits" },
    422: { status: 404, message: "ref not found" },
  });
  if (!record(value) || typeof value.sha !== "string" || !HEX40.test(value.sha) ||
      typeof value.url !== "string")
    throw new ProxyError(502, "invalid commit response");
  let url: URL;
  try { url = new URL(value.url); } catch { throw new ProxyError(502, "invalid commit URL"); }
  if (url.origin !== "https://api.github.com" ||
      !url.pathname.toLowerCase().startsWith(`/repos/${repo.path}/commits/`) || url.search || url.hash)
    throw new ProxyError(502, "commit URL is not for this repository");
  return value.sha;
}

interface RunInfo {
  id: number; event: BuildEvent; html_url: string; created_at: string;
  status: string; conclusion: string | null;
}

async function workflowRuns(ctx: BuildContext, repo: BuildRepo, repoId: number, sha: string): Promise<RunInfo[]> {
  const value = await ctx.forge.api(`/repos/${repo.path}/actions/runs?head_sha=${sha}&per_page=30`);
  if (!record(value) || !Array.isArray(value.workflow_runs))
    throw new ProxyError(502, "invalid workflow runs response");
  const runs: RunInfo[] = [];
  for (const item of value.workflow_runs) {
    if (!record(item) || typeof item.id !== "number" || !Number.isSafeInteger(item.id) || item.id <= 0 ||
        typeof item.head_sha !== "string" || typeof item.event !== "string" ||
        typeof item.status !== "string" || !(item.conclusion === null || typeof item.conclusion === "string") ||
        typeof item.created_at !== "string" || typeof item.html_url !== "string" ||
        !record(item.repository) || typeof item.repository.id !== "number")
      throw new ProxyError(502, "invalid workflow run response");
    if (item.head_sha !== sha || item.repository.id !== repoId || !EVENTS.has(item.event as BuildEvent))
      continue;
    const runUrl = `${repo.source.url}/actions/runs/${item.id}`;
    if (item.html_url.toLowerCase() !== runUrl)
      throw new ProxyError(502, "invalid workflow run URL");
    runs.push({
      id: item.id, event: item.event as BuildEvent, html_url: runUrl, created_at: item.created_at,
      status: item.status, conclusion: item.conclusion,
    });
  }
  runs.sort((a, b) => b.created_at.localeCompare(a.created_at) || b.id - a.id);
  return runs;
}

interface ArtifactInfo {
  id: number; name: string; expired: boolean; size: number; expiresAt: string; digest?: string;
}

function artifactFromApi(value: unknown, runId: number, sha: string, repoId: number): ArtifactInfo {
  if (!record(value) || typeof value.id !== "number" || !Number.isSafeInteger(value.id) || value.id <= 0 ||
      typeof value.name !== "string" || typeof value.expired !== "boolean" ||
      typeof value.size_in_bytes !== "number" || !Number.isSafeInteger(value.size_in_bytes) || value.size_in_bytes < 0 ||
      typeof value.expires_at !== "string" ||
      !record(value.workflow_run) || value.workflow_run.id !== runId || value.workflow_run.head_sha !== sha ||
      value.workflow_run.repository_id !== repoId)
    throw new ProxyError(502, "invalid workflow artifact response");
  if (value.digest !== undefined && value.digest !== null &&
      (typeof value.digest !== "string" || !/^sha256:[0-9a-f]{64}$/.test(value.digest)))
    throw new ProxyError(502, "invalid workflow artifact digest");
  return {
    id: value.id, name: value.name, expired: value.expired, size: value.size_in_bytes,
    expiresAt: value.expires_at, ...(typeof value.digest === "string" ? { digest: value.digest } : {}),
  };
}

function artifactInfo(value: unknown): ArtifactInfo {
  if (!record(value) || typeof value.id !== "number" || !Number.isSafeInteger(value.id) || value.id <= 0 ||
      typeof value.expired !== "boolean" ||
      value.digest !== undefined && value.digest !== null &&
        (typeof value.digest !== "string" || !/^sha256:[0-9a-f]{64}$/.test(value.digest)))
    throw new ProxyError(502, "invalid build artifact response");
  return {
    id: value.id, name: typeof value.name === "string" ? value.name : "",
    expired: value.expired, size: typeof value.size_in_bytes === "number" ? value.size_in_bytes : 0,
    expiresAt: typeof value.expires_at === "string" ? value.expires_at : "",
    ...(typeof value.digest === "string" ? { digest: value.digest } : {}),
  };
}

async function findBuildArtifact(ctx: BuildContext, repo: BuildRepo, repoId: number, sha: string, kind: BuildKind):
  Promise<{ run: RunInfo; artifact: ArtifactInfo }> {
  const runs = await workflowRuns(ctx, repo, repoId, sha);
  const wanted = kind === "mod" ? [MOD_ARTIFACT] : PLATFORM_ARTIFACTS;
  const limit = ctx.config.maxArchiveBytes + proxyContract.limits.build_artifact_overhead_bytes;
  let successes = 0;
  let running: RunInfo | undefined;
  let approval = false;
  let expired = false;
  for (const run of runs) {
    if (RUNNING.has(run.status)) { running ??= run; continue; }
    if (run.conclusion === "action_required") { approval = true; continue; }
    if (run.status !== "completed" || run.conclusion !== "success") continue;
    if (++successes > 5) break;
    const listing = await ctx.forge.api(`/repos/${repo.path}/actions/runs/${run.id}/artifacts?per_page=100`,
      "workflow run not found");
    if (!record(listing) || !Array.isArray(listing.artifacts))
      throw new ProxyError(502, "invalid workflow artifacts response");
    const artifacts = listing.artifacts.map((item) => artifactFromApi(item, run.id, sha, repoId));
    for (const name of wanted) {
      const found = artifacts.find((artifact) => artifact.name === name);
      if (!found) continue;
      if (found.size > limit) throw new ProxyError(413, "artifact exceeds size limit");
      if (found.expired) { expired = true; continue; }
      return { run, artifact: found };
    }
  }
  if (running) throw new ProxyError(409, `CI is still running for ${sha.slice(0, 7)}: ${running.html_url}`);
  if (approval) throw new ProxyError(409, `CI for ${sha.slice(0, 7)} waits for a maintainer's approval`);
  if (expired) throw new ProxyError(410, "build artifact expired (artifacts last 14 days); push a commit or run CI again");
  throw new ProxyError(422, `no build artifact for ${sha.slice(0, 7)}: CI must finish successfully and upload ` +
    `${wanted.map((name) => `'${name}'`).join(" or ")} (mod repositories must pin mod-build.yaml at a platform commit that uploads it)`);
}

async function downloadAndUnwrap(ctx: BuildContext, repo: BuildRepo, artifact: ArtifactInfo, kind: BuildKind):
  Promise<Uint8Array> {
  const maxInner = ctx.config.maxArchiveBytes;
  const maxOuter = maxInner + proxyContract.limits.build_artifact_overhead_bytes;
  const outer = await ctx.forge.artifactDownload(repo.path, artifact.id, maxOuter, 413);
  if (artifact.digest && sha256(outer) !== artifact.digest.slice(7))
    throw new ProxyError(502, "artifact digest differs from GitHub's");
  let raw: ReturnType<typeof readZipBounded>["raw"];
  let names: Set<string>;
  try { ({ raw, names } = readZipBounded(outer, maxInner)); }
  catch (error) {
    if (error instanceof Error && /exceeds/.test(error.message))
      throw new ProxyError(413, "artifact exceeds size limit");
    throw new ProxyError(422, "unexpected artifact layout");
  }
  if (names.size !== 1) throw new ProxyError(422, "unexpected artifact layout");
  const [name] = [...names];
  const expectedName = kind === "mod"
    ? name === MOD_RELEASE_ASSET
    : /^tinkerglass-[0-9A-Za-z.+-]{1,80}\.zip$/.test(name);
  if (!expectedName) throw new ProxyError(422, "unexpected artifact layout");
  const inner = raw[name];
  if (inner.length > maxInner) throw new ProxyError(413, "artifact exceeds size limit");
  return inner;
}

async function validateInner(kind: BuildKind, inner: Uint8Array):
  Promise<Pick<BuildDescriptor, "mod" | "platform">> {
  if (kind === "mod") {
    let release;
    try { release = await readModRelease(inner); }
    catch (error) { throw new ProxyError(422, `not a valid build: ${error instanceof Error ? error.message : String(error)}`); }
    const manifest = release.meta.manifest;
    if (manifest.schema !== 3) throw new ProxyError(422, "not a valid build: schema 3 manifest required");
    if (isCore(manifest.id)) throw new ProxyError(422, "not a valid build: core module id");
    return { mod: { manifest, sdk: release.meta.sdk, panel: !!release.meta.panel } };
  }
  let bundle;
  try { bundle = await readBundle(inner, "preview", { maxBytes: device.limits.archive_bytes }); }
  catch (error) { throw new ProxyError(422, `not a valid build: ${error instanceof Error ? error.message : String(error)}`); }
  if (valid(bundle.meta.version) !== bundle.meta.version)
    throw new ProxyError(422, "not a valid build: bundle version is not SemVer");
  const platform = localPlatformBundle(bundle);
  try { checkPlatformBundle(platform); }
  catch (error) { throw new ProxyError(422, `not a valid build: ${error instanceof Error ? error.message : String(error)}`); }
  const mods: NonNullable<BuildDescriptor["platform"]>["mods"] = [];
  for (const mod of bundle.meta.mods) {
    if (isCore(mod.manifest.id)) continue;
    try { await localBuildRelease(bundle, mod); }
    catch (error) { throw new ProxyError(422, `not a valid build: ${error instanceof Error ? error.message : String(error)}`); }
    const manifest = mod.manifest;
    mods.push({
      id: manifest.id, name: manifest.name, version: manifest.version,
      summary: manifest.summary, maturity: modMaturity(manifest),
    });
  }
  return {
    platform: {
      version: bundle.meta.version, sdk: bundle.meta.sdk,
      ...(bundle.meta.git !== undefined ? { git: bundle.meta.git } : {}),
      ...(bundle.meta.built !== undefined ? { built: bundle.meta.built } : {}),
      mods,
    },
  };
}

async function resolveForCommit(ctx: BuildContext, repo: BuildRepo, repoId: number, sha: string, kind: BuildKind):
  Promise<BuildDescriptor> {
  const found = await findBuildArtifact(ctx, repo, repoId, sha, kind);
  const inner = await downloadAndUnwrap(ctx, repo, found.artifact, kind);
  const part = await validateInner(kind, inner);
  const digest = sha256(inner);
  const cachedAt = iso(ctx);
  const descriptor: BuildDescriptor = {
    schema: 1, repository: repo.source.url, commit: sha, kind,
    run: { id: found.run.id, event: found.run.event, url: found.run.html_url, createdAt: found.run.created_at },
    artifact: { id: found.artifact.id, name: found.artifact.name, expiresAt: found.artifact.expiresAt },
    sha256: digest, size: inner.length, cachedAt, ...part,
  };
  const row: BuildRow = {
    repo: repo.key, commit_sha: sha, kind, run_id: found.run.id,
    artifact_id: found.artifact.id, artifact_name: found.artifact.name,
    sha256: digest, size: inner.length, descriptor: JSON.stringify(descriptor),
    created_at: cachedAt, used_at: cachedAt,
  };
  const staged = { digest, path: ctx.store.stageBlob(digest, inner) };
  const added = ctx.store.addBuild(row, staged);
  if (!added) {
    const existing = ctx.store.build(repo.key, sha);
    if (existing) {
      ctx.store.touchBuild(repo.key, sha, cachedAt);
      return JSON.parse(existing.descriptor) as BuildDescriptor;
    }
  } else {
    ctx.store.evictBuilds(ctx.config.buildCacheBytes, { repo: repo.key, commit_sha: sha });
  }
  return descriptor;
}

export async function resolveBuild(ctx: BuildContext, repo: BuildRepo, request: Request,
  beforeUpstream: () => void): Promise<Response> {
  if (!buildsEnabled(ctx)) throw new ProxyError(503, "builds are disabled on this marketplace");
  const body = await readBody(request);
  if ("ref" in body && /^[0-9a-fA-F]{40}$/.test(body.ref)) {
    const sha = body.ref.toLowerCase();
    const row = ctx.store.build(repo.key, sha);
    if (row) {
      ctx.store.touchBuild(repo.key, sha, iso(ctx));
      return json(200, { build: JSON.parse(row.descriptor) });
    }
  }
  beforeUpstream();
  const meta = await repoMeta(ctx, await ctx.forge.api(`/repos/${repo.path}`, "repository not found"), repo);
  let sha: string;
  let pull: PullInfo | undefined;
  if ("pull" in body) ({ sha, pull } = await resolvePull(ctx, repo, body.pull));
  else sha = await resolveCommit(ctx, repo, body.ref);
  const cached = ctx.store.build(repo.key, sha);
  if (cached) {
    ctx.store.touchBuild(repo.key, sha, iso(ctx));
    return json(200, { build: JSON.parse(cached.descriptor), ...(pull ? { pull } : {}) });
  }
  const build = await ctx.flight(`build:${repo.key}:${sha}`, async () => {
    const row = ctx.store.build(repo.key, sha);
    if (row) return JSON.parse(row.descriptor) as BuildDescriptor;
    return resolveForCommit(ctx, repo, meta.id, sha, meta.kind);
  });
  return json(200, { build, ...(pull ? { pull } : {}) });
}

export async function buildArchive(ctx: BuildContext, repo: BuildRepo, sha: string, request: Request,
  beforeUpstream: () => void): Promise<Response> {
  if (!buildsEnabled(ctx)) throw new ProxyError(503, "builds are disabled on this marketplace");
  if (!HEX40.test(sha)) throw new ProxyError(400, "invalid build commit");
  let row = ctx.store.build(repo.key, sha);
  if (!row) throw new ProxyError(404, "build not cached; resolve it again");
  let file = await ctx.store.openBlob(row.sha256);
  if (!file) {
    beforeUpstream();
    await ctx.flight(`bb:${repo.key}:${sha}`, async () => {
      const current = ctx.store.build(repo.key, sha);
      if (!current) return;
      if (await ctx.store.openBlob(current.sha256)) return;
      let info: ArtifactInfo;
      try {
        info = artifactInfo(await ctx.forge.api(
          `/repos/${repo.path}/actions/artifacts/${current.artifact_id}`, "build artifact not found"));
      } catch (error) {
        if (error instanceof ProxyError && error.status === 404) {
          ctx.store.deleteBuild(repo.key, sha);
          return;
        }
        throw error;
      }
      if (info.expired) {
        ctx.store.deleteBuild(repo.key, sha);
        return;
      }
      let inner: Uint8Array;
      try {
        inner = await downloadAndUnwrap(ctx, repo, {
          ...info, id: current.artifact_id, name: current.artifact_name,
        }, current.kind);
      } catch (error) {
        if (error instanceof ProxyError && (error.status === 404 || error.status === 410)) {
          ctx.store.deleteBuild(repo.key, sha);
          return;
        }
        throw error;
      }
      if (sha256(inner) !== current.sha256 || inner.length !== current.size)
        throw new ProxyError(502, "build changed upstream");
      ctx.store.repairBlob(current.sha256, inner);
    });
    row = ctx.store.build(repo.key, sha);
    if (!row) throw new ProxyError(404, "build not cached; resolve it again");
    file = await ctx.store.openBlob(row.sha256);
    if (!file) throw new ProxyError(502, "build blob missing or corrupt");
  }
  let streaming = false;
  try {
    const etag = `"sha256-${row.sha256}"`;
    const headers: Record<string, string> = {
      "content-type": "application/zip", etag, "x-build-kind": row.kind,
      "x-build-commit": row.commit_sha, "x-build-sha256": row.sha256,
      "cache-control": "public, max-age=0, s-maxage=300, must-revalidate",
    };
    const match = request.headers.get("if-none-match");
    if (match && match.split(",").some((tag) => {
      const value = tag.trim().replace(/^W\//, "");
      return value === "*" || value === etag;
    })) return new Response(null, { status: 304, headers });
    headers["content-length"] = String(row.size);
    if (request.method === "HEAD") return new Response(null, { status: 200, headers });
    ctx.store.touchBuild(repo.key, sha, iso(ctx));
    const stream = file.createReadStream({ start: 0 });
    const body = Readable.toWeb(stream, {
      strategy: { highWaterMark: stream.readableHighWaterMark, size: (chunk: Uint8Array) => chunk.byteLength },
    }) as ReadableStream<Uint8Array<ArrayBuffer>>;
    streaming = true;
    return new Response(body, { status: 200, headers });
  } finally { if (!streaming) await file.close(); }
}
