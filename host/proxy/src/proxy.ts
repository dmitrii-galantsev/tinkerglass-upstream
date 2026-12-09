import { timingSafeEqual } from "node:crypto";
import type { FileHandle } from "node:fs/promises";
import { Readable } from "node:stream";
import { prerelease, valid } from "semver";
import { readModRelease } from "../../core/src/mod/release.ts";
import type { ModSource } from "../../core/src/mod/source.ts";
import { parseAttestationBundle } from "../../core/src/mod-attestation.ts";
import { bundleId, canonicalJson, MAX_BUNDLE_BYTES, MAX_BUNDLES } from "./attest.ts";
import { defaultDir, parseConfig, readConfigFile, type ProxyConfig } from "./config.ts";
import { GITHUB_HOST, makeForge, type Forge, type ForgeRelease } from "./forge.ts";
import { ProxyError } from "./http.ts";
import { RateLimitError, RateLimiter } from "./rate-limit.ts";
import { sha256, Store, type ReleaseRow } from "./store.ts";

export interface ProxyOptions {
  dir?: string;
  config?: unknown;
  configFile?: string;
  prefix?: string;
  fetch?: typeof fetch;
  now?: () => number;
  env?: Record<string, string | undefined>;
  log?: (line: string) => void;
  /** run the background refresh (default); false for one-shot use */
  refresh?: boolean;
  /** per upstream request deadline */
  timeoutMs?: number;
}

export interface Proxy {
  handle(request: Request, remoteAddress?: string): Promise<Response>;
  refresh(): Promise<void>;
  close(): Promise<void>;
  readonly dir: string;
}

const LATEST_REUSE_MS = 300_000;
const SEGMENT = /^[A-Za-z0-9_][A-Za-z0-9._-]{0,99}$/;
const DIGEST = /^[0-9a-f]{64}$/;

interface Ref { host: string; path: string; key: string; url: string; forge: Forge; source: ModSource; }

const stripV = (tag: string) => tag.replace(/^v/, "");

function checkTag(tag: string): string {
  if (tag === "latest") return tag;
  if (tag.length > 64 || !/^v?\d/.test(tag) || !valid(stripV(tag)) || prerelease(stripV(tag)))
    throw new ProxyError(400, "invalid release tag");
  return tag;
}

function jsonResponse(status: number, body: unknown, headers: Record<string, string> = {}): Response {
  return new Response(JSON.stringify(body), {
    status, headers: { "content-type": "application/json", "cache-control": "no-store", ...headers },
  });
}

async function readLimited(request: Request, max: number): Promise<Uint8Array> {
  const length = request.headers.get("content-length");
  if (length && /^\d+$/.test(length) && Number(length) > max) throw new ProxyError(413, "request body too large");
  if (!request.body) return new Uint8Array();
  const reader = request.body.getReader();
  const chunks: Uint8Array[] = [];
  let size = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    size += value.length;
    if (size > max) { await reader.cancel(); throw new ProxyError(413, "request body too large"); }
    chunks.push(value);
  }
  return Buffer.concat(chunks);
}

