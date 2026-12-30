import assert from "node:assert/strict";
import { test } from "node:test";
import { Zip, ZipDeflate, zipSync } from "fflate";
import { writeBundle, type BundleMeta } from "../src/bundle.ts";
import { unzipBounded } from "../src/mod/release.ts";
import { device } from "../src/contract.ts";
import { validateManifest } from "../src/mod/manifest.ts";
import { githubModSource, modSource } from "../src/mod/source.ts";
import {
  buildLabel, downloadBuildArchive, parseGitHubTarget, proxyFeatures, resolveBuild,
  validateBuildDescriptor, type BuildDescriptor,
} from "../src/mod/builds.ts";
import { sha256Hex } from "../src/bundle.ts";

const SOURCE = githubModSource("https://github.com/owner/example");
const SHA = "a".repeat(40);

test("parseGitHubTarget accepts repository, release, pull, commit and tree URLs", () => {
  const repo = parseGitHubTarget("https://github.com/owner/example");
  assert.deepEqual(repo, { kind: "repo", source: SOURCE });
  for (const input of ["https://www.github.com/OWNER/Example.git/", "github.com/owner/example/releases",
    "github.com/owner/example/releases/latest", "https://github.com/owner/example?tab=readme#top"])
    assert.deepEqual(parseGitHubTarget(input), { kind: "repo", source: SOURCE }, input);
  assert.deepEqual(parseGitHubTarget("https://github.com/owner/example/releases/tag/v1.2.3"),
    { kind: "release", source: SOURCE, tag: "v1.2.3" });
  assert.deepEqual(parseGitHubTarget("https://github.com/owner/example/pull/13/files?x=1#note"),
    { kind: "pull", source: SOURCE, number: 13 });
  assert.deepEqual(parseGitHubTarget("https://github.com/owner/example/pull/13/commits"),
    { kind: "pull", source: SOURCE, number: 13 });
  assert.deepEqual(parseGitHubTarget("https://github.com/owner/example/commit/abcdef1"),
    { kind: "ref", source: SOURCE, ref: "abcdef1" });
  assert.deepEqual(parseGitHubTarget("https://github.com/owner/example/tree/feature/a.b_c/d"),
    { kind: "ref", source: SOURCE, ref: "feature/a.b_c/d" });
  assert.deepEqual(parseGitHubTarget("github.com/owner/example/actions/runs/42/job/123"),
    { kind: "run", source: SOURCE, run: 42 });
  for (const bad of ["github.com/owner/example/actions/runs/0", "http://github.com/owner/example", "https://gitlab.com/owner/example",
    "https://user@github.com/owner/example", "https://github.com:444/owner/example",
    "https://github.com/owner", "https://github.com/owner/example/pull/0",
    "https://github.com/owner/example/commit/xyz", "https://github.com/owner/example/tree/a//b",
    "not a url", "https://github.com/owner/example/releases/tag/latest?"])
    assert.throws(() => parseGitHubTarget(bad), /Expected a github.com repository/, bad);
});

function descriptor(overrides: Partial<BuildDescriptor> = {}): BuildDescriptor {
  const manifest = validateManifest({
    schema: 3, id: "alpha", name: "Alpha", version: "1.0.0", summary: "test", sdk: "^1.0.0",
    platforms: { zv902: "1.0.1600" }, build: { preload: { src: ["main.c"] } },
  });
  return {
    schema: 1, repository: SOURCE.url, commit: SHA, kind: "mod",
    run: { id: 42, event: "pull_request", url: `${SOURCE.url}/actions/runs/42`, createdAt: "2026-01-01T00:00:00Z" },
    artifact: { id: 7, name: "mod", expiresAt: "2026-01-15T00:00:00Z" },
    sha256: "b".repeat(64), size: 10, cachedAt: "2026-01-01T00:00:00Z",
    mod: { manifest: manifest as Extract<typeof manifest, { schema: 3 }>, sdk: device.sdk, panel: false },
    ...overrides,
  };
}

