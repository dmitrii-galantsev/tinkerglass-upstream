import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { DatabaseSync } from "node:sqlite";
import { test } from "node:test";
import { Zip, ZipDeflate, zipSync } from "fflate";
import { device } from "../../core/src/contract.ts";
import { sha256Hex, writeBundle, type BundleMeta } from "../../core/src/bundle.ts";
import { validateManifest } from "../../core/src/mod/manifest.ts";
import { writeModRelease, type ModReleaseMeta } from "../../core/src/mod/release.ts";
import { createProxy, type ProxyOptions } from "../src/proxy.ts";
import { Store } from "../src/store.ts";
import proxyOpenApi from "../../../contract/mod-proxy.openapi.json" with { type: "json" };

const BASE = "http://proxy.test";
const TOKEN = "test-token";
const REPO = "owner/tinkerglass-mod-alpha";
const PLATFORM = "tinkerglass-org/tinkerglass";
const SHA = "a".repeat(40);
const sha256 = (data: Uint8Array) => createHash("sha256").update(data).digest("hex");

/** A zip with data descriptors (general-purpose flag bit 3), like actions/upload-artifact writes. */
function descriptorZip(entries: Record<string, Uint8Array>, level: 0 | 6 = 6): Uint8Array {
  const chunks: Uint8Array[] = [];
  let failure: unknown;
  const zip = new Zip((error, chunk) => {
    if (error) { failure ??= error; return; }
    chunks.push(chunk);
  });
  for (const [name, data] of Object.entries(entries)) {
    const file = new ZipDeflate(name, { level });
    zip.add(file);
    file.push(data, true);
  }
  zip.end();
  if (failure) throw failure;
  const total = chunks.reduce((sum, chunk) => sum + chunk.length, 0);
  const out = new Uint8Array(total);
  let offset = 0;
  for (const chunk of chunks) { out.set(chunk, offset); offset += chunk.length; }
  return out;
}

async function modArchive(version = "1.0.0", id = "alpha") {
  const data = new TextEncoder().encode(`library-${version}`);
  const path = `mods/${id}/${id}.so`;
  const meta: ModReleaseMeta = {
    schema: 1, sdk: device.sdk,
    manifest: validateManifest({
      schema: 3, id, name: "Alpha", version, summary: "Test mod", sdk: "^1.0.0",
      platforms: { zv902: "1.0.1600" }, build: { preload: { src: ["main.c"] } },
    }),
    files: [{ path, size: data.length, sha256: await sha256Hex(data), mode: "0644", label: "lib" }],
  };
  return writeModRelease(meta, new Map([[path, data]]));
}

async function platformBundle(version = "0.5.0-pr-2-ca94d2f", full = false) {
  const data = new TextEncoder().encode("runtime");
  const hash = await sha256Hex(data);
  const entries = [
    { path: device.files.tgd, mode: "0755" as const, label: "exec" as const },
    { path: device.files.usbd, mode: "0755" as const, label: "exec" as const },
    { path: device.files.loader, mode: "0644" as const, label: "lib" as const },
    { path: device.files.boot_rc, mode: "0644" as const, label: "file" as const },
  ].map((file) => ({ ...file, size: data.length, sha256: hash }));
  const files = new Map(entries.map((entry) => [entry.path, data]));
  const meta: BundleMeta = {
    schema: 2, name: "tinkerglass", version, sdk: device.sdk, git: "1234567", built: "2026-01-01T00:00:00.000Z",
    runtime: { files: entries }, mods: [],
  };
  if (full) {
    const mod = new Uint8Array([9, 8, 7]);
    const modSha = await sha256Hex(mod);
    const manifest = validateManifest({
      schema: 3, id: "alpha", name: "Alpha", version: "1.0.0", summary: "Test mod", sdk: "^1.0.0",
      platforms: { zv902: "1.0.1600" }, build: { preload: { src: ["main.c"] } },
    });
    const modFiles = [{ path: "mods/alpha/alpha.so", mode: "0644" as const, label: "lib" as const, size: mod.length, sha256: modSha }];
    meta.mods.push({ manifest, files: modFiles });
    files.set("mods/alpha/alpha.so", mod);
  }
  return writeBundle(meta, files);
}

interface FakeRun {
  repo: string; sha: string; id: number; event: string; status: string; conclusion: string | null;
  artifacts: FakeArtifact[];
}
interface FakeArtifact {
  id: number; name: string; zip: Uint8Array; digest?: boolean; expired?: boolean; oversize?: boolean;
  workflowRun?: Record<string, unknown>;
}

