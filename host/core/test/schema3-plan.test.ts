import assert from "node:assert/strict";
import { test } from "node:test";
import type { Bundle, BundleMod } from "../src/bundle.ts";
import { authorNames, isAlpha, isExperimental, modMaturity, supportsFirmware, validateManifest } from "../src/mod/manifest.ts";
import { defaultSelection, makePlan, resolveSelection } from "../src/plan.ts";
import { device, firmwareInfo } from "../src/contract.ts";
import { install } from "../src/install.ts";

const mod = (id: string, extra: Record<string, unknown> = {}): BundleMod => ({
  manifest: validateManifest({
    schema: 3, sdk: "^1.0.0", id, name: id, version: "1.0.0",
    platforms: { zv902: "1.0.1600" },
    summary: "test", build: { preload: { src: ["main.c"] } }, ...extra,
  }),
  files: [],
});

function bundle(mods: BundleMod[], version = "0.3.0", sdk = "1.0.0"): Bundle {
  return { meta: { schema: 1, name: "tinkerglass", version, sdk, runtime: { files: [] }, mods },
    files: new Map(), source: "local" };
}

test("schema 3 requires an SDK SemVer range", () => {
  for (const sdk of [undefined, null, "", "not a range", 1])
    assert.throws(() => mod("broken", { sdk }), /sdk/);
  assert.throws(() => mod("broken", { tinkerglass: ">=0.3.0" }), /tinkerglass/);
  assert.equal(mod("valid", { sdk: ">=1.0.0 <2.0.0" }).manifest.schema, 3);
});

test("the index names the bundle's SDK, not the planning host's", async () => {
  // An older bundle stays installable from a newer host: the tgd it carries commits it and refuses an
  // index built for another SDK, so the host's own SDK in the index would block the install.
  const b = bundle([mod("example")], "0.3.0", "1.2.0");
  const plan = await makePlan(b, { mods: ["example"], bootStart: false }, null);
  assert.match(plan.index, /^sdk 1\.2\.0$/m);
});

test("schema 3 requires platforms mapping platform IDs to SemVer ranges", () => {
  for (const platforms of [
    undefined, null, {}, [], "zv902", [null], { zv902: 1 }, { zv902: "" }, { zv902: "not a range" },
    { "Goggles 3": "1.0.1600" }, { "zv902\n": "1.0.1600" },
  ]) assert.throws(() => mod("broken", { platforms }), /platforms/);
  assert.throws(() => mod("broken", { firmware: ["01.00.1600"] }), /firmware/);
  const m = mod("valid", { platforms: { zv902: ">=1.0.1600 <2.0.0", other: "2.0.1" } }).manifest;
  assert.equal(m.schema === 3 && m.platforms.zv902, ">=1.0.1600 <2.0.0");
});

test("schema 3 platform ranges match the firmware of that platform only", () => {
  const b = bundle([mod("example", { platforms: { zv902: ">=1.0.1600 <2.0.0", other: "2.0.1" } })]);
  for (const version of ["01.00.1600", "01.00.1700"])
    assert.deepEqual(resolveSelection(b, ["example"], version).warnings, []);
  for (const version of ["01.00.1500", "02.00.0001"])
    assert.throws(() => resolveSelection(b, ["example"], version), /not compatible/);
  const { manifest } = b.meta.mods[0];
  assert.ok(supportsFirmware(manifest, "other", "02.00.0001"));
  assert.ok(!supportsFirmware(manifest, "other", "01.00.1600"));
  assert.ok(!supportsFirmware(manifest, "unlisted", "01.00.1600"));
  assert.match(resolveSelection(b, ["example"], null).warnings.join("\n"), /compatibility cannot be checked/);
  const legacy = bundle([mod("legacy", { schema: 2, firmware: ["01.00.1600"] })]);
  assert.match(resolveSelection(legacy, ["legacy"], "01.00.1700").warnings.join("\n"), /was tested on firmware/);
});

test("an enum config field takes 2 to 24 options", () => {
  const enumMod = (n: number) => {
    const options = Array.from({ length: n }, (_, i) => `Option ${i}`);
    return mod("choices", { config: { pick: { type: "enum", label: "Pick", default: options[0], options } } });
  };
  assert.ok(enumMod(24));
  assert.throws(() => enumMod(25), /options/);
  assert.throws(() => enumMod(1), /options/);
});