test("validateBuildDescriptor checks every field and kind agreement", () => {
  const good = descriptor();
  assert.deepEqual(validateBuildDescriptor(good, SOURCE), good);
  assert.equal(validateBuildDescriptor(good, SOURCE, SHA).commit, SHA);
  assert.throws(() => validateBuildDescriptor(good, SOURCE, "c".repeat(40)), /invalid build commit/);
  const mutate = (change: (value: Record<string, unknown>) => void, pattern: RegExp) => {
    const value = structuredClone(good) as unknown as Record<string, unknown>;
    change(value);
    assert.throws(() => validateBuildDescriptor(value, SOURCE), pattern);
  };
  mutate((v) => { v.repository = "https://github.com/other/example"; }, /invalid build descriptor/);
  mutate((v) => { v.extra = 1; }, /unexpected extra/);
  mutate((v) => { (v.run as Record<string, unknown>).url = "https://evil/runs/42"; }, /invalid build run URL/);
  mutate((v) => { (v.mod as Record<string, unknown>).manifest = { schema: 3, id: "core.menu" }; }, /manifest/);
  mutate((v) => { v.platform = { version: "0.5.0", sdk: device.sdk, mods: [] }; }, /invalid mod build descriptor/);
  mutate((v) => { (v.mod as Record<string, unknown>).sdk = "bad"; }, /invalid mod build SDK/);
  mutate((v) => { v.size = device.limits.archive_bytes + 1; }, /invalid build archive size/);
  const platform: BuildDescriptor = {
    schema: 1, repository: SOURCE.url, commit: SHA, kind: "platform",
    run: { id: 42, event: "push", url: `${SOURCE.url}/actions/runs/42`, createdAt: "2026-01-01T00:00:00Z" },
    artifact: { id: 7, name: "bundle-full", expiresAt: "2026-01-15T00:00:00Z" },
    sha256: "b".repeat(64), size: 10, cachedAt: "2026-01-01T00:00:00Z",
    platform: { version: "0.5.0-pr-2-ca94d2f", sdk: device.sdk, mods: [
      { id: "alpha", name: "Alpha", version: "1.0.0", summary: "test", maturity: "stable" },
    ] },
  };
  assert.deepEqual(validateBuildDescriptor(platform, SOURCE), platform);
  const badPlatform = structuredClone(platform) as unknown as { platform: { mods: { id: string }[] } };
  badPlatform.platform.mods.push({ id: "alpha" } as never);
  assert.throws(() => validateBuildDescriptor(badPlatform, SOURCE), /invalid/);
});

