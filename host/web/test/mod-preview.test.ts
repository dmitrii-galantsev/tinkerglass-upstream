import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { registerHooks } from "node:module";
import { test } from "node:test";
import { compileModule } from "svelte/compiler";
import ts from "typescript";
import { device, firmwareInfo } from "#core/contract.ts";
import { readBundle, sha256Hex, writeBundle, type Bundle, type BundleMeta } from "#core/bundle.ts";
import { validateManifest, type Manifest } from "#core/mod/manifest.ts";
import { writeModRelease, type ModReleaseMeta } from "#core/mod/release.ts";
import { buildSelectionKey, type SelectedBuild } from "../src/lib/mod-catalog.ts";
import type { BuildDescriptor } from "#core/mod/builds.ts";
import type { ControlLink } from "#core/link.ts";

const SHA = "a".repeat(40);
const REPO = "https://github.com/owner/example";

async function loadApp() {
  const appUrl = new URL("../src/lib/app.svelte.ts", import.meta.url);
  const linkUrl = new URL("../../core/src/link.ts", import.meta.url);
  const moduleUrl = (source: string) => ({ url: `data:text/javascript,${encodeURIComponent(source)}`, shortCircuit: true });
  const hook = registerHooks({
    resolve(specifier, context, next) {
      if (context.parentURL === appUrl.href) {
        if (specifier === "$app/paths") return moduleUrl("export const asset = (p) => p;");
        if (specifier === "./site.ts")
          return moduleUrl('export const SOURCE = "preview", BUNDLE_PATH = "", BUNDLE_SHA256 = null, PREVIEW_PR = undefined;');
        if (specifier === "./update.svelte.ts") return moduleUrl('export const BUSY_LOCK = "test";');
        if (specifier === "./connection.svelte.ts") return moduleUrl("export const connection = {};");
        if (specifier === "#core/link.ts") return moduleUrl(`export * from ${JSON.stringify(linkUrl.href)};
          export const connectControl = (usb) => usb.fixtureLink;`);
        if (specifier === "#core/install.ts")
          return moduleUrl(`export const enterUsbMode = async (d) => d;
            export const maybeEnterUsbMode = async (d) => d;
            export const install = async () => globalThis.__tgFakeInstallResult
              ?? { ok: false, plan: null, status: null, rolledBack: false, error: "no fake install" };
            export const reloadSession = async () => ({ ok: true, status: null });
            export const setBootStart = async () => {};
            export const setSafeMode = async () => {};
            export const startSession = async () => ({ ok: true, status: null });
            export const uninstall = async () => {};`);
        if (specifier === "./mod-builds.ts")
          return moduleUrl(`export const features = async () => ({ builds: true, discover: true });
            export const downloadBrowserBuild = async (build) => {
              const archive = globalThis.__tgPreviewDownloads?.[build.repository + "@" + build.commit];
              if (!archive) throw new Error("missing preview archive " + build.commit);
              return archive;
            };`);
        if (specifier === "./mod-proxy.ts")
          return moduleUrl(`export const downloadBrowserMod = async () => { throw new Error("unexpected release download"); };
            export const downloadSelectedMod = async () => { throw new Error("unexpected release download"); };
            export const trustedMod = async () => true;`);
      }
      return next(specifier, context);
    },
    load(url, context, next) {
      if (url.startsWith("file:") && /\.c?js$/.test(url) && (context.format ?? "commonjs") === "commonjs")
        return { format: "commonjs", source: readFileSync(new URL(url)), shortCircuit: true };
      if (url !== appUrl.href) return next(url, context);
      const plain = ts.transpileModule(readFileSync(appUrl, "utf8"), {
        compilerOptions: { target: ts.ScriptTarget.ESNext, module: ts.ModuleKind.ESNext },
      }).outputText;
      return { source: compileModule(plain, { generate: "client" }).js.code, format: "module", shortCircuit: true };
    },
  });
  try { return { app: (await import("../src/lib/app.svelte.ts")).app }; }
  finally { hook.deregister(); }
}

