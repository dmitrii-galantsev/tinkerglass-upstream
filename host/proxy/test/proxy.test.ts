import assert from "node:assert/strict";
import { mkdtempSync, readFileSync, rmSync, statSync, utimesSync, writeFileSync } from "node:fs";
import { open } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { DatabaseSync } from "node:sqlite";
import { test } from "node:test";
import proxyLimits from "../../../contract/mod-proxy.json" with { type: "json" };
import proxyOpenApi from "../../../contract/mod-proxy.openapi.json" with { type: "json" };
import { sha256Hex } from "../../core/src/bundle.ts";
import { validateManifest } from "../../core/src/mod/manifest.ts";
import { announceProxiedMod, listKnownMods } from "../../core/src/mod-proxy.ts";
import { modSource } from "../../core/src/mod/source.ts";
import { writeModRelease, type ModReleaseMeta } from "../../core/src/mod/release.ts";
import { parseConfig } from "../src/config.ts";
import { createProxy, type ProxyOptions } from "../src/proxy.ts";
import { RateLimiter } from "../src/rate-limit.ts";
import { serveProxy } from "../src/server.ts";
import { Store } from "../src/store.ts";

const BASE = "http://proxy.test";

test("proxy attestation limits match the OpenAPI contract", () => {
  assert.deepEqual(proxyOpenApi["x-tinkerglass-limits"], proxyLimits.limits);
});

async function archive(version: string, id = "alpha"): Promise<Uint8Array> {
  const data = new TextEncoder().encode(`library ${version}`);
  const path = `mods/${id}/${id}.so`;
  const meta: ModReleaseMeta = {
    schema: 1, sdk: "1.0.0",
    manifest: validateManifest({ schema: 3, id, name: id, version, summary: "test", sdk: "^1.0.0",
      platforms: { zv902: "1.0.1600" }, build: { preload: { src: ["main.c"] } } }),
    files: [{ path, size: data.length, sha256: await sha256Hex(data), mode: "0644", label: "lib" }],
  };
  return writeModRelease(meta, new Map([[path, data]]));
}

interface Release { tag: string; id: number; assetId: number; zip: Uint8Array; digest?: boolean; assets?: number; prerelease?: boolean; apiPath?: string; }

function github(releases: Record<string, Release[]>, calls: { url: string; auth: string | null }[] = []) {
  const state = { down: false, stars: 7, topics: ["tinkerglass-mod"], attestations: [] as unknown[], pages: undefined as Record<string, unknown> | undefined };
  const fetcher: typeof fetch = async (input, init) => {
    const url = String(input);
    const headers = new Headers(init?.headers);
    calls.push({ url, auth: headers.get("authorization") });
    if (state.down) return new Response("down", { status: 503 });
    const rel = /^https:\/\/api\.github\.com\/repos\/([^/]+\/[^/]+)\/releases\/(latest|tags\/([^/]+))$/.exec(url);
    if (rel) {
      const list = releases[rel[1]];
      const r = rel[2] === "latest" ? list?.at(-1) : list?.find((x) => x.tag === decodeURIComponent(rel[3]));
      if (!r) return new Response("{}", { status: 404 });
      const asset = { id: r.assetId, name: "tinkerglass-mod.zip", state: "uploaded", size: r.zip.length,
        digest: r.digest === false ? null : `sha256:${await sha256Hex(r.zip)}` };
      return Response.json({ id: r.id, url: `https://api.github.com/repos/${r.apiPath ?? rel[1]}/releases/${r.id}`,
        tag_name: r.tag, draft: false, prerelease: !!r.prerelease,
        assets: Array.from({ length: r.assets ?? 1 }, () => asset) });
    }
    const asset = /\/releases\/assets\/(\d+)$/.exec(url);
    if (asset) {
      const r = Object.values(releases).flat().find((x) => x.assetId === Number(asset[1]))!;
      return new Response(null, { status: 302, headers: { location: `https://objects.githubusercontent.com/${r.assetId}` } });
    }
    const object = /^https:\/\/objects\.githubusercontent\.com\/(\d+)$/.exec(url);
    if (object) return new Response(Object.values(releases).flat().find((x) => x.assetId === Number(object[1]))!.zip);
    if (/\/repos\/[^/]+\/[^/]+$/.test(url)) return Response.json({ stargazers_count: state.stars, topics: state.topics });
    if (url.includes("/attestations/")) {
      const page = state.pages?.[url];
      if (page) return page as Response;
      return Response.json({ attestations: state.attestations.map((bundle) => ({ bundle })) });
    }
    return new Response("{}", { status: 404 });
  };
  return { fetcher, state, calls };
}

function bundle(digest: string, extra = "", predicateType = "https://example/p") {
  const statement = { _type: "https://in-toto.io/Statement/v1", predicateType, subject: [{ digest: { sha256: digest } }], extra };
  return {
    mediaType: "application/vnd.dev.sigstore.bundle.v0.3+json", verificationMaterial: { certificate: { rawBytes: "x" } },
    dsseEnvelope: { payloadType: "application/vnd.in-toto+json", payload: Buffer.from(JSON.stringify(statement)).toString("base64"), signatures: [{ sig: "c2ln" }] },
  };
}

