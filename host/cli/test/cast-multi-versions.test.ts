// The real manifests of the Network and Screen Cast mods against each other: the bundle planner must
// accept the pair as they are committed, and refuse a Network the cast does not allow.
import assert from "node:assert/strict";
import { test } from "node:test";
import { BUNDLE_SCHEMA, type Bundle } from "#core/bundle.ts";
import { device } from "#core/contract.ts";
import { resolveSelection } from "#core/plan.ts";
import { ROOT } from "../src/registry.ts";
import { discoverMods } from "../src/build.ts";

function bundle(networkVersion?: string): Bundle {
  const mods = discoverMods(ROOT).map((m) => ({
    manifest: m.manifest.id === "network" && networkVersion ? { ...m.manifest, version: networkVersion } : m.manifest,
    files: [],
  }));
  return { source: "local", meta: { schema: BUNDLE_SCHEMA, name: "tinkerglass", version: "0", sdk: device.sdk, runtime: { files: [] }, mods } } as unknown as Bundle;
}

test("Screen Cast with the committed Network passes the planner when Network is selected too", () => {
  const manifests = Object.fromEntries(discoverMods(ROOT).map((m) => [m.manifest.id, m.manifest as unknown as { version: string; requires?: Record<string, string> }]));
  assert.match(manifests.screencast.requires?.network ?? "", /\d/);
  const r = resolveSelection(bundle(), ["network", "screencast"], null);
  assert.ok(r.mods.some((m) => m.manifest.id === "network"));
});

test("a Network outside the range Screen Cast requires is refused", () => {
  assert.throws(() => resolveSelection(bundle("0.5.0"), ["network", "screencast"], null), /screencast requires network .*selected 0\.5\.0/);
  assert.throws(() => resolveSelection(bundle("0.2.9"), ["network", "screencast"], null), /screencast requires network/);
});
