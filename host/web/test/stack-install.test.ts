import assert from "node:assert/strict";
import { test } from "node:test";
import { BUNDLE_SCHEMA, sha256Hex, type Bundle, type FileEntry } from "#core/bundle.ts";
import { device } from "#core/contract.ts";
import { validateManifest } from "#core/mod/manifest.ts";
import { type InstalledMods } from "#core/mod/installed.ts";
import { localBuildRelease, localPlatformBundle, planMarketplace } from "#core/mod/plan.ts";
import { PRESETS, presetOf, stackChoices, stackDefaults, stackLocalMods, toggleBundle, withBundleDependencies } from "../src/lib/stack-install.ts";

async function fixture(): Promise<Bundle> {
  const data = new TextEncoder().encode("fixture");
  const sha256 = await sha256Hex(data);
  const files: FileEntry[] = [
    { path: device.files.tgd, mode: "0755", label: "exec", size: data.length, sha256 },
    { path: device.files.usbd, mode: "0755", label: "exec", size: data.length, sha256 },
    { path: device.files.loader, mode: "0644", label: "lib", size: data.length, sha256 },
    { path: device.files.boot_rc, mode: "0644", label: "file", size: data.length, sha256 },
  ];
  const mods = ["crashtest", "network", "screencast", "template", "analog"].map((id) => {
    const manifest = validateManifest({ schema: 3, id, name: id, version: "1.0.0", summary: "fixture", sdk: "^1.0.0",
      platforms: { zv902: "1.0.1600" }, build: { preload: { src: ["fixture.c"] } },
      ...(id === "screencast" ? { requires: { network: "^1.0.0" } } : {}) });
    const file: FileEntry = { path: `mods/${id}/${id}.so`, mode: "0644", label: "lib", size: data.length, sha256 };
    return { manifest, files: [file] };
  });
  return { source: "preview", files: new Map([...files, ...mods.flatMap((mod) => mod.files)].map((file) => [file.path, data])),
    meta: { schema: BUNDLE_SCHEMA, name: "tinkerglass", version: "0.5.0-stack-1234567", sdk: device.sdk, runtime: { files }, mods } };
}

const unexpected = async () => { throw new Error("unexpected download"); };
const plan = async (bundle: Bundle, snapshot: InstalledMods | null, ids: string[], remove: string[] = []) =>
  planMarketplace(localPlatformBundle(bundle), snapshot, [], remove, "01.00.1600", unexpected, unexpected,
    await Promise.all(ids.map((id) => localBuildRelease(bundle, bundle.meta.mods.find((mod) => mod.manifest.id === id)!))),
    async (mod) => {
      const kept = await localBuildRelease(bundle, bundle.meta.mods.find((item) => item.manifest.id === mod.id)!);
      return { ...kept, sha256: mod.local!.sha256 };
    });

test("stack choices include schema 3 mods, exclude fixtures and require explicit dependencies", async () => {
  const bundle = await fixture();
  assert.deepEqual(stackChoices(bundle).map(({ manifest }) => manifest.id), ["network", "screencast", "analog"]);
  const chosen = ["network", "screencast", "analog"];
  const fresh = await plan(bundle, null, chosen);
  assert.deepEqual(fresh.changes.map((c) => [c.id, c.action]), chosen.map((id) => [id, "add"]));
  await assert.rejects(plan(bundle, null, ["screencast"]), /requires network/);
});

test("site includes one shared dependency without replacing existing selections", async () => {
  const bundle = await fixture();
  const choices = stackChoices(bundle);
  for (const apps of [["screencast"], ["network", "screencast"]]) {
    const requested = withBundleDependencies(choices, apps, []);
    assert.deepEqual(requested, apps.includes("network") ? apps : [...apps, "network"]);
    await plan(bundle, null, requested);
    assert.deepEqual(withBundleDependencies(choices, apps, ["network"]), apps);
  }
  assert.deepEqual(withBundleDependencies(choices, [], []), []);
  assert.deepEqual(withBundleDependencies(choices, ["analog"], []), ["analog"]);
});

test("stack Local listing carries the bundle's mods and manifests", async () => {
  const bundle = await fixture();
  const locals = stackLocalMods(bundle);
  assert.deepEqual(locals.map(({ id }) => id), ["network", "screencast", "analog"]);
  assert.deepEqual(locals.map(({ manifest }) => manifest.name), ["network", "screencast", "analog"]);
  assert.equal(locals.every(({ directory }) => directory === ""), true);
  assert.deepEqual(stackLocalMods(null), []);
});

test("stack removed installed mods are explicit and never implicit", async () => {
  const bundle = await fixture();
  const snapshot = { version: "0.4.0", dir: "old", mods: [{ id: "legacy", version: "0.4.0", release: null }] };
  const changed = await plan(bundle, snapshot, ["analog"], ["legacy"]);
  assert.deepEqual(changed.changes.map((c) => c.action), ["remove", "add"]);
  await assert.rejects(plan(bundle, snapshot, ["analog"], []), /legacy.*removal/);
});