function fakeGitHub() {
  const state = {
    repos: new Map<string, Record<string, unknown>>(),
    pulls: new Map<string, Record<string, unknown>>(),
    commits: new Map<string, string>(),
    runs: [] as FakeRun[],
    artifacts: new Map<number, { run: FakeRun; artifact: FakeArtifact }>(),
    calls: [] as { url: string; auth: string | null; method?: string }[],
    searchRepos: [] as unknown[],
    searchIssues: [] as unknown[],
    searchDown: false,
  };
  let next = 1000;
  const repo = (name: string, opts: Record<string, unknown> = {}) => {
    state.repos.set(name, {
      full_name: name, id: next++, private: false, fork: false, topics: ["tinkerglass-mod"], source: null, ...opts,
    });
  };
  const pull = (repoName: string, number: number, head: string, extra: Record<string, unknown> = {}) => {
    state.pulls.set(`${repoName}#${number}`, {
      number, title: "Test pull", user: { login: "author" },
      html_url: `https://github.com/${repoName}/pull/${number}`,
      state: "open", merged: false, draft: false,
      head: { sha: head }, base: { repo: { full_name: repoName } }, ...extra,
    });
  };
  const run = (repoName: string, sha: string, artifacts: FakeArtifact[], extra: Partial<FakeRun> = {}) => {
    const r: FakeRun = { repo: repoName, sha, id: next++, event: "pull_request", status: "completed", conclusion: "success", artifacts, ...extra };
    state.runs.push(r);
    for (const artifact of artifacts) state.artifacts.set(artifact.id, { run: r, artifact });
    return r;
  };
  const fetcher: typeof fetch = async (input, init) => {
    const url = String(input);
    const headers = new Headers(init?.headers);
    state.calls.push({ url, auth: headers.get("authorization"), method: init?.method });
    if (url.startsWith("https://productionresultssa13.blob.core.windows.net/")) {
      const id = Number(/\/(\d+)\.zip$/.exec(new URL(url).pathname)?.[1]);
      const found = state.artifacts.get(id);
      if (!found) return new Response("missing", { status: 404 });
      return new Response(found.artifact.zip);
    }
    const parsed = new URL(url);
    if (parsed.origin !== "https://api.github.com") return new Response("wrong host", { status: 500 });
    if (parsed.pathname === "/search/repositories") {
      if (state.searchDown) return new Response("down", { status: 503 });
      return Response.json({ items: state.searchRepos });
    }
    if (parsed.pathname === "/search/issues") {
      if (state.searchDown) return new Response("down", { status: 503 });
      return Response.json({ items: state.searchIssues });
    }
    let m = /^\/repos\/([^/]+\/[^/]+)$/.exec(parsed.pathname);
    if (m && state.repos.has(m[1])) {
      const value = state.repos.get(m[1]);
      if (!value) return new Response("{}", { status: 404 });
      return Response.json(value);
    }
    m = /^\/repos\/([^/]+\/[^/]+)\/pulls\/(\d+)$/.exec(parsed.pathname);
    if (m) {
      const value = state.pulls.get(`${m[1]}#${m[2]}`);
      return value ? Response.json(value) : new Response("{}", { status: 404 });
    }
    m = /^\/repos\/([^/]+\/[^/]+)\/commits\/(.+)$/.exec(parsed.pathname);
    if (m) {
      const ref = m[2].split("/").map(decodeURIComponent).join("/");
      const sha = state.commits.get(`${m[1]}:${ref}`) ?? (/^[0-9a-f]{40}$/.test(ref) ? ref : undefined);
      if (!sha) return ref === "badref" ? Response.json({ message: "No commit found for SHA" }, { status: 422 })
        : new Response("{}", { status: 404 });
      const canonical = state.repos.get(m[1])?.full_name;
      const name = typeof canonical === "string" ? canonical : m[1];
      return Response.json({ sha, url: `https://api.github.com/repos/${name}/commits/${sha}` });
    }
    m = /^\/repos\/([^/]+\/[^/]+)\/actions\/runs$/.exec(parsed.pathname);
    if (m) {
      const sha = parsed.searchParams.get("head_sha");
      const runs = state.runs.filter((r) => r.repo === m![1] && r.sha === sha).map((r) => ({
        id: r.id, head_sha: r.sha, event: r.event, status: r.status, conclusion: r.conclusion,
        created_at: "2026-01-01T00:00:00Z",
        html_url: `https://github.com/${typeof state.repos.get(r.repo)?.full_name === "string" ? state.repos.get(r.repo)?.full_name : r.repo}/actions/runs/${r.id}`,
        repository: { id: state.repos.get(r.repo)?.id },
      }));
      return Response.json({ workflow_runs: runs });
    }
    m = /^\/repos\/([^/]+\/[^/]+)\/actions\/runs\/(\d+)\/artifacts$/.exec(parsed.pathname);
    if (m) {
      const r = state.runs.find((item) => item.id === Number(m![2]) && item.repo === m![1]);
      if (!r) return new Response("{}", { status: 404 });
      const repoId = state.repos.get(r.repo)?.id;
      const artifacts = r.artifacts.map((artifact) => ({
        id: artifact.id, name: artifact.name, expired: !!artifact.expired, size_in_bytes: artifact.zip.length,
        expires_at: "2026-01-15T00:00:00Z",
        ...(artifact.digest === false ? {} : { digest: `sha256:${sha256(artifact.zip)}` }),
        workflow_run: { id: r.id, head_sha: r.sha, repository_id: repoId, ...(artifact.workflowRun ?? {}) },
      }));
      return Response.json({ artifacts });
    }
    m = /^\/repos\/([^/]+\/[^/]+)\/actions\/artifacts\/(\d+)\/zip$/.exec(parsed.pathname);
    if (m) {
      const found = state.artifacts.get(Number(m[2]));
      if (!found) return new Response("{}", { status: 404 });
      if (!headers.get("authorization")) return new Response("auth", { status: 401 });
      if (!(headers.get("accept") ?? "").includes("json"))
        return new Response(JSON.stringify({ message: "Unsupported 'Accept' header" }), { status: 415 });
      return new Response(null, { status: 302, headers: { location: `https://productionresultssa13.blob.core.windows.net/${found.artifact.id}.zip` } });
    }
    m = /^\/repos\/([^/]+\/[^/]+)\/actions\/artifacts\/(\d+)$/.exec(parsed.pathname);
    if (m) {
      const found = state.artifacts.get(Number(m[2]));
      if (!found) return new Response("{}", { status: 404 });
      return Response.json({
        id: found.artifact.id, name: found.artifact.name, expired: !!found.artifact.expired,
        size_in_bytes: found.artifact.zip.length, expires_at: "2026-01-15T00:00:00Z",
        digest: `sha256:${sha256(found.artifact.zip)}`,
      });
    }
    return new Response("{}", { status: 404 });
  };
  return { state, fetcher, repo, pull, run,
    artifact: (id: number, name: string, inner: Uint8Array, extra: Partial<FakeArtifact> = {}) => ({
      id, name, zip: descriptorZip({ [name === "mod" ? "tinkerglass-mod.zip" : "tinkerglass-0.5.0-pr-2-ca94d2f.zip"]: inner }), ...extra,
    }) };
}

