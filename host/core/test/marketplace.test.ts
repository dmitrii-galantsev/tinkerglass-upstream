import assert from "node:assert/strict";
import { test } from "node:test";
import { strToU8, unzipSync, zipSync } from "fflate";
import { sha256Hex, type Bundle, type BundleMod } from "../src/bundle.ts";
import { validateManifest } from "../src/mod/manifest.ts";
import { makePlan, resolveSelection } from "../src/plan.ts";
import { githubModSource } from "../src/mod/source.ts";
import { device } from "../src/contract.ts";
import type { Device } from "../src/device.ts";
import { readModRelease, writeModRelease, type ModReleaseMeta } from "../src/mod/release.ts";
import { composeMods } from "../src/mod-compose.ts";
import { fetchInstalledMods, readInstalledMods, readInstalledModsFrom, readInstalledPanel } from "../src/mod-installed.ts";

const mod = (id: string, extra: Record<string, unknown> = {}): BundleMod => ({
  manifest: validateManifest({
    schema: 3, id, name: id, version: "1.0.0", summary: "test",
    platforms: { zv902: "1.0.1600" },
    sdk: "^1.0.0", build: { preload: { src: ["main.c"] } }, ...extra,
  }),
  files: [],
});

const core: BundleMod = {
  manifest: validateManifest({
    schema: 2, id: "core.menu", name: "Menu", version: "1.0.0", summary: "core",
    build: { preload: { src: ["menu.c"] } },
  }),
  files: [],
};

const bundle = (mods: BundleMod[], version = "0.2.0"): Bundle => ({
  meta: { schema: 1, name: "tinkerglass", version, sdk: device.sdk, runtime: { files: [] }, mods: [core, ...mods] },
  files: new Map(),
  source: "local",
});

test("schema 3 validates platform and mod version constraints", () => {
  assert.throws(() => mod("example", { sdk: "not a range" }), /SemVer range/);
  assert.throws(() => mod("example", { version: "1" }), /version/);
  assert.throws(() => mod("example", { version: "v1.0.0" }), /version/);
  assert.throws(() => mod("example", { requires: ["other"] }), /must be object/);
  assert.throws(() => mod("example", { conflicts: { other: "not a range" } }), /SemVer range/);
  assert.throws(() => mod("example", { web: { panel: "../outside" } }), /web.panel/);
  assert.throws(() => mod("example", { web: { panel: true } }), /web.panel/);
  assert.throws(() => mod("example", { capabilities: ["bad\u001b[0m"] }), /capabilities/);
  assert.throws(() => mod("example", { capabilities: "not a list" }), /capabilities/);
  assert.throws(() => mod("core.menu"), /id/);
});

test("schema 3 checks the selected platform including prereleases", () => {
  const m = mod("example");
  assert.doesNotThrow(() => resolveSelection(bundle([m]), ["example"], null));
  assert.throws(() => resolveSelection(bundle([mod("example", { sdk: "^2.0.0" })]), ["example"], null), /requires mod SDK/);
  const preview = mod("example", { sdk: ">=1.0.0-pr.1 <2.0.0" });
  assert.doesNotThrow(() => resolveSelection(bundle([preview]), ["example"], null));
});

test("versioned requirements and conflicts apply to the final set", () => {
  const one = mod("alpha", { requires: { beta: "^2.0.0", "core.menu": "^1.0.0" } });
  const two = mod("beta", { version: "2.0.0", requires: { alpha: "^1.0.0" } });
  assert.throws(() => resolveSelection(bundle([one, two]), ["alpha"], null), /select it first/);
  assert.doesNotThrow(() => resolveSelection(bundle([one, two]), ["alpha", "beta"], null));
  assert.throws(() => resolveSelection(bundle([one, mod("beta")]), ["alpha", "beta"], null), /requires beta/);
  const conflict = mod("alpha", { conflicts: { beta: "<2.0.0" } });
  assert.throws(() => resolveSelection(bundle([conflict, mod("beta")]), ["alpha", "beta"], null), /conflicts with beta/);
  assert.doesNotThrow(() => resolveSelection(bundle([conflict, two]), ["alpha", "beta"], null));
});

test("duplicate mod IDs are rejected", () => {
  assert.throws(() => resolveSelection(bundle([mod("alpha"), mod("alpha")]), ["alpha"], null), /duplicate mod id/);
});

