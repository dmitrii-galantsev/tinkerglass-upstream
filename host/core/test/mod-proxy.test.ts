import assert from "node:assert/strict";
import { test } from "node:test";
import { downloadProxiedMod, listKnownMods, modProxyUrl } from "../src/mod-proxy.ts";
import { modReleaseUrl, modSource } from "../src/mod/source.ts";

test("proxy catalog exposes the latest release metadata and rejects malformed details", async () => {
  const original = globalThis.fetch;
  const manifest = {
    schema: 3, id: "alpha", name: "Alpha", summary: "A useful mod", version: "1.2.0",
    sdk: "^1.0.0", platforms: { zv902: "*" }, build: { preload: { src: ["main.c"] } },
    description: "More details", authors: ["Ada"], license: "MIT",
    platforms: { zv902: "1.0.1600" },
    capabilities: ["Controls a setting"], requires: { beta: ">=1.0.0" },
  };
  const listing = (latestManifest: object) => ({
    mods: [{
      url: "https://github.com/owner/example", stars: 4, downloads: 12, latest: "v1.2.0",
      releases: [{ tag: "v1.0.0", sha256: "a".repeat(64), manifest: { ...manifest, version: "1.0.0" } },
        { tag: "v1.2.0", sha256: "b".repeat(64), manifest: latestManifest }],
    }],
  });
  const requests: string[] = [];
  const mockListing = (body: unknown) => {
    globalThis.fetch = async (input) => {
      const url = String(input);
      requests.push(url);
      if (url.endsWith("/mods")) return Response.json(body);
      throw new Error(`unexpected catalog request: ${url}`);
    };
  };
  try {
    mockListing(listing(manifest));
    const [mod] = await listKnownMods("https://proxy.example");
    assert.equal(mod.version, "1.2.0");
    assert.equal(mod.tag, "v1.2.0");
    assert.equal(mod.downloads, 12);
    assert.equal(modReleaseUrl(mod.source, mod.tag), "https://github.com/owner/example/releases/tag/v1.2.0");
    assert.equal(modReleaseUrl(mod.source, "v1.2.0+build"), "https://github.com/owner/example/releases/tag/v1.2.0%2Bbuild");
    assert.deepEqual(mod.manifest, manifest);
    assert.deepEqual(requests, ["https://proxy.example/mods"]);
    requests.length = 0;
    const versions = await listKnownMods("https://proxy.example", true);
    assert.deepEqual(versions.map(({ tag, version }) => [tag, version]), [["v1.0.0", "1.0.0"], ["v1.2.0", "1.2.0"]]);
    assert.deepEqual(requests, ["https://proxy.example/mods"]);
    const item = listing(manifest).mods[0];
    mockListing({ mods: [{ ...item, releases: [item.releases[0], item.releases[0]] }] });
    await assert.rejects(listKnownMods("https://proxy.example", true), /duplicate mod proxy release tag/);
    for (const downloads of [-1, 1.5, Number.MAX_SAFE_INTEGER + 1, null, "12", undefined]) {
      mockListing({ mods: [{ ...item, downloads }] });
      await assert.rejects(listKnownMods("https://proxy.example"), /invalid mod proxy listing entry/);
    }
    mockListing({ mods: [{ ...item, downloads: 0, stars: null }] });
    const [unpopular] = await listKnownMods("https://proxy.example");
    assert.equal(unpopular.downloads, 0);
    assert.equal(unpopular.stars, null);
    mockListing({ mods: [{ ...item, url: "https://github.enterprise.example/owner/example" }] });
    const [enterprise] = await listKnownMods("https://proxy.example");
    assert.equal(modReleaseUrl(enterprise.source, enterprise.tag), "https://github.enterprise.example/owner/example/releases/tag/v1.2.0");
    mockListing({ mods: [{ ...item, url: "https://github.enterprise.example/group/owner/example" }] });
    await assert.rejects(listKnownMods("https://proxy.example"), /invalid mod proxy source/);
    mockListing({ mods: [{ ...item, latest: "v1/escape", releases: [{ tag: "v1/escape", manifest }] }] });
    await assert.rejects(listKnownMods("https://proxy.example"), /invalid mod proxy release listing/);
    mockListing(listing({ ...manifest, authors: "Ada" }));
    await assert.rejects(listKnownMods("https://proxy.example"), /authors must be array/);
    for (const platforms of [undefined, {}, { zv902: 1 }]) {
      mockListing(listing({ ...manifest, platforms }));
      await assert.rejects(listKnownMods("https://proxy.example"), /platforms/);
    }
    mockListing(listing({ ...manifest, authors: [{ name: "Ada", github: "https://github.com/ada" }], maturity: "beta" }));
    assert.deepEqual((await listKnownMods("https://proxy.example"))[0].manifest.authors, [{ name: "Ada", github: "https://github.com/ada" }]);
  } finally { globalThis.fetch = original; }
});

test("proxy client rejects invalid listing and untrusted release identity", async () => {
  const original = globalThis.fetch;
  const source = modSource("https://github.enterprise.example/owner/tinkerglass-mod-alpha");
  try {
    globalThis.fetch = async () => {
      return Response.json({ mods: [{ url: "https://evil.example/other", releases: [], stars: null }] });
    };
    await assert.rejects(listKnownMods("https://proxy.example/prefix"), /invalid mod proxy/);
    const calls: string[] = [];
    const archive = (tag: string) => new Response(new Uint8Array([0]), { headers: {
      "x-mod-tag": tag, "x-mod-sha256": "0".repeat(64),
      "x-mod-release-id": "1", "x-mod-asset-id": "2",
    } });
    globalThis.fetch = async (input) => {
      calls.push(String(input));
      return archive("v1.0.0");
    };
    await assert.rejects(downloadProxiedMod("https://proxy.example/prefix", source, "v2.0.0"), /different release tag/);
    assert.equal(calls[0], "https://proxy.example/prefix/mods/github.enterprise.example/owner/tinkerglass-mod-alpha/-/releases/v2.0.0/archive");
    globalThis.fetch = async (input) => {
      calls.push(String(input));
      return archive("v1.0.0");
    };
    calls.length = 0;
    await assert.rejects(downloadProxiedMod("https://proxy.example/prefix", source, "v1.0.0"), /invalid mod archive|zip|digest mismatch/);
    assert.equal(calls[0], "https://proxy.example/prefix/mods/github.enterprise.example/owner/tinkerglass-mod-alpha/-/releases/v1.0.0/archive");
    assert.equal(calls.length, 1, "archive identity comes with archive response");
    globalThis.fetch = async () => new Response(new Uint8Array([0]), {
      headers: { "x-mod-tag": "v1.0.0", "x-mod-sha256": "0".repeat(64), "x-mod-release-id": "0", "x-mod-asset-id": "2" },
    });
    await assert.rejects(downloadProxiedMod("https://proxy.example", source, "v1.0.0"), /invalid release identity/);
    assert.throws(() => modProxyUrl("https://user:secret@proxy.example/"), /without credentials/);
  } finally { globalThis.fetch = original; }
});