async function harness(opts: { token?: boolean; now?: () => number; extra?: Partial<ProxyOptions>; dir?: string } = {}) {
  const dir = opts.dir ?? mkdtempSync(join(tmpdir(), "tg-proxy-builds-"));
  const gh = fakeGitHub();
  const logs: string[] = [];
  let clock = 1_000_000;
  const proxy = createProxy({
    dir, fetch: gh.fetcher, refresh: false, log: (line) => logs.push(line), now: opts.now ?? (() => clock),
    env: opts.token === false ? {} : { TG_PROXY_TOKEN_GITHUB_COM: TOKEN }, maintainers: [], ...opts.extra,
  });
  const call = (path: string, init?: RequestInit, remoteAddress?: string) =>
    proxy.handle(new Request(`${BASE}${path}`, init), remoteAddress);
  return {
    dir, gh, proxy, call, logs, tick: (ms: number) => { clock += ms; },
    postBuild: (repoPath: string, body: unknown, remote?: string) =>
      call(`/repos/github.com/${repoPath}/-/builds`, {
        method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body),
      }, remote),
    done: async (cleanup = true) => { await proxy.close(); if (cleanup) rmSync(dir, { recursive: true, force: true }); },
  };
}

test("mod PR resolves, caches and serves its artifact", async () => {
  const h = await harness();
  const zip = await modArchive();
  h.gh.repo(REPO);
  h.gh.pull(REPO, 13, SHA, { title: "Keep bright", draft: true });
  h.gh.run(REPO, SHA, [h.gh.artifact(1, "mod", zip)]);
  try {
    const res = await h.postBuild(REPO, { pull: 13 });
    assert.equal(res.status, 200);
    const { build, pull } = await res.json() as {
      build: { kind: string; commit: string; sha256: string; size: number; mod: { manifest: { id: string } }; run: { id: number } };
      pull: { number: number; draft: boolean };
    };
    assert.equal(build.kind, "mod");
    assert.equal(build.commit, SHA);
    assert.equal(build.mod.manifest.id, "alpha");
    assert.equal(build.sha256, await sha256Hex(zip));
    assert.equal(build.size, zip.length);
    assert.equal(pull.number, 13);
    assert.equal(pull.draft, true);
    const calls = h.gh.state.calls.length;
    const again = await h.postBuild(REPO, { pull: 13 });
    assert.equal(again.status, 200);
    assert.equal(h.gh.state.calls.length, calls + 2, "cached pull resolve only asks GitHub for repository and PR metadata");
    const authCalls = h.gh.state.calls.filter((c) => c.url.startsWith("https://api.github.com"));
    assert.ok(authCalls.every((c) => c.auth === `Bearer ${TOKEN}`));
    const blobCalls = h.gh.state.calls.filter((c) => c.url.startsWith("https://productionresultssa"));
    assert.ok(blobCalls.length && blobCalls.every((c) => c.auth === null), "token stays off the redirect target");

    const archive = `/repos/github.com/${REPO}/-/builds/${SHA}/archive`;
    const first = await h.call(archive);
    assert.equal(first.status, 200);
    assert.equal(first.headers.get("x-build-kind"), "mod");
    assert.equal(first.headers.get("x-build-commit"), SHA);
    assert.equal(first.headers.get("x-build-sha256"), build.sha256);
    assert.equal(first.headers.get("content-length"), String(zip.length));
    assert.equal(first.headers.get("cache-control"), "public, max-age=0, s-maxage=300, must-revalidate");
    assert.deepEqual(new Uint8Array(await first.arrayBuffer()), zip);
    const etag = first.headers.get("etag")!;
    assert.equal(etag, `"sha256-${build.sha256}"`);
    assert.equal((await h.call(archive, { headers: { "if-none-match": etag } })).status, 304);
    const head = await h.call(archive, { method: "HEAD" });
    assert.equal(head.status, 200);
    assert.equal(await head.text(), "");
    assert.equal((await h.call(archive.replace(SHA, "0".repeat(40)))).status, 404);
    assert.equal((await h.call(archive.replace(SHA, "abc"))).status, 400);
    // full SHA resolves from cache without any upstream call or rate charge
    const before = h.gh.state.calls.length;
    const cached = await h.postBuild(REPO, { ref: SHA }, "127.0.0.1");
    assert.equal(cached.status, 200);
    assert.equal(h.gh.state.calls.length, before);
  } finally { await h.done(); }
});