test("an enum's options fit the goggles' reader in UTF-8 bytes, not only in characters", () => {
  const enumMod = (options: string[]) =>
    mod("choices", { config: { pick: { type: "enum", label: "Pick", default: options[0], options } } });
  // 24 options of 35 characters: 68 bytes each in UTF-8, 1655 with the separators
  const wide = Array.from({ length: 24 }, (_, i) => `${"é".repeat(33)}${String(i + 1).padStart(2, "0")}`);
  assert.throws(() => enumMod(wide), /bytes/);
  // the most the reader holds: 24 options of 63 bytes and 23 separators
  const most = Array.from({ length: 24 }, (_, i) => `${"é".repeat(30)}x${String(i + 1).padStart(2, "0")}`);
  assert.equal(new TextEncoder().encode(most.join("|")).length, 1535);
  assert.ok(enumMod(most));
  most[0] += "x";
  assert.throws(() => enumMod(most), /bytes/, "one byte more");
  assert.ok(enumMod(Array.from({ length: 24 }, (_, i) => `look ${String(i + 1).padStart(2, "0")} `.padEnd(60, "x"))), "24 of 60 ASCII characters");
});

test("an enum option fits the goggles' value of 95 UTF-8 bytes", () => {
  const enumMod = (options: string[]) =>
    mod("choices", { config: { pick: { type: "enum", label: "Pick", default: options[0], options } } });
  assert.ok(enumMod(["a", `${"é".repeat(47)}x`]), "95 bytes");
  assert.throws(() => enumMod(["a", "é".repeat(48)]), /bytes/, "96 bytes in 48 characters");
});

test("a plan whose settings file the goggles would cut is refused, on each platform", async () => {
  // mods that each pass every per-mod rule (7 enums of 60-character ASCII options stay under the 12 KiB manifest)
  const wide = (id: string, n: number) => mod(id, {
    platforms: { zv902: "1.0.1600", zv300: "1.0.900 || 1.0.1500" },
    config: Object.fromEntries(Array.from({ length: 7 }, (_, f) => {
      const options = Array.from({ length: n }, (_, i) => `${id} look ${String(f).padStart(2, "0")}.${String(i).padStart(2, "0")} `.padEnd(60, "x"));
      return [`look${f}`, { type: "enum", label: `Look ${f}`, default: options[0], options }];
    })),
  });
  // every supported firmware, so the N3's two layouts both
  for (const [platform, fw] of ["zv902", "zv300"].flatMap((p) => firmwareInfo(null, p).supported.map((v) => [p, v]))) {
    const ids = ["m1", "m2", "m3", "m4", "m5", "m6", "m7"];
    const plan = (n: number) => {
      const b = bundle(ids.map((id) => wide(id, n)));
      b.meta.flat = { files: [] };
      return makePlan(b, { mods: ids, bootStart: false }, fw, platform);
    };
    const fits = await plan(16);   // seven such mods were a valid plan with 16 options
    const size = fits.files.find((f) => f.path === device.files.settings)!.data.length;
    assert.ok(size <= device.limits.settings_file_max, `${platform} ${fw}: ${size}`);
    await assert.rejects(plan(24), /settings.*bytes/, `${platform} ${fw}: 24 options each`);
  }
});

test("install preflights SDK and firmware before any device operation", async () => {
  let operations = 0;
  const unexpected = async (): Promise<never> => { operations++; throw new Error("unexpected device operation"); };
  const dev = { label: "unused", sh: unexpected, push: unexpected, pull: unexpected };
  const b = bundle([mod("example")]);
  await assert.rejects(install(dev, bundle([mod("example")], "0.3.0", "2.0.0"), { mods: ["example"], bootStart: false }, {
    firmware: firmwareInfo("01.00.1600"), log: () => {},
  }), /requires mod SDK/);
  for (const version of [null, "01.00.1700"]) {
    await assert.rejects(install(dev, b, { mods: ["example"], bootStart: false }, {
      firmware: firmwareInfo(version), log: () => {},
    }), version === null ? /known firmware version/ : /not compatible/);
  }
  assert.equal(operations, 0);
});

test("schema 3 validates structured authors and maturity while accepting legacy metadata", () => {
  const author = { name: "Ada", email: "ada@example.org", github: "https://github.com/ada",
    x: "https://x.example/ada", mastodon: "https://social.example/@ada", website: "https://ada.example", discord: "https://discord.example/ada" };
  const modern = mod("alpha", { authors: [author], maturity: "beta" }).manifest;
  assert.deepEqual(authorNames(modern), ["Ada"]);
  assert.equal(modMaturity(modern), "beta");
  assert.equal(isExperimental(modern), true);
  assert.equal(isAlpha(modern), false);
  assert.equal(isAlpha(mod("alpha", { maturity: "alpha" }).manifest), true);
  const legacy = mod("legacy", { authors: ["Ada"] }).manifest;
  assert.deepEqual(authorNames(legacy), ["Ada"]);
  assert.equal(modMaturity(mod("stable").manifest), "stable");
  for (const extra of [
    { maturity: "experimental" },
    { authors: [null] }, { authors: [{ name: "" }] }, { authors: [{ name: "Ada", email: "bad" }] },
    { authors: [{ name: "Ada", github: "javascript:alert(1)" }] }, { authors: [{ name: "Ada", discord: "https://u:p@example.org" }] },
    { authors: [{ name: "Ada", website: ["https://example.org"] }] },
  ]) assert.throws(() => mod("broken", extra));
});

