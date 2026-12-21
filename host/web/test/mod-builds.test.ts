import assert from "node:assert/strict";
import { test } from "node:test";
import { validateManifest, type Manifest } from "../../core/src/mod/manifest.ts";
import type { BuildDescriptor } from "../../core/src/mod/builds.ts";
import {
  addBuildSelection, buildSelectionKey, dropBuildsForMod, removeBuildSelection,
  setPlatformMods, type BuildSelectionState, type SelectedBuild,
} from "../src/lib/mod-catalog.ts";
import { reviewWarnings } from "../src/lib/mod-review.ts";

const SHA = "a".repeat(40);
const REPO = "https://github.com/owner/example";

function manifest(id: string, extra: Record<string, unknown> = {}): Manifest {
  return validateManifest({
    schema: 3, id, name: id[0].toUpperCase() + id.slice(1), version: "1.0.0", summary: "test",
    sdk: "^1.0.0", platforms: { zv902: "1.0.1600" }, build: { preload: { src: ["main.c"] } }, ...extra,
  });
}

function modBuild(id: string, extra: Partial<SelectedBuild> = {}): SelectedBuild {
  const build: BuildDescriptor = {
    schema: 1, repository: REPO, commit: SHA, kind: "mod",
    run: { id: 1, event: "pull_request", url: `${REPO}/actions/runs/1`, createdAt: "2026-01-01T00:00:00Z" },
    artifact: { id: 2, name: "mod", expiresAt: "2026-01-15T00:00:00Z" },
    sha256: "b".repeat(64), size: 1, cachedAt: "2026-01-01T00:00:00Z",
    mod: { manifest: manifest(id) as Extract<Manifest, { schema: 3 }>, sdk: "1.2.0", panel: false },
  };
  return { key: buildSelectionKey(build), build, label: `owner/example @ aaaaaaa`, mods: [], ...extra };
}

function platformBuild(mods: string[] = ["alpha"], extra: Partial<SelectedBuild> = {}): SelectedBuild {
  const build: BuildDescriptor = {
    schema: 1, repository: REPO, commit: "c".repeat(40), kind: "platform",
    run: { id: 3, event: "pull_request", url: `${REPO}/actions/runs/3`, createdAt: "2026-01-01T00:00:00Z" },
    artifact: { id: 4, name: "bundle-full", expiresAt: "2026-01-15T00:00:00Z" },
    sha256: "d".repeat(64), size: 1, cachedAt: "2026-01-01T00:00:00Z",
    platform: {
      version: "0.5.0-pr-2-ca94d2f", sdk: "1.2.0",
      mods: mods.map((id) => ({ id, name: id, version: "1.0.0", summary: "test", maturity: "stable" as const })),
    },
  };
  return { key: buildSelectionKey(build), build, label: "PR #2 · owner/example @ ccccccc", mods, ...extra };
}

test("build selections enforce the catalog, local and build conflict rules", () => {
  const base: BuildSelectionState<{ id: string }> = {
    selectedMods: [{ id: "alpha" }, { id: "delta" }],
    selectedLocal: ["alpha", "local"],
    remove: ["alpha", "removed"],
    builds: [modBuild("alpha"), platformBuild(["alpha", "gamma"]), modBuild("gamma")],
  };
  const added = addBuildSelection(base, modBuild("alpha"));
  assert.deepEqual(added.selectedMods, [{ id: "delta" }]);
  assert.deepEqual(added.selectedLocal, ["local"]);
  assert.deepEqual(added.remove, ["removed"]);
  assert.equal(added.builds.filter((item) => item.build.kind === "mod" && item.build.mod!.manifest.id === "alpha").length, 1);
  const platform = added.builds.find((item) => item.build.kind === "platform")!;
  assert.deepEqual(platform.mods, ["gamma"], "adding an alpha mod build removes alpha from the platform's in-tree list");
  assert.equal(added.builds.filter((item) => item.build.kind === "mod" && item.build.mod!.manifest.id === "gamma").length, 1);

  const withPlatform = addBuildSelection(base, platformBuild(["alpha"])).builds;
  assert.equal(withPlatform.filter((item) => item.build.kind === "platform").length, 1, "only one platform build");
  const replaced = addBuildSelection(base, platformBuild(["alpha"]));
  assert.deepEqual(replaced.selectedMods, [{ id: "delta" }], "choosing an in-tree mod drops the catalog selection");
  assert.deepEqual(replaced.selectedLocal, ["local"]);
  assert.deepEqual(replaced.remove, ["removed"]);
  assert.equal(replaced.builds.find((item) => item.build.kind === "platform")!.key, platformBuild(["alpha"]).key);
  assert.equal(replaced.builds.filter((item) => item.build.kind === "mod" && item.build.mod!.manifest.id === "alpha").length, 0);

  const toggled = setPlatformMods(base, platformBuild().key, ["alpha", "gamma"]);
  assert.deepEqual(toggled.builds.find((item) => item.build.kind === "platform")!.mods, ["alpha", "gamma"]);
  assert.deepEqual(toggled.selectedMods, [{ id: "delta" }]);

  const off = setPlatformMods(base, platformBuild().key, []);
  assert.deepEqual(off.selectedMods, [{ id: "alpha" }, { id: "delta" }], "unchecking an in-tree mod does not touch selections");
  assert.deepEqual(off.builds.find((item) => item.build.kind === "platform")!.mods, []);

  const dropped = dropBuildsForMod(base, "alpha");
  assert.deepEqual(dropped.selectedMods, base.selectedMods, "the catalog selection stays");
  assert.equal(dropped.builds.some((item) => item.build.kind === "mod" && item.build.mod!.manifest.id === "alpha"), false);
  assert.deepEqual(dropped.builds.find((item) => item.build.kind === "platform")!.mods, ["gamma"]);
  assert.deepEqual(removeBuildSelection(base, platformBuild().key).builds.map((item) => item.build.kind), ["mod", "mod"]);
});