async function harness(releases: Record<string, Release[]>, extra: Partial<ProxyOptions> = {}) {
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-"));
  const gh = github(releases);
  const logs: string[] = [];
  let clock = 1_000_000;
  const open = (more: Partial<ProxyOptions> = {}) => createProxy({
    dir, fetch: gh.fetcher, refresh: false, log: (l) => logs.push(l), now: () => clock, env: {}, ...extra, ...more,
  });
  const proxy = open();
  const call = (path: string, init?: RequestInit) => proxy.handle(new Request(`${BASE}${path}`, init));
  return { dir, gh, logs, proxy, call, open, tick: (ms: number) => { clock += ms; },
    done: async () => { await proxy.close(); rmSync(dir, { recursive: true, force: true }); } };
}

const REPO = "/mods/github.com/owner/any-name";

test("rate limit tracking stays bounded without evicting active clients", () => {
  let now = 0;
  const limiter = new RateLimiter(1, [], () => now);
  const request = new Request(BASE);
  for (let i = 0; i < 10_000; i++)
    limiter.forRequest(request, `10.0.${Math.floor(i / 256)}.${i % 256}`)();
  assert.throws(() => limiter.forRequest(request, "198.51.100.1")(), /client capacity reached/);
  assert.throws(() => limiter.forRequest(request, "10.0.0.0")(), /1 upstream requests per minute/);
  now = 60_000;
  assert.doesNotThrow(() => limiter.forRequest(request, "198.51.100.1")());
});

test("IPv6 clients share a rate limit per /64", () => {
  const limiter = new RateLimiter(1, [], () => 0);
  const request = new Request(BASE);
  limiter.forRequest(request, "2001:db8:0:1::1")();
  assert.throws(() => limiter.forRequest(request, "2001:db8:0:1::ffff")(), /rate limit exceeded/);
  assert.doesNotThrow(() => limiter.forRequest(request, "2001:db8:0:2::1")());
  assert.doesNotThrow(() => limiter.forRequest(request, "192.0.2.1")());
  assert.throws(() => limiter.forRequest(request, "::ffff:192.0.2.1")(), /rate limit exceeded/);
});

test("a rate-limited caller does not poison another caller's shared lookup", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] },
    { config: { requestsPerMinute: 1 } });
  try {
    const request = (path: string, method: string, ip: string) =>
      h.proxy.handle(new Request(`${BASE}${path}`, { method }), ip);
    assert.equal((await request("/mods/github.com/missing/repo", "POST", "198.51.100.1")).status, 404);
    const path = `${REPO}/-/releases/latest/archive`;
    const [limited, allowed] = await Promise.all([
      request(path, "GET", "198.51.100.1"),
      request(path, "GET", "198.51.100.2"),
    ]);
    assert.equal(limited.status, 429);
    assert.equal(allowed.status, 200);
    await allowed.arrayBuffer();
  } finally { await h.done(); }
});

test("upstream requests are limited to five per IP per minute, without blocking cached reads", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  const call = (path: string, method = "GET", ip = "198.51.100.1") =>
    h.proxy.handle(new Request(`${BASE}${path}`, { method }), ip);
  try {
    for (let i = 0; i < 5; i++) assert.equal((await call(REPO, "POST")).status, 200);
    const before = h.gh.calls.length;
    const limited = await call(REPO, "POST");
    assert.equal(limited.status, 429);
    assert.equal(limited.headers.get("retry-after"), "60");
    assert.equal(limited.headers.get("access-control-allow-origin"), "*");
    assert.match(limited.headers.get("access-control-expose-headers")!, /retry-after/);
    assert.match((await limited.json() as { error: string }).error, /5 upstream requests per minute per IP; retry in 60 seconds/);
    for (const path of ["/health", "/mods", REPO, `/attestations/sha256/${await sha256Hex(zip)}`,
      `${REPO}/-/releases/latest/archive`, `${REPO}/-/releases/v1.0.0/archive`]) {
      const cached = await call(path);
      assert.equal(cached.status, 200, path);
      await cached.arrayBuffer();
    }
    assert.equal((await call(REPO, "OPTIONS")).status, 204);
    assert.equal(h.gh.calls.length, before);
    assert.equal((await call(REPO, "POST", "198.51.100.2")).status, 200);
    h.tick(1000);
    assert.equal((await call(REPO, "POST")).headers.get("retry-after"), "59");
    h.tick(59_000);
    assert.equal((await call(REPO, "POST")).status, 200);
  } finally { await h.done(); }
});

test("blob recovery and expired latest lookups cannot bypass the upstream request limit", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] }, {
    config: { requestsPerMinute: 1 },
  });
  const call = (path: string, method = "GET") =>
    h.proxy.handle(new Request(`${BASE}${path}`, { method }), "198.51.100.1");
  try {
    const first = await call(`${REPO}/-/releases/latest/archive`);
    assert.equal(first.status, 200);
    await first.arrayBuffer();
    rmSync(join(h.dir, "sha256", await sha256Hex(zip)));
    const before = h.gh.calls.length;
    assert.equal((await call(`${REPO}/-/releases/v1.0.0/archive`)).status, 429);
    assert.equal(h.gh.calls.length, before);
    h.tick(301_000);
    assert.equal((await call(`${REPO}?tag=v1.0.0`, "POST")).status, 200);
    const beforeLatest = h.gh.calls.length;
    assert.equal((await call(`${REPO}/-/releases/latest/archive`)).status, 429);
    assert.equal(h.gh.calls.length, beforeLatest, "rate limits do not fall back to a stale latest lookup");
    h.tick(60_000);
    const recovered = await call(`${REPO}/-/releases/latest/archive`);
    assert.equal(recovered.status, 200, "latest lookup and blob recovery charge the request only once");
    await recovered.arrayBuffer();
    assert.equal((await call(REPO, "POST")).status, 429);
  } finally { await h.done(); }
});