test("GitHub mod URLs may name the repository freely; the ID comes from mod.json", () => {
  const source = githubModSource("https://github.com/Owner/Fancy.Alpha_Mod.git");
  assert.deepEqual(source, { owner: "owner", repo: "fancy.alpha_mod", url: "https://github.com/owner/fancy.alpha_mod" });
  for (const url of [
    "https://github.com/owner/-x", "https://github.com/owner/a..b",
    "https://github.com/owner/tinkerglass-mod-alpha/tree/main", "https://github.com/owner/tinkerglass-mod-alpha?token=x",
    "https://github.com.evil.example/owner/tinkerglass-mod-alpha", "http://github.com/owner/tinkerglass-mod-alpha",
  ]) assert.throws(() => githubModSource(url));
});

test("standalone release verifies source, tag, device files and panel", async () => {
  const manifest = mod("alpha", { web: { panel: "web/Panel.svelte" } }).manifest;
  const data = new TextEncoder().encode("library");
  const html = new TextEncoder().encode("<p>panel</p>");
  const path = "mods/alpha/alpha.so";
  const files = new Map([[path, data]]);
  const panel = new Map([["index.html", html]]);
  const meta: ModReleaseMeta = {
    schema: 1, sdk: device.sdk, manifest,
    files: [{ path, size: data.length, sha256: await sha256Hex(data), mode: "0644", label: "lib" }],
    panel: { entry: "index.html", files: [{ path: "index.html", size: html.length, sha256: await sha256Hex(html) }] },
  };
  const archive = writeModRelease(meta, files, panel);
  const release = await readModRelease(archive, "v1.0.0");
  assert.deepEqual(release.files.get(path), data);
  assert.deepEqual(release.panel.get("index.html"), html);
  await assert.rejects(readModRelease(archive, "v2.0.0"), /tag/);
  await assert.rejects(readModRelease(writeModRelease(meta, new Map([[path, html]]), panel), "v1.0.0"), /hash mismatch/);
  await assert.rejects(readModRelease(writeModRelease({ ...meta, files: [{ ...meta.files[0], label: "exec" }] }, files, panel), "v1.0.0"), /files\/0\/mode/);
  await assert.rejects(readModRelease(writeModRelease(meta, new Map([...files, ["bin/tgd", data]]), panel), "v1.0.0"), /unlisted/);
  await assert.rejects(readModRelease(writeModRelease({ ...meta, panel: undefined }, files), "v1.0.0"), /release\.json/);
  await assert.rejects(readModRelease(writeModRelease({ ...meta, manifest: mod("alpha").manifest }, files, panel), "v1.0.0"), /panel is not allowed/);
  await assert.rejects(readModRelease(writeModRelease({ ...meta, files: [] }, files, panel), "v1.0.0"), /preload library missing/);
  await assert.rejects(readModRelease(writeModRelease({ ...meta, sdk: "2.0.0" }, files, panel), "v1.0.0"), /SDK/);
  await assert.rejects(readModRelease(writeModRelease(meta, new Map([...files, ["../evil", data]]), panel), "v1.0.0"), /bad or duplicate/);
});

test("remote panels are indexed, read offline and rejected when incomplete or corrupted", async () => {
  const lib = strToU8("library"), html = strToU8("<p>panel</p>"), asset = strToU8("asset");
  const path = "mods/alpha/alpha.so";
  const panelData: [string, Uint8Array][] = [["index.html", html], ["assets/a.js", asset]];
  const meta: ModReleaseMeta = {
    schema: 1, sdk: device.sdk, manifest: mod("alpha", { web: { panel: "web/Panel.svelte" } }).manifest,
    files: [{ path, size: lib.length, sha256: await sha256Hex(lib), mode: "0644", label: "lib" }],
    panel: { entry: "index.html", files: await Promise.all(panelData
      .map(async ([name, bytes]) => ({ path: name, size: bytes.length, sha256: await sha256Hex(bytes) }))) },
  };
  const source = githubModSource("https://github.com/owner/example");
  const archive = writeModRelease(meta, new Map([[path, lib]]), new Map(panelData));
  const release = { source, tag: "v1.0.0", releaseId: 1, assetId: 2, digest: await sha256Hex(archive),
    archive, mod: await readModRelease(archive, "v1.0.0") };
  const composed = await composeMods(bundle([]), [release]);
  const diskSnapshot = async (removed: string[] = []) => {
    const altered: Bundle = { ...composed, meta: { ...composed.meta, mods: composed.meta.mods.map((m) =>
      ({ ...m, files: m.files.filter((file) => !removed.includes(file.path)) })) } };
    const plan = await makePlan(altered, { mods: ["alpha"], bootStart: false }, null);
    const root = `/vendor/tinkerglass/${plan.dir}`;
    const disk = new Map(plan.files.map((file) => [`${root}/${file.path}`, file.data]));
    disk.set(`${root}/index`, strToU8(plan.index));
    const status = { installed: true, dir: plan.dir, version: plan.version,
      mods: plan.mods.map((m) => ({ id: m.manifest.id, version: m.manifest.version,
        kind: m.manifest.id.startsWith("core.") ? "core" : "mod" })) };
    const snapshot = () => readInstalledModsFrom(async () => status, async (file) => {
      const bytes = disk.get(file);
      if (!bytes) throw new Error(`missing ${file}`);
      return new TextDecoder().decode(bytes);
    });
    return { disk, root, snapshot };
  };
  const normal = await diskSnapshot();
  const installed = await normal.snapshot();
  assert.ok(installed?.mods[0].release?.panel?.stored);
  const panel = await readInstalledPanel(installed, installed.mods[0], async (file) => normal.disk.get(file) ?? null);
  assert.deepEqual(panel.files.get("index.html"), html);
  assert.deepEqual(panel.files.get("assets/a.js"), asset);
  normal.disk.set(`${normal.root}/mods/alpha/panel/index.html`, strToU8("tampered"));
  await assert.rejects(readInstalledPanel(installed, installed.mods[0], async (file) => normal.disk.get(file) ?? null), /hash mismatch/);
  const legacy = await diskSnapshot(["mods/alpha/panel/index.html", "mods/alpha/panel/assets/a.js"]);
  const old = await legacy.snapshot();
  assert.ok(old?.mods[0].release?.panel && !old.mods[0].release.panel.stored);
  await assert.rejects(readInstalledPanel(old, old.mods[0], async () => { throw new Error("unexpected read"); }), /reinstall/);
  const incomplete = await diskSnapshot(["mods/alpha/panel/assets/a.js"]);
  await assert.rejects(incomplete.snapshot(), /incomplete installed panel/);
});

