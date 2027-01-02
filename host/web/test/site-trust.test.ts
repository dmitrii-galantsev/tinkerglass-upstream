// A site with mods of its own (tools/site): its builds count as trusted by their digest, and its files answer as the mod
// proxy does, by the rules of tools/site/nginx.conf.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { sha256Hex } from "../../core/src/bundle.ts";
import { downloadProxiedMod, fetchProxiedAttestations, listKnownMods } from "../../core/src/mod/proxy.ts";
import { writeModRelease, type ModReleaseMeta } from "../../core/src/mod/release.ts";
import { modSource } from "../../core/src/mod/source.ts";
import { isTrusted, trustReason } from "../../core/src/mod/trust.ts";
import { marketFiles } from "../../../tools/site/market.ts";
import { claimedTrust } from "../src/lib/site-trust.ts";

const source = modSource("https://github.com/owner/example");

test("a digest the site was built with is trusted, and no other", () => {
  const mod = { source, tag: "v1.0.0", sha256: "a".repeat(64), attestations: [] };
  const trust = claimedTrust(mod, new Set([mod.sha256]));
  assert.equal(isTrusted(trust), true);
  assert.match(trustReason(trust), /published by this site/);
  assert.equal(isTrusted(claimedTrust({ ...mod, sha256: "b".repeat(64) }, new Set([mod.sha256]))), false);
  assert.equal(isTrusted(claimedTrust(mod)), false, "a build without digests of its own");
});

test("the market's files serve a listing, an archive and a picture", async () => {
  const so = new TextEncoder().encode("module"), picture = Uint8Array.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  const meta = { schema: 1, sdk: "1.0.0", manifest: {
    schema: 3, id: "example", name: "Example", summary: "Example", version: "1.0.0+tg.1", sdk: "^1.0.0", platforms: { zv902: "1.0.1600" },
    build: { preload: { src: ["example.c"] } }, images: ["home.png"],
  }, files: [{ path: "mods/example/example.so", mode: "0644", label: "lib", size: so.length, sha256: await sha256Hex(so) }] } as unknown as ModReleaseMeta;
  const archive = writeModRelease(meta, new Map([["mods/example/example.so", so]]), new Map(), new Map([["home.png", picture]]));
  const tag = "v1.0.0+tg.1", sha256 = await sha256Hex(archive);
  const files = await marketFiles([{ url: source.url, tag, archive, releaseId: 1, assetId: 1, attestations: [] }]);
  const rule = new RegExp(/location ~ "(\^.*archive\$)"/.exec(readFileSync(new URL("../../../tools/site/nginx.conf", import.meta.url), "utf8"))![1]);
  const fetched = globalThis.fetch;
  globalThis.fetch = async (input) => {
    const path = decodeURIComponent(new URL(String(input)).pathname), found = rule.exec(path)?.groups;
    if (found) return new Response(archive.slice(), { headers: { "x-mod-tag": found.mod_tag, "x-mod-sha256": found.mod_sha, "x-mod-release-id": "1", "x-mod-asset-id": "1" } });
    const body = files.get(`${path.slice("/market/".length)}/index.json`);
    return body ? new Response(body.slice()) : new Response("not found", { status: 404 });
  };
  const at = "https://site.example/market";
  try {
    const [mod, ...more] = await listKnownMods(at, true);
    assert.deepEqual([mod.id, mod.tag, mod.sha256, more.length], ["example", tag, sha256, 0]);
    assert.equal((await listKnownMods(at, true, source)).length, 1);
    assert.deepEqual(await fetchProxiedAttestations(at, source, tag, "example", sha256), []);
    assert.equal((await downloadProxiedMod(at, source, tag, { sha256, allowUntrusted: true })).digest, sha256);
    await assert.rejects(downloadProxiedMod(at, source, tag, { sha256 }), /is not trusted/, "the files vouch for nothing by themselves");
  } finally { globalThis.fetch = fetched; }
  assert.deepEqual(files.get(`repos/github.com/owner/example/-/releases/${tag}/mods/example/variants/${sha256}/images/0`), picture);
});