async function siteBundle(): Promise<Bundle> {
  const data = new TextEncoder().encode("runtime");
  const hash = await sha256Hex(data);
  const entries = [
    { path: device.files.tgd, mode: "0755" as const, label: "exec" as const },
    { path: device.files.usbd, mode: "0755" as const, label: "exec" as const },
    { path: device.files.loader, mode: "0644" as const, label: "lib" as const },
    { path: device.files.boot_rc, mode: "0644" as const, label: "file" as const },
  ].map((file) => ({ ...file, size: data.length, sha256: hash }));
  const meta: BundleMeta = {
    schema: 2, name: "tinkerglass", version: "0.5.0", sdk: device.sdk, runtime: { files: entries }, mods: [],
  };
  return readBundleFrom(writeBundle(meta, new Map(entries.map((entry) => [entry.path, data]))));
}

async function readBundleFrom(bytes: Uint8Array): Promise<Bundle> {
  return readBundle(bytes, "preview");
}

async function modArchive(version = "1.0.0", summary = "Test mod"): Promise<{ archive: Uint8Array; manifest: Extract<Manifest, { schema: 3 }> }> {
  const data = new TextEncoder().encode("library");
  const path = "mods/alpha/alpha.so";
  const manifest = validateManifest({
    schema: 3, id: "alpha", name: "Alpha", version, summary, sdk: "^1.0.0",
    platforms: { zv902: "1.0.1600" }, build: { preload: { src: ["main.c"] } },
  }) as Extract<Manifest, { schema: 3 }>;
  const meta: ModReleaseMeta = {
    schema: 1, sdk: device.sdk, manifest,
    files: [{ path, size: data.length, sha256: await sha256Hex(data), mode: "0644", label: "lib" }],
  };
  return { archive: writeModRelease(meta, new Map([[path, data]])), manifest };
}

function modDescriptor(manifest: Extract<Manifest, { schema: 3 }>, archive: Uint8Array): BuildDescriptor {
  return {
    schema: 1, repository: REPO, commit: SHA, kind: "mod",
    run: { id: 1, event: "pull_request", url: `${REPO}/actions/runs/1`, createdAt: "2026-01-01T00:00:00Z" },
    artifact: { id: 2, name: "mod", expiresAt: "2026-01-15T00:00:00Z" },
    sha256: createHash("sha256").update(archive).digest("hex"), size: archive.length,
    cachedAt: "2026-01-01T00:00:00Z",
    mod: { manifest, sdk: device.sdk, panel: false },
  };
}

function selection(build: BuildDescriptor, mods: string[] = []): SelectedBuild {
  return {
    key: buildSelectionKey(build), build,
    label: build.kind === "platform" ? "PR #2 · owner/example @ aaaaaaa" : "owner/example @ aaaaaaa", mods,
  };
}

async function platformArchive(version: string, sdk = device.sdk, full = false, mods: string[] = []): Promise<Uint8Array> {
  const data = new TextEncoder().encode("runtime");
  const hash = await sha256Hex(data);
  const entries = [
    { path: device.files.tgd, mode: "0755" as const, label: "exec" as const },
    { path: device.files.usbd, mode: "0755" as const, label: "exec" as const },
    { path: device.files.loader, mode: "0644" as const, label: "lib" as const },
    { path: device.files.boot_rc, mode: "0644" as const, label: "file" as const },
  ].map((file) => ({ ...file, size: data.length, sha256: hash }));
  const files = new Map(entries.map((entry) => [entry.path, data]));
  const meta: BundleMeta = {
    schema: 2, name: "tinkerglass", version, sdk, runtime: { files: entries }, mods: [],
  };
  if (full) {
    for (const id of mods) {
      const mod = new TextEncoder().encode(`mod-${id}`);
      const modSha = await sha256Hex(mod);
      const manifest = validateManifest({
        schema: 3, id, name: id[0].toUpperCase() + id.slice(1), version: "1.0.0", summary: "test",
        sdk: "^1.0.0", platforms: { zv902: "1.0.1600" }, build: { preload: { src: ["main.c"] } },
      });
      const modFiles = [{ path: `mods/${id}/${id}.so`, mode: "0644" as const, label: "lib" as const,
        size: mod.length, sha256: modSha }];
      meta.mods.push({ manifest, files: modFiles });
      files.set(`mods/${id}/${id}.so`, mod);
    }
  }
  return writeBundle(meta, files);
}