test("HTTP rate limits trust Cloudflare client IPs only from configured tunnel peers", async () => {
  for (const trust of [false, true]) {
    const dir = mkdtempSync(join(tmpdir(), "tg-proxy-rate-"));
    const gh = github({});
    const running = await serveProxy({ dir, port: 0, refresh: false, fetch: gh.fetcher, log: () => {}, env: {},
      config: { requestsPerMinute: 1, trustedProxies: trust ? ["127.0.0.1"] : [] } });
    const call = (ip: string) => fetch(`${running.url}${REPO}`, {
      method: "POST", headers: { "cf-connecting-ip": ip, "x-forwarded-for": ip },
    });
    try {
      assert.equal((await call("198.51.100.1")).status, 404);
      assert.equal((await call("198.51.100.2")).status, trust ? 404 : 429);
      const before = gh.calls.length;
      const limited = await call("198.51.100.1");
      assert.equal(limited.status, 429);
      assert.ok(Number(limited.headers.get("retry-after")) > 0);
      assert.equal(gh.calls.length, before);
      if (trust) {
        assert.equal((await call("2001:0db8:0:0:0:0:0:1")).status, 404);
        assert.equal((await call("2001:db8::1")).status, 429);
        assert.equal((await call("::ffff:198.51.100.1")).status, 429);
        assert.equal((await call("not-an-ip")).status, 400);
        assert.equal((await call("fe80::1%lo0")).status, 400);
        assert.equal((await call("198.51.100.3, 198.51.100.4")).status, 400);
      }
    } finally { await running.close(); rmSync(dir, { recursive: true, force: true }); }
  }
});

test("non-mod repositories cannot be announced or downloaded", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  try {
    h.gh.state.topics = ["tinkerglass-mod-example"];
    for (const [path, method] of [
      [REPO, "POST"], [`${REPO}?tag=v1.0.0`, "POST"],
      [`${REPO}/-/releases/latest/archive`, "GET"], [`${REPO}/-/releases/v1.0.0/archive`, "GET"],
      [`${REPO}/-/releases/latest/archive`, "HEAD"],
    ]) {
      const response = await h.call(path, { method });
      assert.equal(response.status, 422);
      assert.match((await response.json() as { error: string }).error,
        /https:\/\/github.com\/owner\/any-name is not a tinkerglass mod repository: add the "tinkerglass-mod" topic/);
    }
    assert.ok(h.gh.calls.every(({ url }) => url === "https://api.github.com/repos/owner/any-name"));
    assert.equal((await h.call(REPO)).status, 404);
    assert.deepEqual(await (await h.call("/mods")).json(), { mods: [] });
    const store = new Store(h.dir);
    try { assert.equal(await store.openBlob(await sha256Hex(zip)), undefined); }
    finally { store.close(); }
    h.gh.state.topics = ["other-topic", "tinkerglass-mod"];
    assert.equal((await h.call(REPO, { method: "POST" })).status, 200);
  } finally { await h.done(); }
});

test("removing the mod topic prevents refreshes and blob recovery", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  try {
    assert.equal((await h.call(REPO, { method: "POST" })).status, 200);
    h.gh.state.topics = [];
    h.gh.calls.length = 0;
    assert.equal((await h.call(REPO, { method: "POST" })).status, 422);
    rmSync(join(h.dir, "sha256", await sha256Hex(zip)));
    assert.equal((await h.call(`${REPO}/-/releases/v1.0.0/archive`)).status, 422);
    assert.ok(h.gh.calls.every(({ url }) => url === "https://api.github.com/repos/owner/any-name"));
  } finally { await h.done(); }
});

test("concurrent latest and tagged requests cache the same release", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  try {
    const responses = await Promise.all([
      h.call(`${REPO}/-/releases/latest/archive`),
      h.call(`${REPO}/-/releases/v1.0.0/archive`),
    ]);
    assert.deepEqual(responses.map((response) => response.status), [200, 200]);
    const listing = await (await h.call(REPO)).json() as { releases: unknown[] };
    assert.equal(listing.releases.length, 1);
  } finally { await h.done(); }
});

test("failed release insertion does not leave an empty catalog entry", () => {
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-transaction-"));
  const store = new Store(dir);
  try {
    store.db.exec("CREATE TRIGGER reject_release BEFORE INSERT ON releases BEGIN SELECT RAISE(FAIL, 'test failure'); END");
    assert.throws(() => store.addModRelease({ key: "github.com/a/b", host: "github.com", url: "https://github.com/a/b" }, "now", {
      mod: "github.com/a/b", tag: "v1.0.0", release_id: 1, asset_id: 1, sha256: "a".repeat(64),
      size: 1, manifest: "{}", first_seen: "now",
    }), /test failure/);
    assert.equal(store.mod("github.com/a/b"), undefined);
  } finally { store.close(); rmSync(dir, { recursive: true, force: true }); }
});