test("platform PR keeps full bundle in-tree mods and falls back to bundle", async () => {
  const h = await harness();
  const full = await platformBundle(undefined, true);
  h.gh.repo(PLATFORM, { topics: [], fork: false });
  h.gh.pull(PLATFORM, 2, SHA);
  h.gh.run(PLATFORM, SHA, [h.gh.artifact(2, "bundle-full", full)]);
  try {
    const res = await h.postBuild(PLATFORM, { pull: 2 });
    assert.equal(res.status, 200);
    const { build } = await res.json() as { build: { kind: string; platform: { version: string; sdk: string; mods: { id: string; maturity: string }[] } } };
    assert.equal(build.kind, "platform");
    assert.equal(build.platform.version, "0.5.0-pr-2-ca94d2f");
    assert.equal(build.platform.sdk, device.sdk);
    assert.deepEqual(build.platform.mods.map((mod) => [mod.id, mod.maturity]), [["alpha", "stable"]]);
    assert.equal((await h.call(`/repos/github.com/${PLATFORM}/-/builds/${SHA}/archive`)).status, 200);
    // core-only fallback and platform fork detection by source.full_name
    const fork = "someone/tinkerglass-upstream";
    const core = await platformBundle();
    h.gh.repo(fork, { topics: [], fork: true, source: { full_name: PLATFORM } });
    h.gh.pull(fork, 4, "b".repeat(40));
    h.gh.run(fork, "b".repeat(40), [h.gh.artifact(4, "bundle", core)]);
    const forkRes = await h.postBuild(fork, { pull: 4 });
    assert.equal(forkRes.status, 200);
    const forkBuild = (await forkRes.json() as { build: { kind: string; platform: { mods: unknown[] } } }).build;
    assert.equal(forkBuild.kind, "platform");
    assert.deepEqual(forkBuild.platform.mods, []);
  } finally { await h.done(); }
});