function platformDescriptor(version: string, sdk = device.sdk, mods: string[] = [], archive?: Uint8Array): BuildDescriptor {
  return {
    schema: 1, repository: REPO, commit: SHA, kind: "platform",
    run: { id: 3, event: "pull_request", url: `${REPO}/actions/runs/3`, createdAt: "2026-01-01T00:00:00Z" },
    artifact: { id: 4, name: "bundle-full", expiresAt: "2026-01-15T00:00:00Z" },
    sha256: archive ? createHash("sha256").update(archive).digest("hex") : "b".repeat(64), size: archive?.length ?? 1,
    cachedAt: "2026-01-01T00:00:00Z",
    platform: {
      version, sdk,
      mods: mods.map((id) => ({ id, name: id, version: "1.0.0", summary: "test", maturity: "stable" as const })),
    },
  };
}

function prepareApp(app: any, bundle: Bundle, downloads: Record<string, Uint8Array>) {
  app.bundle = bundle;
  app.allowUntrusted = true;
  app.fw = firmwareInfo("01.00.1600");
  app.status = null;
  app.g = { status: async () => null } as never;
  app.link = {} as ControlLink;
  app.dev = null;
  app.platformTrial = null;
  (globalThis as Record<string, unknown>).__tgPreviewDownloads = downloads;
}

test("previewMarketplace plans a mod build as a local release", async () => {
  const { app } = await loadApp();
  const bundle = await siteBundle();
  const { archive, manifest } = await modArchive();
  const build = modDescriptor(manifest, archive);
  prepareApp(app, bundle, { [`${REPO}@${SHA}`]: archive });
  const preview = await app.previewMarketplace([], [], [], undefined, [], [selection(build)]);
  assert.equal(preview.ramOnly, false);
  assert.equal(preview.downgrade, null);
  assert.deepEqual(preview.prepared.plan.mods.map((mod) => mod.manifest.id), ["alpha"]);
  assert.deepEqual(preview.builds.map((item) => [item.modId, item.commit]), [["alpha", SHA]]);
  const change = preview.prepared.changes.find((item) => item.id === "alpha");
  assert.ok(change?.to?.localSha256);
  assert.equal(preview.platformTrial, undefined);
});

test("previewMarketplace makes a platform build RAM-only with in-tree mods", async () => {
  const { app } = await loadApp();
  const bundle = await siteBundle();
  const full = await platformArchive("0.5.0-pr-2-ca94d2f", device.sdk, true, ["alpha"]);
  const platform = platformDescriptor("0.5.0-pr-2-ca94d2f", device.sdk, ["alpha"], full);
  prepareApp(app, bundle, { [`${REPO}@${SHA}`]: full });
  const preview = await app.previewMarketplace([], [], [], undefined, [], [selection(platform, ["alpha"])]);
  const { readInstalledModsFrom } = await import("#core/mod/installed.ts");
  const plan = preview.prepared.plan;
  const status = { installed: true, version: plan.version, dir: plan.dir, ram: true,
    mods: [{ id: "alpha", version: "1.0.0", kind: "mod" }] };
  const installed = await readInstalledModsFrom(async () => status as never, async (path) => {
    if (path.endsWith(`/${device.files.index}`)) return plan.index;
    const file = plan.files.find(f => path.endsWith(`/${plan.dir}/${f.path}`));
    assert.ok(file);
    return new TextDecoder().decode(file.data);
  });
  assert.equal(installed?.origins?.platform?.commit, SHA);
  assert.equal(installed?.origins?.mods.alpha?.run, 3);
  assert.equal(preview.ramOnly, true);
  assert.equal(preview.downgrade, null);
  assert.equal(preview.prepared.plan.version, "0.5.0-pr-2-ca94d2f");
  assert.deepEqual(preview.prepared.plan.mods.map((mod) => mod.manifest.id), ["alpha"]);
  assert.deepEqual(preview.builds.map((item) => item.modId), [null, "alpha"]);
  assert.equal(preview.platformTrial?.build.commit, SHA);
  assert.deepEqual(preview.platformTrial?.mods, ["alpha"]);
});