test("cached versions remain independently downloadable after restart and upstream failure", async () => {
  const first = await archive("1.0.0");
  const second = await archive("2.0.0");
  const h = await harness({ "owner/any-name": [
    { tag: "v1.0.0", id: 1, assetId: 11, zip: first },
    { tag: "v2.0.0", id: 2, assetId: 12, zip: second },
  ] });
  let reopened: ReturnType<typeof createProxy> | undefined;
  try {
    assert.equal((await h.call(REPO, { method: "POST" })).status, 200);
    assert.equal((await h.call(`${REPO}?tag=v1.0.0`, { method: "POST" })).status, 200);
    const listing = await (await h.call(REPO)).json() as { latest: string; releases: { tag: string }[] };
    assert.equal(listing.latest, "v2.0.0");
    assert.deepEqual(listing.releases.map((release) => release.tag), ["v2.0.0", "v1.0.0"]);
    await h.proxy.close();
    h.gh.state.down = true;
    reopened = h.open();
    for (const [tag, expected] of [["v1.0.0", first], ["v2.0.0", second], ["latest", second]] as const) {
      const response = await reopened.handle(new Request(`${BASE}${REPO}/-/releases/${tag}/archive`));
      assert.equal(response.status, 200);
      assert.deepEqual(new Uint8Array(await response.arrayBuffer()), expected);
    }
  } finally { await reopened?.close(); await h.done(); }
});

test("refuses a release whose repository moved", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [
    { tag: "v1.0.0", id: 1, assetId: 11, zip, apiPath: "other/any-name" },
  ] });
  try {
    const response = await h.call(`${REPO}/-/releases/latest/archive`);
    assert.equal(response.status, 422);
    assert.match((await response.json() as { error: string }).error, /repository moved/);
    assert.deepEqual((await (await h.call("/mods")).json() as { mods: unknown[] }).mods, []);
  } finally { await h.done(); }
});

test("serves, counts downloads, handles ETag, HEAD and cache headers", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  try {
    assert.equal((await h.call("/mods/github.com/unknown/repo")).status, 404);
    const latest = await h.call(`${REPO}/-/releases/latest/archive`);
    assert.equal(latest.status, 200);
    assert.equal(latest.headers.get("cache-control"), "no-cache");
    assert.equal(latest.headers.get("x-mod-tag"), "v1.0.0");
    assert.equal(latest.headers.get("x-mod-release-id"), "1");
    assert.equal(latest.headers.get("x-mod-asset-id"), "11");
    const sha = await sha256Hex(zip);
    assert.equal(latest.headers.get("etag"), `"sha256-${sha}"`);
    assert.equal(latest.headers.get("access-control-allow-origin"), "*");
    assert.match(latest.headers.get("access-control-expose-headers")!, /x-mod-release-id, x-mod-asset-id/);
    assert.deepEqual(new Uint8Array(await latest.arrayBuffer()), zip);
    const tagged = await h.call(`${REPO}/-/releases/v1.0.0/archive`);
    assert.equal(tagged.headers.get("cache-control"), "no-cache");
    assert.equal((await h.call(`${REPO}/-/releases/v1.0.0/archive`, { headers: { "if-none-match": `"sha256-${sha}"` } })).status, 304);
    const head = await h.call(`${REPO}/-/releases/v1.0.0/archive`, { method: "HEAD" });
    assert.equal(head.status, 200);
    assert.equal(head.headers.get("x-mod-sha256"), sha);
    assert.equal(head.headers.get("x-mod-release-id"), "1");
    assert.equal(head.headers.get("x-mod-asset-id"), "11");
    const mod = await (await h.call(REPO)).json() as { downloads: number; releases: { downloads: number; manifest: { id: string } }[] };
    assert.equal(mod.downloads, 2);
    assert.equal(mod.releases[0].downloads, 2);
    const listing = await (await h.call("/mods")).json() as { mods: { downloads: number; releases: { downloads: number }[] }[] };
    assert.equal(listing.mods[0].downloads, 2);
    assert.equal(listing.mods[0].releases[0].downloads, 2);
    assert.equal(mod.releases[0].manifest.id, "alpha");
    assert.equal((await h.call("/health")).status, 200);
    assert.equal((await h.call("/mods/", { method: "DELETE" })).status, 405);
    assert.equal((await h.call("/mods", { method: "OPTIONS" })).status, 204);
    assert.equal((await h.call(`${REPO}/-/releases/1.0.0-rc.1/archive`)).status, 400);
    assert.equal((await h.call("/mods/github.com/a%2Fb/c/-/releases/latest/archive")).status, 400);
    assert.equal((await h.call("/mods/github.com/a/b/c")).status, 400);
    assert.equal((await h.call("/mods/example.org/a/b")).status, 404);
  } finally { await h.done(); }
});

test("rejects non-mods and pins release identity", async () => {
  const zip = await archive("1.0.0");
  const releases: Record<string, Release[]> = {
    "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }],
    "owner/bad": [{ tag: "v1.0.0", id: 2, assetId: 12, zip: new Uint8Array([1, 2, 3]) }],
    "owner/pre": [{ tag: "v1.0.0", id: 3, assetId: 13, zip, prerelease: true }],
    "owner/two": [{ tag: "v1.0.0", id: 4, assetId: 14, zip, assets: 2 }],
    "owner/rel": [{ tag: "v1.0.0", id: 5, assetId: 15, zip }],
  };
  const h = await harness(releases);
  try {
    for (const name of ["bad", "pre", "two"])
      assert.equal((await h.call(`/mods/github.com/owner/${name}/-/releases/latest/archive`)).status, 422, name);
    assert.equal((await h.call("/mods")).status, 200);
    assert.deepEqual(((await (await h.call("/mods")).json()) as { mods: unknown[] }).mods, []);
    assert.equal((await h.call(`${REPO}/-/releases/latest/archive`)).status, 200);
    releases["owner/any-name"][0] = { tag: "v1.0.0", id: 1, assetId: 99, zip: await archive("1.0.0", "other") };
    const announced = await h.call(`${REPO}?tag=v1.0.0`, { method: "POST" });
    assert.equal(announced.status, 502);
  } finally { await h.done(); }
});