test("downloadBuildArchive checks headers, digest and one 404 re-resolve", async () => {
  const body = new Uint8Array([1, 2, 3, 4]);
  const digest = await sha256Hex(body);
  const build = descriptor({ sha256: digest, size: body.length });
  const archive = `https://proxy.example/repos/github.com/owner/example/-/builds/${SHA}/archive`;
  const requests: string[] = [];
  const oldFetch = globalThis.fetch;
  try {
    globalThis.fetch = async (input, init) => {
      requests.push(`${init?.method ?? "GET"} ${String(input)}`);
      assert.ok(!String(input).includes("mod proxy"));
      return new Response(body, { headers: {
        "x-build-kind": "mod", "x-build-commit": SHA, "x-build-sha256": digest,
      } });
    };
    assert.deepEqual(await downloadBuildArchive("https://proxy.example", build), body);
    let mismatch = true;
    globalThis.fetch = async () => new Response(body, { headers: {
      "x-build-kind": mismatch ? "platform" : "mod", "x-build-commit": SHA, "x-build-sha256": digest,
    } });
    await assert.rejects(downloadBuildArchive("https://proxy.example", build), /does not match/);
    globalThis.fetch = async () => new Response(body, { headers: {
      "x-build-kind": "mod", "x-build-commit": SHA, "x-build-sha256": "c".repeat(64),
    } });
    await assert.rejects(downloadBuildArchive("https://proxy.example", build), /does not match/);
    let calls = 0;
    globalThis.fetch = async (input, init) => {
      const url = String(input);
      calls++;
      if (init?.method === "POST" && url.endsWith("/-/builds"))
        return Response.json({ build });
      if (calls === 1) return Response.json({ error: "build not cached; resolve it again" }, { status: 404 });
      return new Response(body, { headers: {
        "x-build-kind": "mod", "x-build-commit": SHA, "x-build-sha256": digest,
      } });
    };
    assert.deepEqual(await downloadBuildArchive("https://proxy.example", build), body);
    assert.equal(calls, 3);
    const locations: string[] = [];
    const originalLocation = Object.getOwnPropertyDescriptor(globalThis, "location");
    Object.defineProperty(globalThis, "location", { configurable: true, value: new URL("https://site.example") });
    try {
      globalThis.fetch = async (input, init) => {
        locations.push(String(input));
        if (String(input).endsWith("/health")) return Response.json({ status: "ok" });
        if (init?.method === "POST") return Response.json({ build, pull: {
          number: 13, title: "PR", author: "author", url: `${SOURCE.url}/pull/13`, state: "open", merged: false, draft: false,
        } });
        return new Response("{}", { status: 404 });
      };
      assert.deepEqual(await proxyFeatures("https://proxy.example"), { builds: false, discover: false });
      assert.deepEqual(await proxyFeatures("https://proxy.example"), { builds: false, discover: false });
      const resolved = await resolveBuild("https://proxy.example", SOURCE, { pull: 13 });
      assert.equal(resolved.build.commit, SHA);
      // malformed pull metadata is rejected
      globalThis.fetch = async (input) => String(input).endsWith("/health")
        ? Response.json({ status: "ok", features: { builds: true, discover: true } })
        : Response.json({ build, pull: { number: 13 } });
      await assert.rejects(resolveBuild("https://proxy.example", SOURCE, { pull: 13 }), /invalid pull request/);
    } finally {
      if (originalLocation) Object.defineProperty(globalThis, "location", originalLocation);
      else Reflect.deleteProperty(globalThis, "location");
    }
    assert.ok(locations.some((url) => url.endsWith("/-/builds")));
  } finally {
    globalThis.fetch = oldFetch;
  }
});

test("bounded unzip reads data-descriptor zips at levels 0 and 6", () => {
  const data = new TextEncoder().encode("inner archive bytes ".repeat(20));
  for (const level of [0, 6] as const) {
    const chunks: Uint8Array[] = [];
    const zip = new Zip((error, chunk) => { if (error) throw error; chunks.push(chunk); });
    const file = new ZipDeflate("tinkerglass-mod.zip", { level });
    zip.add(file);
    file.push(data, true);
    zip.end();
    const total = chunks.reduce((sum, chunk) => sum + chunk.length, 0);
    const out = new Uint8Array(total);
    let offset = 0;
    for (const chunk of chunks) { out.set(chunk, offset); offset += chunk.length; }
    const { raw } = unzipBounded(out, 10_000);
    assert.deepEqual(raw["tinkerglass-mod.zip"], data, `level ${level}`);
  }
});

test("bounded bundle reads reject zip bombs; build labels name the source", async () => {
  const meta: BundleMeta = {
    schema: 2, name: "tinkerglass", version: "0.1.0", sdk: device.sdk, runtime: { files: [] }, mods: [],
  };
  const bundleJson = new TextEncoder().encode(JSON.stringify(meta));
  const bomb = zipSync({ "bundle.json": bundleJson, "files/big": new Uint8Array(100_000) });
  assert.ok(bomb.length < 1024, "the compressed archive is tiny");
  await assert.rejects((await import("../src/bundle.ts")).readBundle(bomb, "local", { maxBytes: 1024 }), /exceeds/);
  await assert.rejects((await import("../src/bundle.ts")).readBundle(bomb, "local"), /unlisted file/);
  const build = descriptor();
  assert.equal(buildLabel(build), "owner/example @ aaaaaaa");
  assert.equal(buildLabel(build, { number: 13, title: "x", author: "a", url: `${SOURCE.url}/pull/13`, state: "open", merged: false, draft: false }),
    "PR #13 · owner/example @ aaaaaaa");
  assert.equal(buildLabel(build, undefined, "HEAD"), "owner/example @ aaaaaaa (HEAD)");
  assert.equal(typeof modSource, "function");
});