test("build resolution rejects invalid repositories, refs and artifacts", async () => {
  const h = await harness();
  const zip = await modArchive();
  h.gh.repo(REPO);
  h.gh.repo("owner/private", { private: true });
  h.gh.repo("owner/no-topic", { topics: [] });
  h.gh.repo("owner/moved-repo");
  h.gh.pull(REPO, 13, SHA);
  h.gh.pull("owner/no-topic", 1, SHA);
  h.gh.run(REPO, SHA, [h.gh.artifact(1, "mod", zip)]);
  try {
    assert.equal((await h.postBuild(REPO, { pull: 13, ref: SHA })).status, 400);
    assert.equal((await h.postBuild(REPO, { pull: 0 })).status, 400);
    assert.equal((await h.postBuild(REPO, { ref: "bad//ref" })).status, 400);
    assert.equal((await h.postBuild("owner/private", { pull: 13 })).status, 422);
    assert.equal((await h.postBuild("owner/no-topic", { pull: 1 })).status, 422);
    const moved = h.gh.state.repos.get("owner/moved-repo")!;
    moved.full_name = "owner/new-name";
    assert.equal((await h.postBuild("owner/moved-repo", { ref: SHA })).status, 422);
    h.gh.pull(REPO, 14, SHA, { base: { repo: { full_name: "other/repo" } } });
    assert.equal((await h.postBuild(REPO, { pull: 14 })).status, 422);
    // ref / HEAD and commit paths
    h.gh.state.commits.set(`${REPO}:HEAD`, SHA);
    assert.equal((await h.postBuild(REPO, { ref: "HEAD" })).status, 200);
    assert.equal((await h.postBuild(REPO, { ref: "missing" })).status, 404);

    // running and approval states
    const runningSha = "c".repeat(40);
    h.gh.run(REPO, runningSha, [], { status: "in_progress", conclusion: null });
    assert.equal((await h.postBuild(REPO, { ref: runningSha })).status, 409);
    const approvalSha = "d".repeat(40);
    h.gh.run(REPO, approvalSha, [], { conclusion: "action_required" });
    assert.equal((await h.postBuild(REPO, { ref: approvalSha })).status, 409);
    const noneSha = "e".repeat(40);
    h.gh.run(REPO, noneSha, []);
    assert.equal((await h.postBuild(REPO, { ref: noneSha })).status, 422);
    const expiredSha = "f".repeat(40);
    h.gh.run(REPO, expiredSha, [h.gh.artifact(5, "mod", zip, { expired: true })]);
    assert.equal((await h.postBuild(REPO, { ref: expiredSha })).status, 410);
    // invalid artifact layout / archive
    const badSha = "1".repeat(40);
    const badOuter = zipSync({ "wrong.zip": await modArchive() });
    h.gh.run(REPO, badSha, [{ id: 6, name: "mod", zip: badOuter }]);
    assert.equal((await h.postBuild(REPO, { ref: badSha })).status, 422);
    const invalidBuildSha = "2".repeat(40);
    const invalidInner = new Uint8Array([1, 2, 3]);
    h.gh.run(REPO, invalidBuildSha, [h.gh.artifact(7, "mod", invalidInner)]);
    assert.equal((await h.postBuild(REPO, { ref: invalidBuildSha })).status, 422);
  } finally { await h.done(); }
});

test("builds require a token and report features through health", async () => {
  const h = await harness({ token: false });
  try {
    const health = await (await h.call("/health")).json() as { features: { builds: boolean; discover: boolean } };
    assert.deepEqual(health.features, { builds: false, discover: true });
    assert.equal((await h.postBuild(REPO, { pull: 1 })).status, 503);
  } finally { await h.done(); }
  const enabled = await harness();
  try {
    const health = await (await enabled.call("/health")).json() as { features: { builds: boolean; discover: boolean } };
    assert.deepEqual(health.features, { builds: true, discover: true });
    const disabled = await harness({ extra: { config: { buildCacheBytes: 0 } } });
    const res = await disabled.postBuild(REPO, { pull: 1 });
    assert.equal(res.status, 503);
    await disabled.done();
  } finally { await enabled.done(); }
});