test("corrupt blob is re-downloaded; forge down serves cache; size limits", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  try {
    await h.call(`${REPO}/-/releases/latest/archive`);
    const sha = await sha256Hex(zip);
    writeFileSync(join(h.dir, "sha256", sha), "garbage");
    const again = await h.call(`${REPO}/-/releases/v1.0.0/archive`);
    assert.deepEqual(new Uint8Array(await again.arrayBuffer()), zip);
    assert.deepEqual(new Uint8Array(readFileSync(join(h.dir, "sha256", sha))), zip);
    h.gh.state.down = true;
    h.tick(301_000);
    assert.equal((await h.call(`${REPO}/-/releases/latest/archive`)).status, 200);
    const small = h.open({ config: { maxArchiveBytes: 10 } });
    assert.equal((await small.handle(new Request(`${BASE}${REPO}/-/releases/v1.0.0/archive`))).status, 413);
    await small.close();
  } finally { await h.done(); }
});

test("blob checks are reused until file metadata changes", async (t) => {
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-"));
  const store = new Store(dir);
  const bytes = new Uint8Array(256 * 1024).fill(42);
  const digest = await sha256Hex(bytes);
  const path = join(dir, "sha256", digest);
  store.writeBlob(digest, bytes);
  const sample = await open(path, "r");
  const reads = t.mock.method(Object.getPrototypeOf(sample), "createReadStream");
  await sample.close();
  try {
    const first = await store.openBlob(digest);
    assert.ok(first);
    await first.close();
    assert.equal(reads.mock.callCount(), 1);
    const cached = await store.openBlob(digest);
    assert.ok(cached);
    await cached.close();
    assert.equal(reads.mock.callCount(), 1, "unchanged blob is not re-read for hashing");
    const before = statSync(path);
    writeFileSync(path, new Uint8Array(bytes.length).fill(43));
    utimesSync(path, before.atime, before.mtime);
    assert.equal(await store.openBlob(digest), undefined, "ctime detects same-size corruption with restored mtime");
    assert.equal(reads.mock.callCount(), 2);
    store.writeBlob(digest, bytes);
    const repaired = await store.openBlob(digest);
    assert.ok(repaired);
    await repaired.close();
    rmSync(path);
    assert.equal(await store.openBlob(digest), undefined);
    await assert.rejects(store.openBlob("invalid"), /invalid digest/);
  } finally { reads.mock.restore(); store.close(); rmSync(dir, { recursive: true, force: true }); }
});

test("latest is reused for 300 s and requests are single-flight; yank; prefix", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] }, {
    prefix: "/api", config: { yanked: [{ source: "https://github.com/owner/any-name", tag: "v1.0.0", reason: "bad" }] },
  });
  try {
    assert.equal((await h.call("/mods")).status, 404);
    const res = await h.call("/api/mods/github.com/owner/any-name/-/releases/latest/archive");
    assert.equal(res.status, 410);
    const listed = await (await h.call("/api/mods/github.com/owner/any-name")).json() as { releases: { yanked?: string }[] };
    assert.equal(listed.releases[0].yanked, "bad");
  } finally { await h.done(); }
  const empty = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] }, {
    config: { yanked: [{ source: "https://github.com/owner/any-name", tag: "v1.0.0", reason: "" }] },
  });
  try {
    assert.equal((await empty.call(`${REPO}/-/releases/latest/archive`)).status, 410);
    assert.equal((await empty.call(`${REPO}/-/releases/v1.0.0/archive`)).status, 410);
    const listed = await (await empty.call(REPO)).json() as { releases: { yanked?: string }[] };
    assert.equal(listed.releases[0].yanked, "yanked");
  } finally { await empty.done(); }
  const h2 = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  try {
    const before = h2.gh.calls.length;
    const batch = await Promise.all([1, 2, 3].map(() => h2.call(`${REPO}/-/releases/latest/archive`)));
    assert.deepEqual(batch.map((response) => response.status), [200, 200, 200]);
    assert.equal(h2.gh.calls.filter((call) => call.url.endsWith("/releases/latest")).length, 1);
    assert.equal(h2.gh.calls.filter((call) => call.url.includes("/releases/assets/")).length, 1);
    const first = h2.gh.calls.length - before;
    await h2.call(`${REPO}/-/releases/latest/archive`);
    assert.equal(h2.gh.calls.length - before, first, "reused");
    h2.tick(301_000);
    await h2.call(`${REPO}/-/releases/latest/archive`);
    assert.ok(h2.gh.calls.length - before > first);
  } finally { await h2.done(); }
});

test("POST rejects yanked tags for known and unknown mods without resolving them", async () => {
  const first = await archive("1.0.0");
  const second = await archive("2.0.0");
  const h = await harness({ "owner/any-name": [
    { tag: "v1.0.0", id: 1, assetId: 11, zip: first },
    { tag: "v2.0.0", id: 2, assetId: 12, zip: second },
  ] }, {
    config: { yanked: [{ source: "https://github.com/owner/any-name", tag: "v2.0.0", reason: "bad" }] },
  });
  try {
    const reject = async (tag: string) => {
      const before = h.gh.calls.length;
      const response = await h.call(`${REPO}?tag=${tag}`, { method: "POST" });
      assert.equal(response.status, 410);
      assert.match((await response.json() as { error: string }).error, /yanked: bad/);
      assert.equal(h.gh.calls.length, before);
    };
    await reject("v2.0.0");
    assert.equal((await h.call(REPO)).status, 404);
    assert.equal((await h.call(`${REPO}?tag=v1.0.0`, { method: "POST" })).status, 200);
    await reject("v2.0.0");
    await reject("2.0.0");
    const listed = await (await h.call(REPO)).json() as { releases: { tag: string }[] };
    assert.deepEqual(listed.releases.map((release) => release.tag), ["v1.0.0"]);
  } finally { await h.done(); }
});