test("review warnings separate build mods from other untrusted sources", () => {
  const prepared = {
    plan: { mods: [
      { manifest: manifest("alpha"), files: [] },
      { manifest: manifest("beta"), files: [] },
      { manifest: manifest("gamma"), files: [] },
    ] },
    changes: [
      { id: "alpha", action: "add", from: null, to: { version: "1.0.0", identity: null, localSha256: "a".repeat(64), capabilities: [], panel: false } },
      { id: "beta", action: "add", from: null, to: { version: "1.0.0", identity: null, localSha256: "b".repeat(64), capabilities: [], panel: false } },
      { id: "gamma", action: "keep", from: null, to: { version: "1.0.0", identity: {
        schema: 1 as const, source: REPO, tag: "v1.0.0", releaseId: 1, assetId: 2, sha256: "c".repeat(64),
      }, capabilities: [], panel: false } },
    ],
  } satisfies Parameters<typeof reviewWarnings>[0];
  const result = reviewWarnings(prepared, ["gamma"], { alpha: "PR #13 · owner/example @ aaaaaaa" });
  assert.deepEqual(result, { experimental: [], untrusted: ["Beta"], builds: ["Alpha"] });
  assert.deepEqual(reviewWarnings(prepared, ["gamma"]).builds, []);
});

test("trials reject a substituted run and incompatible firmware before selection", async () => {
  const { selectBuild } = await import("../src/lib/try-flow.ts");
  const { device } = await import("#core/contract.ts");
  const build = modBuild("alpha").build;
  build.mod!.sdk = device.sdk;
  assert.throws(() => selectBuild(build, undefined, [], "01.00.1600", device.sdk, undefined, 9), /not #9/);
  assert.throws(() => selectBuild(build, undefined, [], "01.00.1900", device.sdk), /incompatible/);
  assert.equal(selectBuild(build, undefined, [], "01.00.1600", device.sdk, "branch").ref, "branch");
});

test("build origins map PRs and branches to source and strip unsupported URLs", async () => {
  const { buildOrigin } = await import("../src/lib/provenance.ts");
  const { parseOrigins } = await import("#core/mod/origins.ts");
  const selected = modBuild("alpha", { pull: { number: 5, title: "Update", state: "open", author: "pilot",
    url: `${REPO}/pull/5`, draft: false, merged: false } });
  const origin = buildOrigin(selected);
  assert.deepEqual(origin, { kind: "build", repository: REPO, run: 1, pull: 5, title: "Update", commit: SHA });
  assert.equal(buildOrigin(modBuild("alpha", { ref: "feature/example" })).ref, "feature/example");
  assert.throws(() => parseOrigins(JSON.stringify({ schema: 1, platform: { ...origin, repository: "javascript:evil" }, mods: {} })));
});

test("a release replaces the matching build, not its neighbours; undo keeps the installed copy", async () => {
  const { chooseReleases, toggleRelease } = await import("../src/lib/mod-catalog.ts");
  const state = { builds: [modBuild("alpha"), platformBuild(["beta"])], selectedLocal: ["gamma"],
    selectedMods: [], remove: ["delta"] };
  const release = { id: "alpha", source: { url: REPO } } as never;
  const chosen = chooseReleases(state, [release]);
  assert.deepEqual(chosen.builds.map(item => item.mods), [["beta"]]);
  assert.deepEqual(chosen.selectedLocal, ["gamma"]);
  assert.deepEqual(chosen.selectedMods, [release]);
  assert.equal(state.builds.length, 2);
  const undone = toggleRelease(chosen, [{ id: "alpha", release: null, version: "1.0.0" }], release, true, true);
  assert.deepEqual(undone.remove, ["delta"]);
  assert.deepEqual(undone.selectedMods, []);
});