test("discover caches, filters and serves stale results on upstream errors", async () => {
  const h = await harness();
  h.gh.state.repos.set(REPO, { full_name: REPO, id: 1, private: false, fork: false, topics: ["tinkerglass-mod"], source: null });
  h.gh.state.searchRepos = [
    { full_name: REPO, private: false, description: "A mod", stargazers_count: 3, updated_at: "2026-01-01T00:00:00Z" },
    { full_name: "owner/private", private: true, description: "hidden", stargazers_count: 1, updated_at: "2026-01-01T00:00:00Z" },
    { full_name: "bad/repo", private: "not-bool" },
  ];
  h.gh.state.searchIssues = [
    { number: 13, title: "PR", draft: false, html_url: "https://github.com/Owner/tinkerglass-mod-alpha/pull/13",
      user: { login: "MacieGx" }, repository_url: "https://api.github.com/repos/Owner/tinkerglass-mod-alpha", updated_at: "2026-01-02T00:00:00Z" },
    { number: 2, title: "Fork PR", draft: false, html_url: "https://github.com/tinkerglass-org/tinkerglass/pull/2",
      user: { login: "author" }, repository_url: "https://api.github.com/repos/tinkerglass-org/tinkerglass", updated_at: "2026-01-02T00:00:00Z" },
    { number: 1, title: "Other", draft: false, html_url: "https://github.com/other/other/pull/1",
      user: { login: "author" }, repository_url: "https://api.github.com/repos/other/other", updated_at: "2026-01-02T00:00:00Z" },
    { number: "bad" },
  ];
  try {
    const res = await h.call("/discover");
    assert.equal(res.status, 200);
    const data = await res.json() as { stale: boolean; pulls: { repository: string; number: number; kind: string }[]; repositories: { repository: string }[] };
    assert.equal(data.stale, false);
    assert.deepEqual(data.repositories.map((item) => item.repository), [REPO]);
    assert.deepEqual(data.pulls.map((pull) => [pull.repository, pull.number, pull.kind]), [
      [REPO, 13, "mod"], ["tinkerglass-org/tinkerglass", 2, "platform"],
    ]);
    const calls = h.gh.state.calls.length;
    h.tick(5 * 60_000);
    const cached = await h.call("/discover");
    assert.equal(cached.status, 200);
    assert.equal(h.gh.state.calls.length, calls);
    assert.equal((await cached.json() as { stale: boolean }).stale, false);
    h.gh.state.searchDown = true;
    h.tick(6 * 60_000);
    const stale = await h.call("/discover");
    assert.equal(stale.status, 200);
    assert.equal((await stale.json() as { stale: boolean }).stale, true);
    h.tick(61 * 60_000);
    assert.equal((await h.call("/discover")).status, 502);
  } finally { await h.done(); }
});

test("mixed-case owners, ref mapping and descriptor URLs stay canonical", async () => {
  const h = await harness();
  const zip = await modArchive();
  const lower = "maciegx/tinkerglass";
  const upper = "MacieGx/tinkerglass";
  h.gh.repo(lower, { full_name: upper });
  h.gh.pull(lower, 1, SHA, { html_url: `https://github.com/${upper}/pull/1`, base: { repo: { full_name: upper } } });
  h.gh.run(lower, SHA, [h.gh.artifact(1, "mod", zip)]);
  h.gh.state.commits.set(`${lower}:HEAD`, SHA);
  try {
    const pullRes = await h.postBuild(lower, { pull: 1 });
    assert.equal(pullRes.status, 200);
    const pulled = await pullRes.json() as { build: { run: { url: string } }; pull: { url: string } };
    assert.equal(pulled.pull.url, `https://github.com/${lower}/pull/1`);
    assert.match(pulled.build.run.url, new RegExp(`^https://github\.com/${lower}/actions/runs/[0-9]+$`));
    const refRes = await h.postBuild(lower, { ref: "HEAD" });
    assert.equal(refRes.status, 200);
    assert.equal((await refRes.json() as { build: { commit: string } }).build.commit, SHA);
    assert.equal((await h.postBuild(lower, { ref: "badref" })).status, 404);
    assert.equal((await h.postBuild(lower, { ref: "missing" })).status, 404);
  } finally { await h.done(); }
});