test("POST rejects a yanked mod even when already known", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  let yanked: ReturnType<typeof createProxy> | undefined;
  try {
    assert.equal((await h.call(REPO, { method: "POST" })).status, 200);
    yanked = h.open({ config: { yanked: [{ source: "https://github.com/owner/any-name", reason: "bad" }] } });
    const before = h.gh.calls.length;
    for (const suffix of ["", "?tag=v1.0.0"]) {
      const response = await yanked.handle(new Request(`${BASE}${REPO}${suffix}`, { method: "POST" }));
      assert.equal(response.status, 410);
    }
    assert.equal(h.gh.calls.length, before);
  } finally { await yanked?.close(); await h.done(); }
});

test("attestations: fetch, dedupe, upload rules, persistence", async () => {
  const zip = await archive("1.0.0");
  const sha = await sha256Hex(zip);
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] }, { config: { uploadToken: "secret" } });
  try {
    h.gh.state.attestations = [bundle(sha), bundle(sha)];
    await h.call(`${REPO}/-/releases/latest/archive`);
    const set = await (await h.call(`/attestations/sha256/${sha}`)).json() as { bundles: unknown[]; githubIds: (number | null)[]; github: { checkedAt: string } };
    assert.equal(set.bundles.length, 1);
    assert.deepEqual(set.githubIds, [null], "inline bundles carry no GitHub attestation id");
    assert.ok(set.github.checkedAt);
    h.gh.state.attestations = [bundle("0".repeat(64))];
    const mod = await (await h.call(REPO, { method: "POST" })).json() as { releases: { attestations: number }[] };
    assert.equal(mod.releases[0].attestations, 1, "mismatch fails the lookup, keeps bundles");
    const failed = await (await h.call(`/attestations/sha256/${sha}`)).json() as { github: { error?: string } };
    assert.match(failed.github.error!, /subject/);
    const post = (body: unknown, token = "secret") => h.call(`/attestations/sha256/${sha}`, {
      method: "POST", headers: { authorization: `Bearer ${token}` }, body: JSON.stringify(body) });
    assert.equal((await post(bundle(sha), "nope")).status, 401);
    assert.equal((await post([bundle(sha, "a"), bundle(sha, "b")])).status, 200);
    assert.equal((await post([bundle(sha, "c"), { bad: true }])).status, 422);
    assert.equal((await post(bundle(sha, "a"))).status, 200);
    const final = await (await h.call(`/attestations/sha256/${sha}`)).json() as { bundles: unknown[] };
    assert.equal(final.bundles.length, 3);
    assert.equal((await h.call(`/attestations/sha256/${"1".repeat(64)}`, { method: "POST", headers: { authorization: "Bearer secret" }, body: "{}" })).status, 404);
    await h.proxy.close();
    const reopened = h.open({ config: {} });
    const again = await (await reopened.handle(new Request(`${BASE}/attestations/sha256/${sha}`))).json() as { bundles: unknown[] };
    assert.equal(again.bundles.length, 3);
    assert.equal((await reopened.handle(new Request(`${BASE}/attestations/sha256/${sha}`, { method: "POST", body: "{}" }))).status, 404, "uploads disabled");
    await reopened.close();
  } finally { rmSync(h.dir, { recursive: true, force: true }); }
});

test("fresh announcements query attestations once", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  try {
    assert.equal((await h.call(REPO, { method: "POST" })).status, 200);
    assert.equal(h.gh.calls.filter(({ url }) => url.includes("/attestations/")).length, 1);
    assert.equal((await h.call(REPO, { method: "POST" })).status, 200);
    assert.equal(h.gh.calls.filter(({ url }) => url.includes("/attestations/")).length, 2);
  } finally { await h.done(); }
});

test("announcing a repository does not count an archive download", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  const original = globalThis.fetch;
  try {
    globalThis.fetch = async (input, init) => h.proxy.handle(new Request(input, init));
    assert.equal(await announceProxiedMod(BASE, modSource("https://github.com/owner/any-name")), "v1.0.0");
    const [mod] = await listKnownMods(BASE);
    assert.equal(mod.downloads, 0);
    const response = await h.call(`${REPO}/-/releases/v1.0.0/archive`);
    assert.equal(response.status, 200);
    await response.arrayBuffer();
    assert.equal((await listKnownMods(BASE))[0].downloads, 1);
  } finally { globalThis.fetch = original; await h.done(); }
});

test("attestation API pages large cached sets independently of catalog", async () => {
  const zip = await archive("1.0.0");
  const sha = await sha256Hex(zip);
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] }, { config: { uploadToken: "secret" } });
  const original = globalThis.fetch;
  try {
    await h.call(`${REPO}/-/releases/latest/archive`);
    for (let i = 0; i < 3; i++) {
      const b = bundle(sha, String(i), "https://spdx.dev/Document");
      const response = await h.call(`/attestations/sha256/${sha}`, {
        method: "POST", headers: { authorization: "Bearer secret" },
        body: JSON.stringify({ ...b, verificationMaterial: { certificate: { rawBytes: "x" }, padding: "x".repeat(750_000) } }),
      });
      assert.equal(response.status, 200);
    }
    const whole = await h.call(`/attestations/sha256/${sha}`);
    assert.ok((await whole.text()).length > 2 * 1024 * 1024);
    assert.equal((await h.call(`/attestations/sha256/${sha}?after=bad`)).status, 400);
    const first = await (await h.call(`/attestations/sha256/${sha}?after=`)).json() as { bundles: unknown[]; next: string };
    assert.equal(first.bundles.length, 1);
    assert.ok(first.next);
    globalThis.fetch = async (input, init) => h.proxy.handle(new Request(input, init));
    const [mod] = await listKnownMods(BASE);
    assert.equal(mod.sha256, sha);
  } finally { globalThis.fetch = original; await h.done(); }
});

