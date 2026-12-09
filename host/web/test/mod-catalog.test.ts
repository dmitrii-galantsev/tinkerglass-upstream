import assert from "node:assert/strict";
import { test } from "node:test";
import { device } from "../../core/src/contract.ts";
import { validateManifest } from "../../core/src/mod/manifest.ts";
import { modSource } from "../../core/src/mod/source.ts";
import type { Bundle } from "../../core/src/bundle.ts";
import type { InstalledMods } from "../../core/src/mod-installed.ts";
import type { KnownMod } from "../../core/src/mod-proxy.ts";
import { catalogReleases, compatibleManifest, compatibleReleases, filterMods, spdxLicenseUrl, type ListedMod } from "../src/lib/mod-catalog.ts";
import { reviewWarnings } from "../src/lib/mod-review.ts";
import { loadModDetails, type ModDetailsTarget } from "../src/lib/mod-details.ts";
import { highlightJson } from "../src/lib/json-highlight.ts";

function manifest(id: string, version: string, extra: object = {}) {
  const result = validateManifest({
    schema: 3, id, name: id, summary: "A useful mod", version, sdk: "^1.0.0",
    platforms: { zv902: "^1.0.0" },
    build: { preload: { src: ["main.c"] } }, ...extra,
  });
  if (result.schema !== 3) throw new Error("expected schema 3");
  return result;
}

test("manifest highlighting preserves JSON and classifies escaped values", () => {
  const value = { 'key"': "<script>\"x\"</script>", nested: [true, false, null, -1.5e30, "true"] };
  const tokens = highlightJson(value);
  assert.equal(tokens.map((token) => token.text).join(""), JSON.stringify(value, null, 2));
  assert.ok(tokens.some((token) => token.kind === "key" && token.text === '"key\\""'));
  assert.ok(tokens.some((token) => token.kind === "string" && token.text.includes("<script>")));
  assert.ok(tokens.some((token) => token.kind === "number" && token.text === "-1.5e+30"));
  assert.deepEqual(tokens.filter((token) => token.kind === "literal").map((token) => token.text), ["true", "false", "null"]);
  assert.ok(tokens.some((token) => token.kind === "string" && token.text === '"true"'));
});

test("catalog filters and sorts metadata without treating missing stars as zero", () => {
  const alpha = manifest("alpha", "1.10.0", { authors: [{ name: "Ada" }], description: "Track the horizon", maturity: "alpha" });
  const beta = manifest("beta", "1.2.0", { authors: [{ name: "Zoe" }], license: "MIT", maturity: "eol" });
  const source = modSource("https://github.com/owner/example");
  const mods: ListedMod[] = [
    { kind: "local", mod: { id: alpha.id, directory: "alpha", manifest: alpha } },
    { kind: "remote", mod: { source, tag: "v1.2.0", sha256: "a".repeat(64), id: beta.id, name: beta.name, version: beta.version, summary: beta.summary, manifest: beta, stars: 0, downloads: 0, attestations: 0 } },
    { kind: "local", mod: { id: "missing", directory: "missing" } },
  ];
  assert.deepEqual(filterMods(mods, "ADA horizon", "all", "all", "name").map((item) => item.mod.id), ["alpha"]);
  assert.deepEqual(filterMods(mods, "zv902 ^1.0.0", "local", "all", "name").map((item) => item.mod.id), ["alpha"]);
  assert.deepEqual(filterMods(mods, "MIT", "remote", "all", "name").map((item) => item.mod.id), ["beta"]);
  assert.deepEqual(filterMods(mods, "", "all", "eol", "name").map((item) => item.mod.id), ["beta"]);
  assert.deepEqual(filterMods(mods, "", "all", "alpha", "name").map((item) => item.mod.id), ["alpha"]);
  assert.deepEqual(filterMods(mods, "", "all", "all", "stars").map((item) => item.mod.id), ["beta", "alpha", "missing"]);
  assert.deepEqual(filterMods(mods, "", "all", "all", "downloads").map((item) => item.mod.id), ["beta", "alpha", "missing"]);
  assert.deepEqual(filterMods(mods, "", "all", "all", "author").map((item) => item.mod.id), ["alpha", "beta", "missing"]);
  assert.equal(mods[0].mod.id, "alpha");
});