test("release rejects stored entries with forged unpacked sizes", async () => {
  const data = strToU8("library");
  const path = "mods/alpha/alpha.so";
  const meta: ModReleaseMeta = {
    schema: 1, sdk: device.sdk, manifest: mod("alpha").manifest,
    files: [{ path, size: data.length, sha256: await sha256Hex(data), mode: "0644", label: "lib" }],
  };
  const archive = zipSync({ "release.json": strToU8(JSON.stringify(meta)), [`files/${path}`]: data }, { level: 0 });
  await readModRelease(archive, "v1.0.0");
  const view = new DataView(archive.buffer, archive.byteOffset, archive.byteLength);
  const end = archive.length - 22;
  assert.equal(view.getUint32(end, true), 0x06054b50);
  const central = view.getUint32(end + 16, true);
  assert.equal(view.getUint32(central, true), 0x02014b50);
  view.setUint32(central + 24, 0, true);
  await assert.rejects(readModRelease(archive, "v1.0.0"), /invalid archive entry sizes/);
});

test("release rejects archives claiming more compressed data than they contain", async () => {
  const archive = zipSync({ "release.json": strToU8("{}"), "files/alpha": strToU8("data") }, { level: 0 });
  const view = new DataView(archive.buffer, archive.byteOffset, archive.byteLength);
  let central = view.getUint32(archive.length - 22 + 16, true);
  for (let i = 0; i < 2; i++) {
    assert.equal(view.getUint32(central, true), 0x02014b50);
    const claimed = Math.floor(archive.length / 2) + 1;
    view.setUint32(central + 20, claimed, true);
    view.setUint32(central + 24, claimed, true);
    central += 46 + view.getUint16(central + 28, true) + view.getUint16(central + 30, true) + view.getUint16(central + 32, true);
  }
  await assert.rejects(readModRelease(archive, "v1.0.0"),
    /invalid archive entry sizes/);
});