test("refresh updates only cached repository stars and preserves counts on failure", async () => {
  const zip = await archive("1.0.0");
  const calls: { url: string; auth: string | null }[] = [];
  const gh = github({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] }, calls);
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-"));
  const logs: string[] = [];
  const proxy = createProxy({ dir, fetch: gh.fetcher, refresh: false, log: (line) => logs.push(line), env: { GITHUB_TOKEN: "tok" } });
  try {
    assert.equal((await proxy.handle(new Request(`${BASE}${REPO}`, { method: "POST" }))).status, 200);
    assert.ok(calls.some((c) => c.url.startsWith("https://objects.githubusercontent.com/")));
    for (const c of calls) assert.equal(c.auth, c.url.startsWith("https://api.github.com/") ? "Bearer tok" : null, c.url);
    calls.length = 0;
    await proxy.refresh();
    const mods = await (await proxy.handle(new Request(`${BASE}/mods`))).json() as { mods: { stars: number; url: string }[] };
    assert.equal(mods.mods[0].url, "https://github.com/owner/any-name");
    assert.equal(mods.mods[0].stars, 7);
    assert.deepEqual(calls, [{ url: "https://api.github.com/repos/owner/any-name", auth: "Bearer tok" }]);
    assert.ok(logs.some((line) => line.includes("may be exposed to anyone who can reach this unauthenticated proxy")));
    gh.state.down = true;
    await proxy.refresh();
    assert.equal(((await (await proxy.handle(new Request(`${BASE}/mods`))).json()) as { mods: { stars: number }[] }).mods[0].stars, 7);
    assert.ok(logs.some((line) => line.includes("stars github.com/owner/any-name:")));
  } finally { await proxy.close(); rmSync(dir, { recursive: true, force: true }); }
});

