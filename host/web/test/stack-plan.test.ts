import assert from "node:assert/strict";
import { test } from "node:test";
import type { Bundle } from "#core/bundle.ts";
import type { InstalledMod } from "#core/mod/installed.ts";
import type { Manifest } from "#core/mod/manifest.ts";
import type { KnownMod } from "#core/mod/proxy.ts";
import { planRows, platformVerb, siteSource, summarize, verbFor, type Source } from "../src/lib/stack-plan.ts";
import { changeAction } from "../src/lib/mod-review.ts";

const ORG = "https://github.com/tinkerglass-org";
const manifest = (id: string, version: string) => ({ schema: 3, id, name: id, version, summary: id }) as unknown as Manifest;
const bundled = (...mods: [string, string][]) => mods.map(([id, version]) => ({ manifest: manifest(id, version), files: [] }));
const local = (id: string, version: string) => ({ id, version, release: null, local: { sha256: "0", meta: { manifest: manifest(id, version) } } }) as unknown as InstalledMod;
const released = (id: string, version: string, source: string) =>
  ({ id, version, release: { identity: { source, tag: `v${version}` }, manifest: manifest(id, version), files: [] } }) as unknown as InstalledMod;
const known = (id: string, version: string, url: string) => ({ id, version, tag: `v${version}`, source: { url }, manifest: manifest(id, version) }) as unknown as KnownMod;
const source = (kind: Source["kind"]): Source => ({ kind, repository: "o/r", href: "https://github.com/o/r" });

test("a verb says what happens to the version, build numbers included", () => {
  const fork = { kind: "fork" as const };
  assert.equal(verbFor(null, { version: "1.0.0", source: source("fork") }), "Install");
  assert.equal(verbFor({ version: "0.5.18", ...fork }, { version: "0.5.13+tg.1", source: source("fork") }), "Downgrade");
  assert.equal(verbFor({ version: "0.9.0+tg.38", ...fork }, { version: "0.9.0+tg.36", source: source("fork") }), "Downgrade");
  assert.equal(verbFor({ version: "0.9.0+tg.9", ...fork }, { version: "0.9.0+tg.36", source: source("fork") }), "Upgrade");
  assert.equal(verbFor({ version: "1.0.0", ...fork }, { version: "1.0.0", source: source("fork") }), "Reinstall");
  assert.equal(verbFor({ version: "0.5.18", ...fork }, { version: "0.4.0", source: source("original") }), "Switch");
  assert.equal(changeAction({ id: "analog", action: "update", from: { version: "0.9.0+tg.38" }, to: { version: "0.9.0+tg.36" } } as never), "downgrade");
});

test("a mod's source is its repository and whether the pin is a release", () => {
  const at = (url: string, ref: string | null) => siteSource({ id: "m", path: null, last: null, source: { url, ref, rev: "abc" } }, "https://github.com/me/tg", null);
  assert.equal(at(`${ORG}/mod`, "v1.2.0").kind, "original");
  assert.equal(at(`${ORG}/mod`, "users/me/topic").kind, "unreleased");
  assert.deepEqual(at("https://github.com/me/mod", "users/me/topic"), { kind: "fork", repository: "me/mod", href: "https://github.com/me/mod/tree/abc" });
  const tree = (repo: string) => siteSource({ id: "m", path: "mods/m", source: null, last: { repo } }, "https://github.com/me/tg", "abc");
  assert.equal(tree(`${ORG}/tinkerglass`).kind, "original");
  assert.deepEqual(tree("https://github.com/me/tg"), { kind: "fork", repository: "me/tg", href: "https://github.com/me/tg/tree/abc/mods/m" });
});

test("each mod is one row; a release is offered only where it differs", () => {
  const kinds: Record<string, Source["kind"]> = { list: "original", analog: "fork" };
  const rows = planRows(bundled(["list", "1.2.0"], ["analog", "0.9.0+tg.38"]),
    [local("analog", "0.9.0+tg.36"), released("scope", "0.2.0", "https://github.com/other/scope"), { id: "ancient", version: "0.1.0", release: null }],
    [known("list", "1.2.0", `${ORG}/list`), known("analog", "0.9.0", `${ORG}/analog`), known("scope", "0.2.1", "https://github.com/other/scope"), known("new", "1.0.0", "https://github.com/x/new")],
    (id) => source(kinds[id]));
  assert.deepEqual(rows.map((row) => [row.id, row.installed?.kind ?? null, row.outdated, row.candidates.map((c) => `${c.version} ${c.source.kind}`)]), [
    ["list", null, false, ["1.2.0 original"]],
    ["analog", "fork", false, ["0.9.0+tg.38 fork", "0.9.0 original"]],
    ["scope", "other", false, ["0.2.1 other"]],
    ["ancient", null, true, []],
  ]);
  const newer = planRows(bundled(["list", "1.2.0"]), [], [known("list", "1.3.0", `${ORG}/list`)], () => source("original"));
  assert.deepEqual(newer[0].candidates.map((c) => c.version), ["1.2.0", "1.3.0"]);
});

test("which platform is newer follows from its modules, not from its name", () => {
  const bundle = { meta: { version: "0.5.0-dev-2c356c55", mods: bundled(["core.hub", "1.0.0"], ["core.menu", "1.1.2"], ["network", "0.5.13+tg.1"]) } } as unknown as Bundle;
  const on = (version: string, ...mods: InstalledMod[]) => ({ version, mods });
  assert.equal(platformVerb(bundle, null), "Install");
  assert.equal(platformVerb(bundle, on("0.5.0-dev-2c356c55")), "Keep");
  assert.equal(platformVerb(bundle, on("0.5.0-dev-e535aa884"), [{ id: "core.hub", version: "1.1.0" }]), "Downgrade");
  assert.equal(platformVerb(bundle, on("0.5.0-dev-e535aa884", local("network", "0.5.18"))), "Downgrade");
  assert.equal(platformVerb(bundle, on("0.5.0-dev-01234567"), [{ id: "core.menu", version: "1.1.0" }]), "Upgrade");
  assert.equal(platformVerb(bundle, on("0.5.0-dev-01234567"), [{ id: "core.menu", version: "1.1.2" }]), "Switch");
  assert.equal(platformVerb(bundle, on("0.4.0", released("network", "9.0.0", `${ORG}/network`))), "Switch", "a release is not the build's");
});

test("the button's line counts each verb", () => {
  assert.equal(summarize([]), "");
  assert.equal(summarize(["Install"]), "Install 1 mod");
  assert.equal(summarize(["Uninstall", "Upgrade", "Upgrade"]), "Upgrade 2 mods, uninstall 1");
});