test("schema 3 rejects experimental and schema 2 retains its legacy behavior", () => {
  for (const extra of [{ experimental: true }, { experimental: false }, { maturity: "alpha", experimental: true }])
    assert.throws(() => mod("legacy", extra), /experimental/);
  const legacy = validateManifest({
    schema: 2, id: "legacy", name: "legacy", version: "1.0.0", summary: "test",
    experimental: true, build: { preload: { src: ["main.c"] } },
  });
  assert.equal(modMaturity(legacy), "alpha");
  assert.equal(isExperimental(legacy), true);
});

test("beta can be selected by default; alpha and end-of-life cannot", () => {
  const mods = ["stable", "alpha", "beta", "eol"].map((maturity) => mod(`mod_${maturity}`, { default: true, maturity }));
  const b = bundle(mods);
  assert.deepEqual(defaultSelection(b), ["mod_stable", "mod_beta"]);
  assert.match(resolveSelection(b, ["mod_eol"], null).warnings.join("\n"), /end-of-life/);
});

test("schema 3 selection validates versions, requirements and conflicts", () => {
  const alpha = mod("alpha", { requires: { beta: "^2.0.0" }, conflicts: { gamma: "<2.0.0" } });
  const beta = mod("beta", { version: "2.0.0" });
  assert.throws(() => resolveSelection(bundle([alpha, beta]), ["alpha"], null), /select it first/);
  assert.doesNotThrow(() => resolveSelection(bundle([alpha, beta], "0.3.0-pr-1"), ["alpha", "beta"], null));
  assert.doesNotThrow(() => resolveSelection(bundle([alpha, beta], "0.4.0"), ["alpha", "beta"], null));
  assert.doesNotThrow(() => resolveSelection(bundle([alpha, beta], "0.3.0", "1.5.0"), ["alpha", "beta"], null));
  assert.throws(() => resolveSelection(bundle([alpha, beta], "0.3.0", "2.0.0"), ["alpha", "beta"], null), /requires mod SDK/);
  assert.throws(() => resolveSelection(bundle([alpha, mod("beta")]), ["alpha", "beta"], null), /requires beta/);
  assert.throws(() => resolveSelection(bundle([alpha, beta, mod("gamma")]), ["alpha", "beta", "gamma"], null), /conflicts with gamma/);
  assert.throws(() => resolveSelection(bundle([alpha, alpha]), ["alpha"], null), /duplicate mod id/);
});

test("schema 2 requirements remain automatic", () => {
  const legacy: BundleMod = {
    manifest: validateManifest({ schema: 2, id: "legacy", name: "legacy", version: "1.0.0", summary: "test",
      requires: ["beta"], build: { preload: { src: ["main.c"] } } }),
    files: [],
  };
  assert.deepEqual(resolveSelection(bundle([legacy, mod("beta")]), ["legacy"], null).mods.map((item) => item.manifest.id),
    ["legacy", "beta"]);
});

test("schema 2 retains legacy versions, authors, defaults and array conflicts", () => {
  const legacy = (id: string, extra: Record<string, unknown> = {}): BundleMod => ({
    manifest: validateManifest({ schema: 2, id, name: id, version: "legacy-1", summary: "test",
      authors: ["Ada <ada@example.org>"], default: true, build: { preload: { src: ["main.c"] } }, ...extra }),
    files: [],
  });
  const alpha = legacy("alpha", { requires: ["beta"], conflicts: ["gamma", "old_name"] });
  const beta = legacy("beta", { experimental: false });
  const gamma = legacy("gamma", { experimental: true });
  const b = bundle([alpha, beta, gamma], "legacy-platform");
  assert.deepEqual(authorNames(alpha.manifest), ["Ada <ada@example.org>"]);
  assert.deepEqual([alpha, beta, gamma].map(({ manifest }) => modMaturity(manifest)), ["stable", "stable", "alpha"]);
  assert.deepEqual(defaultSelection(b), ["alpha", "beta"]);
  assert.deepEqual(resolveSelection(b, ["alpha"], null).mods.map(({ manifest }) => manifest.id), ["alpha", "beta"]);
  assert.throws(() => resolveSelection(b, ["alpha", "gamma"], null), /alpha conflicts with gamma/);
});