test("forks of mod repositories inherit the upstream topic", async () => {
  const h = await harness();
  const zip = await modArchive();
  h.gh.repo("owner/upstream");
  h.gh.repo("someone/fork", { fork: true, topics: [], source: { full_name: "owner/upstream" } });
  h.gh.run("someone/fork", SHA, [h.gh.artifact(1, "mod", zip)]);
  try {
    const res = await h.postBuild("someone/fork", { ref: SHA });
    assert.equal(res.status, 200);
    assert.equal((await res.json() as { build: { kind: string } }).build.kind, "mod");
    h.gh.repo("someone/no-topic-fork", { fork: true, topics: [], source: { full_name: "owner/plain" } });
    h.gh.repo("owner/plain", { topics: [] });
    assert.equal((await h.postBuild("someone/no-topic-fork", { ref: SHA })).status, 422);
  } finally { await h.done(); }
});

test("repair deletes the build row when its artifact is gone on GitHub", async () => {
  const h = await harness();
  const zip = await modArchive();
  const digest = await sha256Hex(zip);
  h.gh.repo(REPO);
  h.gh.run(REPO, SHA, [h.gh.artifact(9, "mod", zip)]);
  try {
    assert.equal((await h.postBuild(REPO, { ref: SHA })).status, 200);
    rmSync(join(h.dir, "sha256", digest));
    h.gh.state.artifacts.delete(9);
    const archive = await h.call(`/repos/github.com/${REPO}/-/builds/${SHA}/archive`);
    assert.equal(archive.status, 404);
    assert.match((await archive.json() as { error: string }).error, /build not cached/);
    await h.proxy.close();
    const db = new DatabaseSync(join(h.dir, "db.sqlite"));
    try {
      assert.equal((db.prepare("SELECT COUNT(*) AS n FROM builds WHERE repo = ? AND commit_sha = ?")
        .get(`github.com/${REPO}`, SHA) as { n: number }).n, 0);
    } finally { db.close(); }
  } finally { await h.done(); }
});

test("build request limits, layout checks and concurrent download sharing", async () => {
  const h = await harness();
  const zip = await modArchive();
  h.gh.repo(REPO);
  try {
    assert.equal((await h.postBuild(REPO, { ref: "a".repeat(5000) })).status, 413);
    const two = descriptorZip({ "tinkerglass-mod.zip": zip, "extra.bin": new Uint8Array([1]) });
    const traversal = descriptorZip({ "../tinkerglass-mod.zip": zip });
    const wrongRun = h.gh.artifact(12, "mod", zip, { workflowRun: { head_sha: "f".repeat(40) } });
    h.gh.run(REPO, "3".repeat(40), [{ id: 13, name: "mod", zip: two }]);
    h.gh.run(REPO, "4".repeat(40), [{ id: 14, name: "mod", zip: traversal }]);
    h.gh.run(REPO, "5".repeat(40), [wrongRun]);
    assert.equal((await h.postBuild(REPO, { ref: "3".repeat(40) })).status, 422);
    assert.equal((await h.postBuild(REPO, { ref: "4".repeat(40) })).status, 422);
    assert.equal((await h.postBuild(REPO, { ref: "5".repeat(40) })).status, 502);

    const downloadedSha = "6".repeat(40);
    h.gh.run(REPO, downloadedSha, [h.gh.artifact(15, "mod", zip)]);
    const results = await Promise.all([
      h.postBuild(REPO, { ref: downloadedSha }), h.postBuild(REPO, { ref: downloadedSha }),
    ]);
    assert.deepEqual(results.map((res) => res.status), [200, 200]);
    assert.equal(h.gh.state.calls.filter((call) => /\/actions\/artifacts\/15\/zip$/.test(call.url)).length, 1);
    assert.equal(h.gh.state.calls.filter((call) => call.url.startsWith("https://productionresultssa13") &&
      call.url.endsWith("/15.zip")).length, 1);
  } finally { await h.done(); }
});

test("oversized and zip-bomb artifacts are rejected", async () => {
  const h = await harness({ extra: { config: { maxArchiveBytes: 100 } } });
  const zip = await modArchive();
  h.gh.repo(REPO);
  try {
    h.gh.run(REPO, SHA, [h.gh.artifact(1, "mod", zip)]);
    assert.equal((await h.postBuild(REPO, { ref: SHA })).status, 413);
    const bomb = descriptorZip({ "tinkerglass-mod.zip": new Uint8Array(100_000) }, 6);
    h.gh.run(REPO, "7".repeat(40), [{ id: 2, name: "mod", zip: bomb }]);
    assert.equal((await h.postBuild(REPO, { ref: "7".repeat(40) })).status, 413);
  } finally { await h.done(); }
});