test("stack keeps installed local builds, replaces the chosen ones and undo never removes", async () => {
  const bundle = await fixture();
  const local = await localBuildRelease(bundle, bundle.meta.mods.find((mod) => mod.manifest.id === "network")!);
  const snapshot = { version: "0.5.0", dir: "old", mods: [{ id: "network", version: "1.0.0", release: null,
    local: { sha256: local.sha256, meta: local.mod.meta } }] };
  assert.deepEqual((await plan(bundle, snapshot, ["screencast"])).changes.map((c) => c.action), ["keep", "add"]);
  snapshot.mods[0].local.sha256 = "0".repeat(64);
  assert.deepEqual((await plan(bundle, snapshot, ["screencast"])).changes.map((c) => c.action), ["keep", "add"], "another build stays too");
  assert.deepEqual((await plan(bundle, snapshot, ["network", "screencast"])).changes.map((c) => c.action), ["update", "add"]);
  const release = { manifest: local.mod.meta.manifest, files: local.mod.meta.files, identity: {
    schema: 1 as const, source: "https://github.com/owner/example", tag: "v1.0.0", releaseId: 1, assetId: 2, sha256: "1".repeat(64),
  } };
  const replaced = await plan(bundle, { ...snapshot, mods: [{ id: "network", version: "1.0.0", release }] }, ["network"]);
  assert.equal(replaced.changes[0].action, "replace-source");
  assert.equal(replaced.changes[0].from?.identity?.sha256, release.identity.sha256);
  assert.equal(replaced.changes[0].to?.localSha256, local.sha256);
  assert.deepEqual(toggleBundle("network", ["network"], []), { selected: [], removed: [] });
  assert.deepEqual(toggleBundle("network", [], ["analog", "network"]), { selected: ["network"], removed: ["analog"] });
});

test("stack defaults install the whole bundle over an earlier build and remove only the legacy mods it does not carry", async () => {
  const bundle = await fixture();
  const old = await localBuildRelease(bundle, bundle.meta.mods.find((mod) => mod.manifest.id === "analog")!);
  const gone = { id: "retired", version: "1.0.0", release: null, local: { sha256: "2".repeat(64), meta: { ...old.mod.meta, manifest: { ...old.mod.meta.manifest, id: "retired" } } } };
  const release = { manifest: old.mod.meta.manifest, files: old.mod.meta.files, identity: {
    schema: 1 as const, source: "https://github.com/owner/example", tag: "v1.0.0", releaseId: 1, assetId: 2, sha256: "1".repeat(64),
  } };
  const snapshot = { version: "0.4.0", dir: "old", mods: [
    { id: "network", version: "0.9.0", release: null, local: { sha256: "0".repeat(64), meta: old.mod.meta } },
    gone, { id: "legacy", version: "0.1.0", release: null }, { id: "market", version: "1.0.0", release } ] };
  const chosen = stackDefaults(stackChoices(bundle), snapshot.mods);
  assert.deepEqual(chosen, { selected: ["network", "screencast", "analog"], remove: ["legacy"] });
  // what stays is read again by the plan (a release from the network, a local build from the goggles)
  const changed = await plan(bundle, { ...snapshot, mods: snapshot.mods.filter((mod) => mod.id !== "market" && mod.id !== "retired") }, chosen.selected, chosen.remove);
  assert.deepEqual(Object.fromEntries(changed.changes.map((c) => [c.id, c.action])),
    { network: "update", legacy: "remove", screencast: "add", analog: "add" });
  assert.deepEqual(stackDefaults(stackChoices(bundle), []), { selected: ["network", "screencast", "analog"], remove: [] });
});

test("a preset link installs its mods alone and keeps what is installed", async () => {
  const bundle = await fixture();
  const preset = presetOf(new URL("https://tg.example/app/?preset=analog-skyzone"));
  assert.equal(preset?.id, "analog-skyzone");
  assert.equal(presetOf(new URL("https://tg.example/app/?preset=other")), null);
  assert.equal(presetOf(new URL("https://tg.example/app/")), null);
  const fresh = stackDefaults(stackChoices(bundle), [], preset);
  assert.deepEqual(fresh, { selected: ["analog"], remove: [] });
  assert.deepEqual((await plan(bundle, null, fresh.selected)).changes.map((c) => [c.id, c.action]), [["analog", "add"]]);

  const network = await localBuildRelease(bundle, bundle.meta.mods.find((mod) => mod.manifest.id === "network")!);
  const kept = { id: "network", version: "1.0.0", release: null, local: { sha256: "0".repeat(64), meta: network.mod.meta } };
  assert.deepEqual(stackDefaults(stackChoices(bundle), [kept], preset), { selected: ["analog"], remove: [] });
  // neither can stay as it is, so the bundle's own one replaces it
  assert.deepEqual(stackDefaults(stackChoices(bundle), [{ id: "network", version: "0.1.0", release: null },
    { ...kept, id: "screencast", local: undefined, incompatible: { reason: "old" } }], preset).selected, ["network", "screencast", "analog"]);
});