test("catalog sorts proxy downloads and stars independently, including zero and unknown", () => {
  const m = manifest("alpha", "1.0.0");
  const remote = (id: string, downloads: number, stars: number | null): ListedMod => ({
    kind: "remote", mod: { id, name: id, summary: m.summary, version: m.version, manifest: { ...m, id, name: id },
      source: modSource(`https://github.com/owner/${id}`), tag: "v1.0.0", sha256: "a".repeat(64),
      downloads, stars, attestations: id === "alpha" ? 2 : id === "gamma" ? 1 : 0 },
  });
  const mods: ListedMod[] = [remote("alpha", 1, 9), remote("beta", 3, 0), remote("gamma", 0, null)];
  assert.deepEqual(filterMods(mods, "", "all", "all", "attestations").map((item) => item.mod.id), ["alpha", "gamma", "beta"]);
  assert.deepEqual(filterMods(mods, "", "all", "all", "name", "yes").map((item) => item.mod.id), ["alpha", "gamma"]);
  assert.deepEqual(filterMods(mods, "", "all", "all", "name", "no").map((item) => item.mod.id), ["beta"]);
  assert.deepEqual(filterMods(mods, "", "all", "all", "downloads").map((item) => item.mod.id), ["beta", "alpha", "gamma"]);
  assert.deepEqual(filterMods(mods, "", "all", "all", "stars").map((item) => item.mod.id), ["alpha", "beta", "gamma"]);
});

test("catalog groups cached releases by source and selects compatible non-yanked versions", () => {
  const source = modSource("https://github.com/owner/example");
  const version = (tag: string, range: string, yanked?: string): KnownMod => {
    const m = manifest("alpha", tag.slice(1), { platforms: { zv902: range } });
    return { source, tag, sha256: "a".repeat(64), attestations: 0, id: m.id, name: m.name,
      summary: m.summary, version: m.version, manifest: m, downloads: 0, stars: null, ...(yanked !== undefined ? { yanked } : {}) };
  };
  const versions = [version("v1.0.0", "^1.0.0"), version("v2.0.0", "^2.0.0"),
    version("v1.1.0", "^1.0.0"), version("v1.2.0", "^1.0.0", "unsafe"), version("v1.3.0", "^1.0.0", "")];
  assert.deepEqual(compatibleReleases(versions, "zv902", "1.0.1600").map((mod) => mod.tag), ["v1.1.0", "v1.0.0"]);
  assert.deepEqual(catalogReleases(versions, "zv902", "1.0.1600", {}).map((mod) => mod.tag), ["v1.1.0"]);
  assert.deepEqual(catalogReleases(versions, "zv902", "1.0.1600", { [source.url]: "v1.0.0" }).map((mod) => mod.tag), ["v1.0.0"]);
  assert.deepEqual(catalogReleases(versions, "zv902", "3.0.0", {}), []);
  assert.equal(compatibleManifest(versions[0].manifest, "zv902", "2.0.0"), false);
  assert.equal(compatibleManifest(validateManifest({ schema: 2, id: "legacy", name: "Legacy", version: "1",
    summary: "test", build: { preload: { src: ["main.c"] } } }), "zv902", "invalid"), true);
  assert.throws(() => compatibleReleases(versions, "zv902", "invalid"), /invalid firmware version/);
});

test("license links use SPDX license pages only for single identifiers", () => {
  assert.equal(spdxLicenseUrl("AGPL-3.0-or-later"), "https://spdx.org/licenses/AGPL-3.0-or-later.html");
  assert.equal(spdxLicenseUrl("MIT"), "https://spdx.org/licenses/MIT.html");
  for (const license of ["MIT OR Apache-2.0", "LicenseRef-custom", "NONE", "../MIT", "MIT?x=1"])
    assert.equal(spdxLicenseUrl(license), null);
});

test("mod details reject route parameters no link produces", async () => {
  const deps = { locals: [], listKnownMods: async () => [], currentBundle: () => null, installedSnapshot: async () => null,
    platform: "zv902", firmware: "1.0.1600",
    loadBundle: async (): Promise<Bundle> => { throw new Error("unreachable"); } };
  const targets: ModDetailsTarget[] = [
    { kind: "local", directory: "." }, { kind: "local", directory: ".." }, { kind: "local", directory: "../example" },
    { kind: "installed", id: "x" }, { kind: "installed", id: "" },
    { kind: "remote", source: "https://github.com/a/b/c" }, { kind: "remote", source: "https://user@github.com/a/b" },
    { kind: "remote", source: "https://github.com/a/b?x=1" }, { kind: "remote", source: "https://GitHub.com/a/b" },
    { kind: "remote", source: "https://github.com/a/b", tag: "v1/escape" },
  ];
  for (const target of targets) await assert.rejects(loadModDetails(target, deps), /Invalid|expected/, JSON.stringify(target));
});