test("database version 11 is refused", () => {
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-v11-"));
  const db = new DatabaseSync(join(dir, "db.sqlite"));
  db.exec("PRAGMA user_version = 11");
  db.close();
  try { assert.throws(() => new Store(dir), /unsupported proxy database version 11/); }
  finally { rmSync(dir, { recursive: true, force: true }); }
});

test("OpenAPI documents the build and discovery routes and schemas", () => {
  const paths = proxyOpenApi.paths as Record<string, Record<string, unknown>>;
  assert.ok(paths["/discover"].get);
  assert.ok(paths["/repos/{host}/{owner}/{repo}/-/builds"].post);
  assert.ok(paths["/repos/{host}/{owner}/{repo}/-/builds/{commit}/archive"].get);
  assert.ok(paths["/repos/{host}/{owner}/{repo}/-/builds/{commit}/archive"].head);
  const schemas = proxyOpenApi.components.schemas as Record<string, { required?: string[] }>;
  assert.ok(schemas.BuildRequest && schemas.BuildDescriptor && schemas.BuildResponse && schemas.Discovery && schemas.PullInfo);
  for (const field of ["schema", "repository", "commit", "kind", "run", "artifact", "sha256", "size", "cachedAt"])
    assert.ok(schemas.BuildDescriptor.required?.includes(field), field);
  const headers = proxyOpenApi.components.headers as Record<string, unknown>;
  assert.ok(headers.BuildKind && headers.BuildCommit && headers.BuildDigest);
});

test("build cache cleanup shares blobs with releases, repairs and evicts", async () => {
  const h = await harness({ extra: { config: { buildCacheBytes: 0 } } });
  await h.done();
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-build-store-"));
  const store = new Store(dir);
  try {
    const zip = await modArchive();
    const digest = await sha256Hex(zip);
    const row = {
      repo: "github.com/a/b", commit_sha: SHA, kind: "mod" as const, run_id: 1, artifact_id: 2,
      artifact_name: "mod", sha256: digest, size: zip.length, descriptor: JSON.stringify({ schema: 1 }),
      created_at: "2026-01-01T00:00:00Z", used_at: "2026-01-01T00:00:00Z",
    };
    const staged = { digest, path: store.stageBlob(digest, zip) };
    assert.equal(store.addBuild(row, staged), true);
    assert.ok(existsSync(join(dir, "sha256", digest)));
    assert.equal(store.repairBlob(digest, zip), true);
    rmSync(join(dir, "sha256", digest));
    assert.equal(store.repairBlob(digest, zip), true);
    // a release variant with the same digest is deleted, the build blob stays
    store.addModRelease({ key: "github.com/a/b", host: "github.com", url: "https://github.com/a/b" },
      [{ mod: "github.com/a/b", tag: "v1.0.0", mod_id: "alpha", release_id: 1, asset_id: 1,
        sha256: digest, size: zip.length, manifest: "{}" }],
      [{ digest, path: store.stageBlob(digest, zip) }]);
    assert.equal(store.deleteVariant("github.com/a/b", "v1.0.0", "alpha", digest), true);
    assert.ok(existsSync(join(dir, "sha256", digest)), "the build still references the blob");
    // eviction drops the blob when no release references it, keeps the newest row
    const second = new Uint8Array([4, 5, 6]);
    const secondDigest = sha256(second);
    const secondRow = { ...row, commit_sha: "b".repeat(40), sha256: secondDigest, size: second.length,
      used_at: "2026-01-02T00:00:00Z" };
    const staged2 = { digest: secondDigest, path: store.stageBlob(secondDigest, second) };
    assert.equal(store.addBuild(secondRow, staged2), true);
    store.evictBuilds(second.length, { repo: secondRow.repo, commit_sha: secondRow.commit_sha });
    assert.equal(store.build(row.repo, row.commit_sha), undefined);
    assert.ok(!existsSync(join(dir, "sha256", digest)));
    assert.ok(store.build(secondRow.repo, secondRow.commit_sha));
    assert.ok(existsSync(join(dir, "sha256", secondDigest)));
    // deleteRepo removes build rows as well
    assert.equal(store.deleteRepo("github.com/a/b"), true);
    assert.equal(store.build(secondRow.repo, secondRow.commit_sha), undefined);
    assert.ok(!existsSync(join(dir, "sha256", secondDigest)));
  } finally { store.close(); rmSync(dir, { recursive: true, force: true }); }
});