test("install refuses a RAM-only platform plan without ram", async () => {
  const { app } = await loadApp();
  const bundle = await siteBundle();
  prepareApp(app, bundle, {});
  app.dev = { sh: async () => ({ out: "TG_NO_TGD", code: 0 }), close: async () => {} } as never;
  app.usb = null;
  app.link = null;
  app.g = null;
  app.devMode = false;
  app.legacy = null;
  app.screen = "marketplace";
  await app.install([], {
    ram: false,
    marketplace: { snapshot: null, ramOnly: true, prepared: { plan: { mods: [], files: [] }, changes: [], bundle }, changes: [] } as never,
  });
  assert.match(app.error ?? "", /platform builds can only be tried until restart/);
});

test("a RAM platform install sets platformTrial; a persistent install clears it", async () => {
  const { app } = await loadApp();
  const bundle = await siteBundle();
  const full = await platformArchive("0.5.0-pr-2-ca94d2f", device.sdk, true, ["alpha"]);
  const platform = platformDescriptor("0.5.0-pr-2-ca94d2f", device.sdk, ["alpha"], full);
  prepareApp(app, bundle, { [`${REPO}@${SHA}`]: full });
  const plainPreview = await app.previewMarketplace([], [], [], undefined, [], []);
  prepareApp(app, bundle, { [`${REPO}@${SHA}`]: full });
  const platformPreview = await app.previewMarketplace([], [], [], undefined, [], [selection(platform, ["alpha"])]);
  const status = { installed: true, version: "0.5.0-pr-2-ca94d2f", mods: [], session: { running: true }, armed: false };
  (globalThis as Record<string, unknown>).__tgFakeInstallResult = { ok: true, plan: platformPreview.prepared.plan, status, rolledBack: false };
  const fakeDev = { sh: async () => ({ out: "TG_NO_TGD", code: 0 }), close: async () => {} };
  app.dev = fakeDev as never;
  app.g = null;
  app.link = null;
  app.usb = null;
  await app.install(["alpha"], { ram: true, marketplace: platformPreview });
  assert.equal(app.error, null);
  assert.deepEqual(app.platformTrial, platformPreview.platformTrial);
  assert.ok(app.platformTrial);

  app.dev = fakeDev as never;
  app.g = null;
  app.link = null;
  app.usb = null;
  await app.install([], { ram: false, marketplace: plainPreview });
  assert.equal(app.error, null);
  assert.equal(app.platformTrial, null);
});

test("previewMarketplace handles core-only platform builds and refuses mismatches", async () => {
  const { app } = await loadApp();
  const bundle = await siteBundle();
  const core = await platformArchive("0.5.0-pr-2-ca94d2f");
  const platform = platformDescriptor("0.5.0-pr-2-ca94d2f", device.sdk, [], core);
  prepareApp(app, bundle, { [`${REPO}@${SHA}`]: core });
  const preview = await app.previewMarketplace([], [], [], undefined, [], [selection(platform)]);
  assert.equal(preview.ramOnly, true);
  assert.deepEqual(preview.builds.map((item) => item.modId), [null]);
  assert.deepEqual(preview.platformTrial?.mods, []);
  assert.deepEqual(preview.prepared.plan.mods.map((mod) => mod.manifest.id), []);

  app.allowUntrusted = false;
  await assert.rejects(app.previewMarketplace([], [], [], undefined, [], [selection(platform)]),
    /Developer setting for untrusted mods/);
  app.allowUntrusted = true;

  const wrongSdk = await platformArchive("0.5.0-pr-2-ca94d2f", "9.9.9");
  const wrongPlatform = platformDescriptor("0.5.0-pr-2-ca94d2f", "9.9.9", [], wrongSdk);
  prepareApp(app, bundle, { [`${REPO}@${SHA}`]: wrongSdk });
  await assert.rejects(app.previewMarketplace([], [], [], undefined, [], [selection(wrongPlatform)]),
    /This platform build uses SDK 9\.9\.9/);

  const { archive, manifest } = await modArchive();
  const descriptor = modDescriptor(manifest, archive);
  const changedManifest = { ...manifest, summary: "Different" };
  prepareApp(app, bundle, { [`${REPO}@${SHA}`]: archive });
  await assert.rejects(app.previewMarketplace([], [], [], undefined, [],
    [selection({ ...descriptor, mod: { ...descriptor.mod!, manifest: changedManifest } })]), /does not match the descriptor/);
});