test("mod details resolve the exact source, checkout, or installed version", async () => {
  const local = manifest("alpha", "1.0.0");
  const released = manifest("alpha", "2.0.0", { description: "Released" });
  const source = modSource("https://github.com/owner/example");
  const mod: KnownMod = { source, tag: "v2.0.0", sha256: "a".repeat(64), id: "alpha",
    name: released.name, version: released.version, summary: released.summary, manifest: released, stars: 4, downloads: 3, attestations: 0 };
  const older: KnownMod = { ...mod, tag: "v1.0.0", version: local.version, manifest: local };
  const incompatible: KnownMod = { ...mod, tag: "v3.0.0", version: "3.0.0",
    manifest: manifest("alpha", "3.0.0", { platforms: { zv902: "^2.0.0" } }) };
  const bundle: Bundle = { source: "local", files: new Map(), meta: {
    schema: 1, name: "tinkerglass", version: "0.1.0", sdk: device.sdk, runtime: { files: [] }, mods: [{ manifest: local, files: [] }],
  } };
  let snapshot: InstalledMods | null = { dir: "test", version: "1.0.0", mods: [
    { id: "alpha", version: "1.0.0", release: null },
  ] };
  const deps = { locals: [{ id: "alpha", directory: "checkout-name" }], platform: "zv902", firmware: "1.0.1600",
    listKnownMods: async () => [incompatible, mod, older], loadBundle: async () => bundle,
    currentBundle: () => bundle, installedSnapshot: async () => snapshot };
  assert.equal((await loadModDetails({ kind: "remote", source: source.url }, deps)).manifest.version, "2.0.0");
  assert.equal((await loadModDetails({ kind: "remote", source: source.url, tag: "v2.0.0" }, deps)).tag, "v2.0.0");
  const oldDetails = await loadModDetails({ kind: "remote", source: source.url, tag: "v1.0.0" }, deps);
  assert.equal(oldDetails.manifest.version, "1.0.0");
  assert.deepEqual(oldDetails.versions?.map(({ tag }) => tag), ["v2.0.0", "v1.0.0"]);
  const otherDetails = await loadModDetails({ kind: "remote", source: source.url, tag: "v3.0.0" }, deps);
  assert.equal(otherDetails.manifest.version, "3.0.0");
  assert.deepEqual(otherDetails.versions?.map(({ tag }) => tag), ["v2.0.0", "v1.0.0"]);
  await assert.rejects(loadModDetails({ kind: "remote", source: source.url, tag: "v4.0.0" }, deps), /not in the marketplace/);
  assert.equal((await loadModDetails({ kind: "local", directory: "checkout-name" }, deps)).manifest.version, "1.0.0");
  assert.equal((await loadModDetails({ kind: "installed", id: "alpha" }, deps)).manifest.version, "1.0.0");
  await assert.rejects(loadModDetails({ kind: "remote", source: "https://github.com/other/example" }, deps), /not in the marketplace/);
  await assert.rejects(loadModDetails({ kind: "local", directory: "alpha" }, deps), /not available/);
  const rootDeps = { ...deps, locals: [{ id: "alpha", directory: "" }] };
  assert.equal((await loadModDetails({ kind: "local", directory: "" }, rootDeps)).manifest.version, "1.0.0");
  snapshot = { ...snapshot, mods: [{ id: "alpha", version: "2.0.0", release: {
    manifest: released, files: [], identity: { schema: 1, source: source.url, tag: "v2.0.0",
      releaseId: 1, assetId: 2, sha256: mod.sha256 },
  } }] };
  const installed = await loadModDetails({ kind: "installed", id: "alpha" }, deps);
  assert.equal(installed.manifest.version, "2.0.0");
  assert.equal(installed.tag, "v2.0.0");
  snapshot = { ...snapshot, mods: [{ id: "alpha", version: "2.0.0", release: null }] };
  await assert.rejects(loadModDetails({ kind: "installed", id: "alpha" }, deps), /No metadata/);
  snapshot = null;
  await assert.rejects(loadModDetails({ kind: "installed", id: "alpha" }, deps), /not installed/);
});

test("review warns for final experimental and remote or ZIP mods, not removals", () => {
  const local = manifest("alpha", "1.0.0", { maturity: "alpha" });
  const remote = manifest("beta", "1.0.0");
  const zip = manifest("gamma", "1.0.0", { maturity: "beta" });
  const identity = { schema: 1 as const, source: "https://github.com/owner/example", tag: "v1.0.0", releaseId: 1, assetId: 2, sha256: "a".repeat(64) };
  const result = reviewWarnings({
    plan: { mods: [local, remote, zip].map((item) => ({ manifest: item, files: [] })) },
    changes: [
      { id: "alpha", action: "add-local", from: null, to: { version: "1.0.0", identity: null, capabilities: [] } },
      { id: "beta", action: "keep", from: null, to: { version: "1.0.0", identity, capabilities: [] } },
      { id: "gamma", action: "add", from: null, to: { version: "1.0.0", identity: null, localSha256: "b".repeat(64), capabilities: [], panel: false } },
      { id: "removed", action: "remove", from: { version: "1.0.0", identity }, to: null },
    ],
  });
});
