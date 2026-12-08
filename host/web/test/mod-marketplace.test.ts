import assert from "node:assert/strict";
import { test } from "node:test";
import { sha256Hex } from "../../core/src/bundle.ts";
import { device } from "../../core/src/contract.ts";
import { writeModRelease, type ModReleaseMeta } from "../../core/src/mod/release.ts";
import { modSource } from "../../core/src/mod/source.ts";
import { addBrowserRepository, downloadBrowserMod, downloadSelectedMod, listKnownMods, proxyUrl } from "../src/lib/mod-proxy.ts";

test("marketplace defaults to the hosted proxy regardless of site origin", () => {
  const location = Object.getOwnPropertyDescriptor(globalThis, "location");
  Object.defineProperty(globalThis, "location", { configurable: true, value: new URL("https://site.example") });
  try { assert.equal(proxyUrl(), "https://api.tinkerglass.org"); }
  finally {
    if (location) Object.defineProperty(globalThis, "location", location);
    else Reflect.deleteProperty(globalThis, "location");
  }
});

test("marketplace UI errors hide transport terminology and preserve failure details", async () => {
  const fetch = globalThis.fetch;
  const location = Object.getOwnPropertyDescriptor(globalThis, "location");
  Object.defineProperty(globalThis, "location", { configurable: true, value: new URL("https://tinkerglass.example") });
  const source = modSource("https://github.com/owner/example");
  try {
    globalThis.fetch = async () => { throw new TypeError("fetch failed"); };
    await assert.rejects(listKnownMods(), /cannot reach the marketplace/);
    await assert.rejects(downloadBrowserMod(source), /cannot reach the marketplace/);

    globalThis.fetch = async () => Response.json({ error: "mod not seen by this proxy" }, { status: 404 });
    await assert.rejects(downloadBrowserMod(source), /marketplace: mod not seen by this marketplace/);

    globalThis.fetch = async () => Response.json({ error: "release changed upstream; refusing" }, { status: 502 });
    await assert.rejects(downloadBrowserMod(source), /marketplace: release changed upstream; refusing/);

    globalThis.fetch = async () => Response.json({
      error: `${source.url} is not a tinkerglass mod repository: add the "tinkerglass-mod" topic in the GitHub repository's About settings.`,
    }, { status: 422 });
    await assert.rejects(addBrowserRepository(source.url, []),
      /marketplace: https:\/\/github.com\/owner\/example is not a tinkerglass mod repository: add the "tinkerglass-mod" topic/);
    globalThis.fetch = async () => Response.json({
      error: "rate limit exceeded: 5 upstream requests per minute per IP; retry in 42 seconds",
    }, { status: 429, headers: { "retry-after": "42" } });
    await assert.rejects(addBrowserRepository(source.url, []), /marketplace: rate limit exceeded: .*retry in 42 seconds/);
  } finally {
    globalThis.fetch = fetch;
    if (location) Object.defineProperty(globalThis, "location", location);
    else Reflect.deleteProperty(globalThis, "location");
  }
});

test("add one repository announces without downloading; preview verifies the selected archive", async () => {
  const fetch = globalThis.fetch;
  const location = Object.getOwnPropertyDescriptor(globalThis, "location");
  Object.defineProperty(globalThis, "location", { configurable: true, value: new URL("https://tinkerglass.example") });
  const source = "https://github.com/owner/example";
  const data = new TextEncoder().encode("library");
  const path = "mods/alpha/alpha.so";
  const meta: ModReleaseMeta = {
    schema: 1, sdk: device.sdk,
    manifest: { schema: 3, id: "alpha", name: "Alpha", summary: "Example", version: "1.0.0",
      platforms: { zv902: "1.0.1600" },
      sdk: "^1.0.0", build: { preload: { src: ["main.c"] } } },
    files: [{ path, size: data.length, sha256: await sha256Hex(data), mode: "0644", label: "lib" }],
  };
  const archive = writeModRelease(meta, new Map([[path, data]]));
  let requests = 0;
  try {
    const sha = await sha256Hex(archive);
    const info = { url: source, latest: "v1.0.0", releases: [{ tag: "v1.0.0", sha256: sha, releaseId: 1, assetId: 2 }] };
    globalThis.fetch = async (input, init) => {
      if (!String(input).endsWith("/archive")) {
        assert.equal(init?.method, "POST");
        return Response.json(info);
      }
      requests++;
      return new Response(archive, { headers: {
        "x-mod-tag": "v1.0.0", "x-mod-sha256": sha, "x-mod-release-id": "1", "x-mod-asset-id": "2",
      } });
    };
    await assert.rejects(addBrowserRepository(`${source} ${source}`, []), /one repository URL at a time/);
    await assert.rejects(addBrowserRepository("javascript:alert(1)", []), /expected an HTTPS/);
    await assert.rejects(addBrowserRepository("https://github.com/OWNER/Example.git", [source]), /already selected/);
    assert.equal(requests, 0);
    assert.deepEqual(await addBrowserRepository("https://github.com/OWNER/Example.git", []), { url: source, tag: "v1.0.0" });
    assert.equal(requests, 0);
    const calls: string[] = [];
    const previousFetch = globalThis.fetch;
    globalThis.fetch = (input, init) => { calls.push(String(input)); return previousFetch(input, init); };
    const selected = await downloadSelectedMod(modSource(source), { [source]: "v1.0.0" }, true);
    assert.equal(selected.tag, "v1.0.0");
    assert.match(calls[0], /\/releases\/v1\.0\.0\/archive$/);
    assert.throws(() => downloadSelectedMod(modSource(source), {}), /Select a version/);
    globalThis.fetch = async (input) => String(input).endsWith("/archive")
      ? new Response(new Uint8Array([0]), { headers: {
        "x-mod-tag": "v1.0.0", "x-mod-sha256": "0".repeat(64), "x-mod-release-id": "1", "x-mod-asset-id": "2",
      } })
      : Response.json(info);
    await assert.rejects(downloadSelectedMod(modSource(source), { [source]: "v1.0.0" }), /digest mismatch/);
    globalThis.fetch = async () => Response.json({ ...info, url: "https://github.com/other/example" });
    await assert.rejects(addBrowserRepository(source, []), /invalid marketplace announcement/);
    globalThis.fetch = async () => Response.json({ ...info, releases: [{ ...info.releases[0], yanked: "unsafe" }] });
    await assert.rejects(addBrowserRepository(source, []), /marketplace: yanked: unsafe/);
  } finally {
    globalThis.fetch = fetch;
    if (location) Object.defineProperty(globalThis, "location", location);
    else Reflect.deleteProperty(globalThis, "location");
  }
});