test("automatic refresh starts after the interval and only fetches stars", async () => {
  const zip = await archive("1.0.0");
  const h = await harness({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  let running: ReturnType<typeof createProxy> | undefined;
  let timeout: NodeJS.Timeout | undefined;
  try {
    assert.equal((await h.call(REPO, { method: "POST" })).status, 200);
    await h.proxy.close();
    h.gh.calls.length = 0;
    let notify!: () => void;
    const called = new Promise<void>((resolve) => { notify = resolve; });
    const fetcher: typeof fetch = (input, init) => { notify(); return h.gh.fetcher(input, init); };
    running = h.open({ fetch: fetcher, refresh: true, config: { refreshSeconds: 1 } });
    await new Promise<void>((resolve) => setImmediate(resolve));
    assert.deepEqual(h.gh.calls, []);
    await Promise.race([called, new Promise<never>((_, reject) => {
      timeout = setTimeout(() => reject(new Error("star refresh did not run")), 5000);
    })]);
    await running.refresh();
    assert.deepEqual(h.gh.calls.map(({ url }) => url), ["https://api.github.com/repos/owner/any-name"]);
  } finally {
    clearTimeout(timeout);
    await running?.close();
    await h.done();
  }
});

test("proxy rejects forge configuration and unsupported hosts", async () => {
  for (const requestsPerMinute of [0, -1, 1.5, "5", null])
    assert.throws(() => parseConfig({ requestsPerMinute }), /positive integer/);
  for (const trustedProxies of ["127.0.0.1", ["localhost"], ["127.0.0.1/32"], ["fe80::1%lo0"], [true], null])
    assert.throws(() => parseConfig({ trustedProxies }), /IP addresses/);
  assert.throws(() => parseConfig({ refreshSeconds: 2147484 }), /2147483/);
  assert.equal(parseConfig({ refreshSeconds: 2147483 }).refreshSeconds, 2147483);
  await assert.rejects(serveProxy({ host: "", env: {} }), /invalid --host/);
  assert.throws(() => parseConfig({ forges: {} }), /unknown config key forges/);
  assert.throws(() => parseConfig({ yanked: [{ source: "https://github.enterprise.example/owner/repo" }] }),
    /expected an HTTPS github.com repository URL/);
  const h = await harness({});
  try {
    assert.equal((await h.call("/mods/codeberg.org/owner/repo", { method: "POST" })).status, 404);
    assert.equal((await h.call("/mods/gitlab.com/owner/repo", { method: "POST" })).status, 404);
    assert.equal((await h.call("/mods/github.enterprise.example/owner/repo/-/releases/latest/archive")).status, 404);
  } finally { await h.done(); }
});

test("cached unsupported hosts are not exposed or refreshed", async () => {
  const h = await harness({});
  try {
    const db = new DatabaseSync(join(h.dir, "db.sqlite"));
    try {
      db.exec(`INSERT INTO mods (key, host, url, first_seen, last_seen)
        VALUES ('github.enterprise.example/owner/repo', 'github.enterprise.example',
          'https://github.enterprise.example/owner/repo', 'old', 'old');
        INSERT INTO releases (mod, tag, release_id, asset_id, sha256, size, manifest, first_seen)
        VALUES ('github.enterprise.example/owner/repo', 'v1.0.0', 1, 2, '${"a".repeat(64)}', 1, '{}', 'old');`);
    } finally { db.close(); }
    assert.deepEqual(await (await h.call("/mods")).json(), { mods: [] });
    assert.equal((await h.call(`/attestations/sha256/${"a".repeat(64)}`)).status, 404);
    await h.proxy.refresh();
    assert.ok(h.gh.calls.every(({ url }) => !url.includes("github.enterprise.example")));
  } finally { await h.done(); }
});

test("server streams archives without buffering and handles cancelled downloads", async (t) => {
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-"));
  const bytes = new Uint8Array(2 * 1024 * 1024).fill(42);
  const digest = await sha256Hex(bytes);
  const store = new Store(dir);
  store.writeBlob(digest, bytes);
  store.addModRelease({ key: "github.com/owner/any-name", host: "github.com", url: "https://github.com/owner/any-name" }, "now", {
    mod: "github.com/owner/any-name", tag: "v1.0.0", release_id: 1, asset_id: 11,
    sha256: digest, size: bytes.length, manifest: "{}", first_seen: "now",
  });
  store.close();
  const running = await serveProxy({ dir, port: 0, refresh: false, log: () => {} });
  const buffered = t.mock.method(Response.prototype, "arrayBuffer", () => { throw new Error("response must stream"); });
  const url = `${running.url}${REPO}/-/releases/v1.0.0/archive`;
  const sample = await open(join(dir, "sha256", digest), "r");
  const reads = t.mock.method(Object.getPrototypeOf(sample), "createReadStream");
  await sample.close();
  try {
    const paused = await running.proxy.handle(new Request(url));
    try {
      await new Promise((resolve) => setTimeout(resolve, 50));
      const stream = reads.mock.calls.at(-1)!.result;
      assert.ok(stream.bytesRead <= 256 * 1024, "paused consumer must not buffer the archive");
    } finally { await paused.body!.cancel(); }
    const response = await fetch(url);
    assert.equal(response.status, 200);
    assert.equal(response.headers.get("content-length"), String(bytes.length));
    assert.equal(await response.text(), "*".repeat(bytes.length));
    const cancelled = await fetch(url);
    const reader = cancelled.body!.getReader();
    const first = await reader.read();
    assert.ok(first.value && first.value.length < bytes.length);
    await reader.cancel();
    assert.equal((await fetch(`${running.url}/health`)).status, 200);
    const head = await fetch(url, { method: "HEAD" });
    assert.equal(head.status, 200);
    assert.equal(await head.text(), "");
    const unchanged = await fetch(url, { headers: { "if-none-match": `"sha256-${digest}"` } });
    assert.equal(unchanged.status, 304);
    assert.equal(await unchanged.text(), "");
  } finally { reads.mock.restore(); buffered.mock.restore(); await running.close(); rmSync(dir, { recursive: true, force: true }); }
});

test("server answers over HTTP and shuts down", async () => {
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-"));
  const running = await serveProxy({ dir, port: 0, refresh: false, log: () => {}, prefix: "/p" });
  try {
    assert.equal(running.url, `http://127.0.0.1:${running.port}/p`);
    const res = await fetch(`${running.url}/health`);
    assert.deepEqual(await res.json(), { status: "ok" });
    assert.equal((await fetch(`http://127.0.0.1:${running.port}/health`)).status, 404);
  } finally { await running.close(); rmSync(dir, { recursive: true, force: true }); }
});

test("server drains active requests before closing its store", async () => {
  const dir = mkdtempSync(join(tmpdir(), "tg-proxy-drain-"));
  const zip = await archive("1.0.0");
  const gh = github({ "owner/any-name": [{ tag: "v1.0.0", id: 1, assetId: 11, zip }] });
  let release!: () => void, entered!: () => void;
  const pending = new Promise<void>((resolve) => { release = resolve; });
  const started = new Promise<void>((resolve) => { entered = resolve; });
  const running = await serveProxy({ dir, port: 0, refresh: false, env: {}, log: () => {},
    fetch: async (input, init) => { entered(); await pending; return gh.fetcher(input, init); } });
  try {
    const request = fetch(`${running.url}${REPO}`, { method: "POST" });
    await started;
    let closed = false;
    const closing = running.close().then(() => { closed = true; });
    await new Promise((resolve) => setTimeout(resolve, 20));
    assert.equal(closed, false);
    release();
    assert.equal((await request).status, 200);
    await closing;
  } finally { release(); await running.close(); rmSync(dir, { recursive: true, force: true }); }
});

test("failed server bind closes the proxy store", async (t) => {
  const firstDir = mkdtempSync(join(tmpdir(), "tg-proxy-bind-first-"));
  const secondDir = mkdtempSync(join(tmpdir(), "tg-proxy-bind-second-"));
  const running = await serveProxy({ dir: firstDir, port: 0, refresh: false, env: {}, log: () => {} });
  const closed = t.mock.method(Store.prototype, "close");
  try {
    await assert.rejects(serveProxy({ dir: secondDir, port: running.port, refresh: false, env: {}, log: () => {} }), /EADDRINUSE/);
    assert.equal(closed.mock.callCount(), 1);
  } finally {
    closed.mock.restore();
    await running.close();
    rmSync(firstDir, { recursive: true, force: true });
    rmSync(secondDir, { recursive: true, force: true });
  }
});