export function createProxy(options: ProxyOptions = {}): Proxy {
  const env = options.env ?? process.env;
  const now = options.now ?? Date.now;
  const iso = () => new Date(now()).toISOString();
  const log = options.log ?? ((line: string) => process.stderr.write(`${line}\n`));
  const config: ProxyConfig = parseConfig(
    options.config ?? (options.configFile ? readConfigFile(options.configFile) : undefined), env);
  const rateLimiter = new RateLimiter(config.requestsPerMinute, config.trustedProxies, now);
  const prefix = (options.prefix ?? "").replace(/\/+$/, "");
  if (prefix && !/^\/[^?#]*$/.test(prefix)) throw new Error("--prefix must be an absolute path");
  const dir = options.dir ?? defaultDir(env);
  const store = new Store(dir);
  const master = new AbortController();
  const forge = makeForge({ fetch: options.fetch ?? fetch, signal: master.signal, timeoutMs: options.timeoutMs ?? 60_000, env });
  if (env.TG_PROXY_TOKEN_GITHUB_COM || env.GITHUB_TOKEN)
    log("warning: forge tokens configured; releases they can read may be exposed to anyone who can reach this unauthenticated proxy");
  const flights = new Map<string, Promise<unknown>>();
  const latestChecked = new Map<string, number>();
  let closed = false;

  function flight<T>(key: string, run: () => Promise<T>): Promise<T> {
    const running = flights.get(key);
    if (running) return running as Promise<T>;
    const promise = run().finally(() => flights.delete(key));
    flights.set(key, promise);
    return promise;
  }

  const yankReason = (url: string, tag?: string): string | undefined => {
    for (const y of config.yanked)
      if (y.source === url && (y.tag === undefined || (tag !== undefined && stripV(y.tag) === stripV(tag))))
        return y.reason ?? "yanked";
    return undefined;
  };

  function makeRef(host: string, segments: string[]): Ref {
    if (host !== GITHUB_HOST) throw new ProxyError(404, `unsupported host ${host}`);
    if (segments.length < 2) throw new ProxyError(400, "expected owner and repository");
    if (segments.length > 2) throw new ProxyError(400, `${host} has no nested owners`);
    if (!segments.every((s) => SEGMENT.test(s) && !s.includes(".."))) throw new ProxyError(400, "invalid repository path");
    const path = segments.join("/").toLowerCase();
    return {
      host, path, key: `${host}/${path}`, url: `https://${host}/${path}`, forge,
      source: { owner: path.slice(0, path.lastIndexOf("/")), repo: path.slice(path.lastIndexOf("/") + 1), url: `https://${host}/${path}` },
    };
  }

  function pinned(row: ReleaseRow, fr: ForgeRelease) {
    if (row.release_id !== fr.releaseId || row.asset_id !== fr.assetId ||
        (fr.size !== undefined && fr.size !== row.size) || (fr.sha256 !== undefined && fr.sha256 !== row.sha256))
      throw new ProxyError(502, "release changed upstream");
  }

  async function download(ref: Ref, fr: ForgeRelease): Promise<Uint8Array> {
    const res = await ref.forge.get(fr.download, "application/octet-stream", config.maxArchiveBytes, 413);
    if (res.status !== 200) throw new ProxyError(502, "forge could not provide the archive", res.status >= 500);
    return res.body;
  }

  async function lookup(ref: Ref, digest: string): Promise<void> {
    await flight(`a:${digest}`, async () => {
      try {
        const found = (await ref.forge.attestations(ref.path, digest)).map((b) => ({ bundle: parseAttestationBundle(b.bundle, digest), githubId: b.githubId }));
        const items = new Map<string, string>();
        for (const { bundle } of found) items.set(bundleId(bundle), canonicalJson(bundle));
        const known = new Set(store.bundleIds(digest));
        const fresh = [...items].filter(([id]) => !known.has(id)).map(([id, text]) => ({ id, text }));
        if (known.size + fresh.length > MAX_BUNDLES) throw new ProxyError(413, "too many attestations");
        if (fresh.length) store.addBundles(digest, fresh);
        for (const { bundle, githubId } of found) if (githubId !== undefined) store.setGithubId(digest, bundleId(bundle), githubId);
        store.setCheck(digest, iso(), null);
      } catch (error) {
        const message = error instanceof Error ? error.message : String(error);
        log(`attestations ${ref.key} ${digest}: ${message}`);
        store.setCheck(digest, iso(), message);
      }
    });
  }

  async function resolve(ref: Ref, tag: string, force: boolean, beforeUpstream: () => void): Promise<ReleaseRow> {
    const mod = store.mod(ref.key);
    const cached = tag === "latest" ? (mod?.latest ? store.release(ref.key, mod.latest) : undefined) : store.release(ref.key, tag);
    if (cached && !force) {
      if (tag !== "latest") return cached;
      const at = latestChecked.get(ref.key);
      if (at !== undefined && now() - at < LATEST_REUSE_MS) return cached;
    }
    beforeUpstream();
    return flight(`r:${ref.key}:${tag}:${force}`, async () => {
      let fr: ForgeRelease;
      try { fr = await ref.forge.release(ref.path, tag === "latest" ? undefined : tag); }
      catch (error) {
        if (cached && error instanceof ProxyError && error.transient) {
          log(`forge ${ref.host} unavailable, serving cached ${ref.key}@${cached.tag}: ${error.message}`);
          return cached;
        }
        throw error;
      }
      if (tag !== "latest" && fr.tag !== tag) throw new ProxyError(502, "forge returned a different tag");
      try { checkTag(fr.tag); } catch { throw new ProxyError(422, "release tag is not a stable SemVer version"); }
      if (fr.size !== undefined && fr.size > config.maxArchiveBytes) throw new ProxyError(413, "archive exceeds size limit");
      const existing = store.release(ref.key, fr.tag);
      let row: ReleaseRow;
      let fresh = false;
      if (existing) {
        pinned(existing, fr);
        if (fr.sha256 === undefined) {
          const bytes = await download(ref, fr);
          if (bytes.length !== existing.size || sha256(bytes) !== existing.sha256)
            throw new ProxyError(502, "release changed upstream");
        }
        row = existing;
      } else {
        const bytes = await download(ref, fr);
        if (fr.size !== undefined && bytes.length !== fr.size) throw new ProxyError(502, "archive size differs from the forge's");
        const digest = sha256(bytes);
        if (fr.sha256 !== undefined && digest !== fr.sha256) throw new ProxyError(502, "archive digest differs from the forge's");
        let manifest;
        try { manifest = (await readModRelease(bytes, fr.tag)).meta.manifest; }
        catch (error) { throw new ProxyError(422, `not a valid mod release: ${error instanceof Error ? error.message : error}`); }
        store.writeBlob(digest, bytes);
        row = {
          mod: ref.key, tag: fr.tag, release_id: fr.releaseId, asset_id: fr.assetId, sha256: digest, size: bytes.length,
          manifest: JSON.stringify(manifest), first_seen: iso(), downloads: 0,
        };
        fresh = store.addModRelease({ key: ref.key, host: ref.host, url: ref.url }, iso(), row);
        if (fresh) log(`cached ${ref.key}@${fr.tag} ${digest}`);
        else {
          const concurrent = store.release(ref.key, fr.tag);
          if (!concurrent) throw new Error("concurrent release disappeared");
          pinned(concurrent, fr);
          if (concurrent.size !== bytes.length || concurrent.sha256 !== digest)
            throw new ProxyError(502, "release changed upstream");
          row = concurrent;
        }
      }
      store.touchMod({ key: ref.key, host: ref.host, url: ref.url }, iso(), tag === "latest" ? fr.tag : undefined);
      if (tag === "latest") { store.setLatest(ref.key, fr.tag, iso()); latestChecked.set(ref.key, now()); }
      if (fresh && !force && !store.check(row.sha256)) await lookup(ref, row.sha256);
      return row;
    });
  }

  async function ensureBlob(ref: Ref, row: ReleaseRow, beforeUpstream: () => void): Promise<FileHandle> {
    const file = await store.openBlob(row.sha256);
    if (file) return file;
    beforeUpstream();
    await flight(`b:${row.sha256}`, async () => {
      log(`blob ${row.sha256} missing or corrupt; downloading ${ref.key}@${row.tag} again`);
      const fr = await ref.forge.release(ref.path, row.tag);
      if (fr.tag !== row.tag) throw new ProxyError(502, "forge returned a different tag");
      pinned(row, fr);
      const fresh = await download(ref, fr);
      if (sha256(fresh) !== row.sha256 || fresh.length !== row.size) throw new ProxyError(502, "release changed upstream");
      store.writeBlob(row.sha256, fresh);
    });
    const repaired = await store.openBlob(row.sha256);
    if (!repaired) throw new Error(`blob ${row.sha256} missing or corrupt after repair`);
    return repaired;
  }

  function view(key: string) {
    const mod = store.mod(key);
    if (!mod) return undefined;
    const modYank = yankReason(mod.url);
    return {
      url: mod.url, firstSeen: mod.first_seen, lastSeen: mod.last_seen, downloads: mod.downloads,
      stars: mod.stars,
      ...(mod.latest ? { latest: mod.latest } : {}),
      ...(modYank ? { yanked: modYank } : {}),
      releases: store.releases(key).map((r) => {
        const y = yankReason(mod.url, r.tag);
        return {
          tag: r.tag, releaseId: r.release_id, assetId: r.asset_id, sha256: r.sha256, size: r.size,
          manifest: JSON.parse(r.manifest) as unknown, firstSeen: r.first_seen, downloads: r.downloads,
          attestations: store.bundleCount(r.sha256), ...(y ? { yanked: y } : {}),
        };
      }),
    };
  }

  function attestationSet(digest: string, after?: string) {
    const check = store.check(digest);
    const ids = store.bundleIds(digest).filter((id) => after === undefined || id > after);
    const selected = after === undefined ? ids : ids.slice(0, 1);
    return {
      sha256: digest,
      bundles: selected.map((id) => store.readBundle(id)).filter((b) => b !== undefined),
      githubIds: selected.filter((id) => store.readBundle(id) !== undefined).map((id) => store.bundleGithubId(digest, id)),
      github: check ? { checkedAt: check.checked_at, ...(check.error ? { error: check.error } : {}) } : null,
      ...(after !== undefined ? { next: ids.length > 1 ? selected[0] : null } : {}),
    };
  }

  const bearer = (request: Request) => {
    const m = /^Bearer (.+)$/.exec(request.headers.get("authorization") ?? "");
    const given = Buffer.from(m?.[1] ?? "");
    const wanted = Buffer.from(config.uploadToken ?? "");
    return given.length === wanted.length && timingSafeEqual(given, wanted);
  };

  function allow(request: Request, methods: string[]) {
    if (!methods.includes(request.method)) throw new ProxyError(405, "method not allowed");
  }

  async function archive(request: Request, ref: Ref, tag: string, beforeUpstream: () => void): Promise<Response> {
    allow(request, ["GET", "HEAD"]);
    checkTag(tag);
    const early = tag !== "latest" ? yankReason(ref.url, tag) : yankReason(ref.url);
    if (early) throw new ProxyError(410, `yanked: ${early}`);
    const row = await resolve(ref, tag, false, beforeUpstream);
    const yank = yankReason(ref.url, row.tag);
    if (yank) throw new ProxyError(410, `yanked: ${yank}`);
    if (row.size > config.maxArchiveBytes) throw new ProxyError(413, "archive exceeds size limit");
    const file = await ensureBlob(ref, row, beforeUpstream);
    let streaming = false;
    try {
      const etag = `"sha256-${row.sha256}"`;
      const headers: Record<string, string> = {
        "content-type": "application/zip", etag, "x-mod-tag": row.tag, "x-mod-sha256": row.sha256,
        "x-mod-release-id": String(row.release_id), "x-mod-asset-id": String(row.asset_id),
        "cache-control": "no-cache",
      };
      const match = request.headers.get("if-none-match");
      if (match && match.split(",").some((t) => { const v = t.trim().replace(/^W\//, ""); return v === "*" || v === etag; }))
        return new Response(null, { status: 304, headers });
      headers["content-length"] = String(row.size);
      if (request.method === "HEAD") return new Response(null, { status: 200, headers });
      store.countDownload(ref.key, row.tag, iso());
      const stream = file.createReadStream({ start: 0 });
      const body = Readable.toWeb(stream, {
        strategy: { highWaterMark: stream.readableHighWaterMark, size: (chunk: Uint8Array) => chunk.byteLength },
      }) as ReadableStream<Uint8Array<ArrayBuffer>>;
      const response = new Response(body, { status: 200, headers });
      streaming = true;
      return response;
    } finally { if (!streaming) await file.close(); }
  }

  async function modRoute(request: Request, url: URL, segments: string[], beforeUpstream: () => void): Promise<Response> {
    const host = segments[0]?.toLowerCase();
    const rest = segments.slice(1);
    const dash = rest.indexOf("-");
    if (dash >= 0) {
      const tail = rest.slice(dash + 1);
      if (!(tail.length === 3 && tail[0] === "releases" && tail[2] === "archive")) throw new ProxyError(404, "not found");
      return archive(request, makeRef(host, rest.slice(0, dash)), tail[1], beforeUpstream);
    }
    const ref = makeRef(host, rest);
    if (request.method === "GET") {
      const v = view(ref.key);
      if (!v) throw new ProxyError(404, "mod not found");
      return jsonResponse(200, v);
    }
    allow(request, ["POST"]);
    const tag = checkTag(url.searchParams.get("tag") ?? "latest");
    const early = yankReason(ref.url, tag === "latest" ? undefined : tag);
    if (early) throw new ProxyError(410, `yanked: ${early}`);
    beforeUpstream();
    const row = await resolve(ref, tag, true, beforeUpstream);
    await lookup(ref, row.sha256);
    return jsonResponse(200, view(ref.key));
  }

  async function attestationRoute(request: Request, segments: string[]): Promise<Response> {
    if (segments.length !== 3 || segments[1] !== "sha256") throw new ProxyError(404, "not found");
    const digest = segments[2];
    if (!DIGEST.test(digest)) throw new ProxyError(400, "invalid digest");
    allow(request, ["GET", "POST"]);
    const owners = store.releasesByDigest(digest, GITHUB_HOST);
    if (request.method === "GET") {
      if (!owners.length) throw new ProxyError(404, "digest not found");
      const params = new URL(request.url).searchParams;
      const after = params.has("after") ? params.get("after")! : undefined;
      if (after !== undefined && after !== "" && !DIGEST.test(after)) throw new ProxyError(400, "invalid attestation cursor");
      return jsonResponse(200, attestationSet(digest, after));
    }
    if (!config.uploadToken) throw new ProxyError(404, "uploads are disabled");
    if (!bearer(request)) throw new ProxyError(401, "invalid upload token");
    if (!owners.length) throw new ProxyError(404, "digest not found");
    if (owners.every((o) => yankReason(o.url, o.tag))) throw new ProxyError(410, "release yanked");
    let body: unknown;
    try { body = JSON.parse(new TextDecoder().decode(await readLimited(request, MAX_BUNDLE_BYTES))); }
    catch (error) { if (error instanceof ProxyError) throw error; throw new ProxyError(400, "body is not JSON"); }
    const list = Array.isArray(body) ? body : [body];
    if (!list.length) throw new ProxyError(400, "no bundles");
    const items = new Map<string, string>();
    try { for (const b of list) { parseAttestationBundle(b, digest); items.set(bundleId(b), canonicalJson(b)); } }
    catch (error) { throw new ProxyError(422, error instanceof Error ? error.message : "invalid bundle"); }
    const known = new Set(store.bundleIds(digest));
    const fresh = [...items].filter(([id]) => !known.has(id)).map(([id, text]) => ({ id, text }));
    if (known.size + fresh.length > MAX_BUNDLES) throw new ProxyError(413, "too many attestations");
    if (fresh.length) store.addBundles(digest, fresh);
    return jsonResponse(200, attestationSet(digest));
  }

  async function route(request: Request, beforeUpstream: () => void): Promise<Response> {
    const url = new URL(request.url);
    let pathname = url.pathname;
    if (prefix) {
      if (pathname !== prefix && !pathname.startsWith(`${prefix}/`)) throw new ProxyError(404, "not found");
      pathname = pathname.slice(prefix.length) || "/";
    }
    if (request.method === "OPTIONS") return new Response(null, { status: 204 });
    const raw = pathname.replace(/^\//, "").replace(/\/$/, "");
    const segments = raw === "" ? [] : raw.split("/").map((s) => {
      let decoded: string;
      try { decoded = decodeURIComponent(s); } catch { throw new ProxyError(400, "bad percent-encoding"); }
      if (decoded.includes("/") || decoded === "") throw new ProxyError(400, "invalid path segment");
      return decoded;
    });
    switch (segments[0]) {
      case "health":
        if (segments.length !== 1) break;
        allow(request, ["GET", "HEAD"]);
        return jsonResponse(200, { status: "ok" });
      case "mods":
        if (segments.length === 1) {
          allow(request, ["GET"]);
          const mods = store.mods().filter((m) => m.host === GITHUB_HOST).map((m) => view(m.key)!);
          mods.sort((a, b) => b.downloads - a.downloads || (a.url < b.url ? -1 : a.url > b.url ? 1 : 0));
          return jsonResponse(200, { mods });
        }
        return modRoute(request, url, segments.slice(1), beforeUpstream);
      case "attestations":
        return attestationRoute(request, segments);
    }
    throw new ProxyError(404, "not found");
  }

  const CORS = {
    "access-control-allow-origin": "*",
    "access-control-allow-methods": "GET, HEAD, POST, OPTIONS",
    "access-control-allow-headers": "accept, content-type, authorization",
    "access-control-expose-headers": "content-length, etag, x-mod-tag, x-mod-sha256, x-mod-release-id, x-mod-asset-id, retry-after",
  };

  async function handle(request: Request, remoteAddress?: string): Promise<Response> {
    let response: Response;
    try {
      const beforeUpstream = remoteAddress === undefined ? () => {} : rateLimiter.forRequest(request, remoteAddress);
      response = await route(request, beforeUpstream);
    }
    catch (error) {
      if (error instanceof ProxyError)
        response = jsonResponse(error.status, { error: error.message },
          error instanceof RateLimitError ? { "retry-after": String(error.retryAfter) } : {});
      else {
        log(`internal error: ${error instanceof Error ? error.message : String(error)}`);
        response = jsonResponse(500, { error: "internal error" });
      }
    }
    for (const [k, v] of Object.entries(CORS)) response.headers.set(k, v);
    log(`${request.method} ${new URL(request.url).pathname} ${response.status}`);
    return response;
  }

  async function pool<T>(items: T[], run: (item: T) => Promise<void>, size = 4) {
    const queue = [...items];
    await Promise.all(Array.from({ length: Math.min(size, queue.length) }, async () => {
      for (let item = queue.shift(); item !== undefined && !closed; item = queue.shift()) await run(item);
    }));
  }

  async function refreshOnce(): Promise<void> {
    await pool(store.mods().filter((m) => m.host === GITHUB_HOST), async (m) => {
      try {
        const ref = makeRef(m.host, m.key.slice(m.host.length + 1).split("/"));
        store.setStars(m.key, await ref.forge.stars(ref.path));
      } catch (error) { log(`stars ${m.key}: ${error instanceof Error ? error.message : error}`); }
    });
  }

  let refreshing: Promise<void> | undefined;
  let timer: NodeJS.Timeout | undefined;
  const refresh = (): Promise<void> => {
    if (closed) return Promise.resolve();
    refreshing ??= refreshOnce().catch((error) => log(`refresh failed: ${error instanceof Error ? error.message : error}`))
      .finally(() => { refreshing = undefined; });
    return refreshing;
  };
  const schedule = () => {
    if (closed || config.refreshSeconds <= 0) return;
    timer = setTimeout(() => void refresh().then(schedule), config.refreshSeconds * 1000);
    timer.unref();
  };
  if (options.refresh !== false) schedule();

  return {
    dir, handle, refresh,
    async close() {
      if (closed) return;
      closed = true;
      clearTimeout(timer);
      master.abort();
      await refreshing;
      await Promise.allSettled([...flights.values()]);
      store.close();
    },
  };
}