test("installed snapshot verifies indexed release metadata and identifies legacy mods", async () => {
  const source = githubModSource("https://github.com/owner/tinkerglass-mod-alpha");
  const path = "mods/alpha/alpha.so";
  const data = new TextEncoder().encode("library");
  const meta: ModReleaseMeta = {
    schema: 1, sdk: device.sdk, manifest: mod("alpha").manifest,
    files: [{ path, size: data.length, sha256: await sha256Hex(data), mode: "0644", label: "lib" }],
  };
  const archive = writeModRelease(meta, new Map([[path, data]]));
  const release = {
    source, archive, tag: "v1.0.0", releaseId: 12, assetId: 34,
    digest: await sha256Hex(archive), mod: await readModRelease(archive, "v1.0.0"),
  };
  const composed = await composeMods(bundle([]), [release]);
  composed.meta.mods.push(mod("beta"));
  const plan = await makePlan(composed, { mods: ["alpha", "beta"], bootStart: false }, null);
  const root = `/vendor/tinkerglass/${plan.dir}`;
  const files = new Map<string, string>([
    [`${root}/index`, plan.index],
    ...plan.files.map((file): [string, string] => [`${root}/${file.path}`, new TextDecoder().decode(file.data)]),
  ]);
  let current = {
    ok: true, installed: true, dir: plan.dir, version: plan.version,
    mods: plan.mods.map((m) => ({
      id: m.manifest.id, version: m.manifest.version, kind: m.manifest.id.startsWith("core.") ? "core" : "mod",
    })),
  };
  let statusCalls = 0;
  let changeStatus = false;
  const dev: Device = {
    label: "fake",
    sh: async (cmd) => {
      if (cmd.startsWith("if [ -x ")) {
        statusCalls++;
        return { code: 0, out: JSON.stringify(changeStatus && statusCalls % 2 === 0 ? { ...current, dir: "v0.2.0-00000000" } : current) };
      }
      const match = /^head -c (\d+) '([^']+)'$/.exec(cmd);
      if (!match || !files.has(match[2])) return { code: 1, out: "missing" };
      return { code: 0, out: files.get(match[2])!.slice(0, Number(match[1])) };
    },
    push: async () => { throw new Error("unexpected push"); },
    pull: async () => { throw new Error("unexpected pull"); },
  };
  const snapshot = await readInstalledMods(dev);
  assert.equal(snapshot?.mods[0].release?.identity.source, source.url);
  assert.equal(snapshot?.mods[0].release?.identity.releaseId, 12);
  assert.equal(snapshot?.mods[0].release?.manifest.version, "1.0.0");
  assert.deepEqual(snapshot?.mods[0].release?.files, meta.files);
  assert.deepEqual(snapshot?.mods[1], { id: "beta", version: "1.0.0", release: null });
  assert.ok(snapshot);
  let reads = 0;
  const read = async () => { reads++; return release; };
  await assert.rejects(fetchInstalledMods(snapshot, read), /legacy mods.*beta/);
  assert.equal(reads, 0);
  const exact = { ...snapshot, mods: [snapshot.mods[0]] };
  assert.equal((await fetchInstalledMods(exact, read))[0].digest, release.digest);
  await assert.rejects(fetchInstalledMods(exact, async () => { throw new Error("release missing"); }), /alpha: release missing/);
  await assert.rejects(fetchInstalledMods(exact, async () => ({ ...release, archive: new Uint8Array([0]) })), /digest mismatch/);
  await assert.rejects(fetchInstalledMods(exact, async () => ({ ...release, releaseId: release.releaseId + 1 })), /identity changed/);
  const wrong = { ...exact, mods: [{ ...exact.mods[0], release: { ...exact.mods[0].release!, files: [] } }] };
  await assert.rejects(fetchInstalledMods(wrong, read), /differs from installed metadata/);
  const metadataPath = `${root}/mods/alpha/release.json`;
  const original = files.get(metadataPath)!;
  files.set(metadataPath, original.replace('"releaseId":12', '"releaseId":13'));
  await assert.rejects(readInstalledMods(dev), /metadata hash mismatch/);
  files.set(metadataPath, original);
  files.delete(metadataPath);
  await assert.rejects(readInstalledMods(dev), /failed/);
  files.set(metadataPath, original);
  changeStatus = true;
  statusCalls = 0;
  await assert.rejects(readInstalledMods(dev), /changed while reading/);
  changeStatus = false;
  files.set(`${root}/index`, plan.index.replace(/(file [^\n]+ [0-9a-f]{63})[0-9a-f]/, "$1f"));
  if (files.get(`${root}/index`) === plan.index)
    files.set(`${root}/index`, plan.index.replace(/(file [^\n]+ [0-9a-f]{63})f/, "$10"));
  await assert.rejects(readInstalledMods(dev), /index identity mismatch/);

  const badMetadata = JSON.parse(original) as { mod: { files: { sha256: string }[] } };
  badMetadata.mod.files[0].sha256 = "0".repeat(64);
  const badBytes = new TextEncoder().encode(JSON.stringify(badMetadata) + "\n");
  const releasePath = "mods/alpha/release.json";
  composed.files.set(releasePath, badBytes);
  const alpha = composed.meta.mods.find((m) => m.manifest.id === "alpha")!;
  const entry = alpha.files.find((f) => f.path === releasePath)!;
  entry.size = badBytes.length;
  entry.sha256 = await sha256Hex(badBytes);
  const badPlan = await makePlan(composed, { mods: ["alpha", "beta"], bootStart: false }, null);
  const badRoot = `/vendor/tinkerglass/${badPlan.dir}`;
  files.set(`${badRoot}/index`, badPlan.index);
  files.set(`${badRoot}/${releasePath}`, new TextDecoder().decode(badBytes));
  current = { ...current, dir: badPlan.dir };
  await assert.rejects(readInstalledMods(dev), /installed file metadata mismatch/);
});
