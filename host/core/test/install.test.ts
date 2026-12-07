// End-to-end install flow against fake goggles (host tgd + fake dji_glasses).
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readlinkSync, rmSync, statSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../testing.ts";
import { fileURLToPath } from "node:url";
import { buildHostTgd, fakeEnv, makeFakeRoot } from "../../../device/runtime/tgd/test/hostbuild.ts";
import { readBundle, sha256Hex, writeBundle, type BundleMeta, type FileEntry } from "../src/bundle.ts";
import { firmwareInfo } from "../src/contract.ts";
import { status } from "../src/tgd.ts";
import { install, reloadSession, setBootMode, startSession, uninstall } from "../src/install.ts";
import { isRunning, sessionView } from "../src/session.ts";
import { validateManifest } from "../src/mod/manifest.ts";
import { FakeGoggles } from "./fake.ts";
import { tmpDir } from "../../leftovers.ts";
import { connected } from "../src/selinux.ts";
import { planLocalMods, planMarketplace } from "../src/mod-plan.ts";
import { readInstalledLocalMod, readInstalledMods } from "../src/mod-installed.ts";
import { readModRelease, writeModRelease, type ModReleaseMeta } from "../src/mod/release.ts";
import { githubModSource } from "../src/mod/source.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");
const TMP = tmpDir("install-");
const TGD = join(TMP, "tgd");
const roots: string[] = [];
before(() => buildHostTgd(REPO, TGD));
after(() => {
  for (const r of roots) spawnSync(TGD, ["stop"], { env: fakeEnv(r) });
  rmSync(TMP, { recursive: true, force: true });
});

const fw = firmwareInfo("01.00.1600");
const quiet = () => {};

async function bundle(version: string) {
  const files = new Map<string, Uint8Array>();
  const entry = async (path: string, data: Uint8Array, label: FileEntry["label"], mode: FileEntry["mode"] = "0644") => {
    files.set(path, data);
    return { path, sha256: await sha256Hex(data), size: data.length, mode, label } satisfies FileEntry;
  };
  const txt = (s: string) => new TextEncoder().encode(s);
  const meta: BundleMeta = {
    schema: 1, name: "tinkerglass", version, sdk: "1.0.0",
    runtime: {
      files: [
        await entry("bin/tgd", new Uint8Array(readFileSync(TGD)), "exec", "0755"),   // the host build runs "on the device"
        await entry("lib/loader.so", txt("loader"), "lib"),
        await entry("boot.rc", txt("boot rc"), "file"),
      ],
    },
    mods: [
      {
        manifest: validateManifest({ schema: 2, id: "core.display", name: "Display", version, summary: "s", build: { preload: { src: ["d.c"] } } }),
        files: [await entry("core/display.so", txt("display " + version), "lib")],
      },
      {
        manifest: validateManifest({
          schema: 2, id: "background", name: "Background", version, summary: "s", default: true,
          build: { preload: { src: ["b.c"] } }, config: { enabled: { type: "bool", label: "on", default: true } },
        }),
        files: [await entry("mods/background/background.so", txt("bg " + version), "lib")],
      },
    ],
  };
  return readBundle(writeBundle(meta, files), "official");
}

/** Stock-booted fake goggles (enforcing), not yet connected. */
function stock() {
  const root = mkdtempSync(join(TMP, "root-"));
  makeFakeRoot(root);
  roots.push(root);
  return new FakeGoggles(root);
}

/** Connected as tg and the app connect (permissive from then on). */
async function goggles() {
  const dev = stock();
  await connected(dev);
  return dev;
}

test("marketplace install, local RAM composition and removal preserve provenance and configuration", async () => {
  const dev = await goggles();
  const base = await bundle("0.1.1");
  const usbd = new TextEncoder().encode("usbd");
  const entry: FileEntry = { path: "bin/tg-usbd", sha256: await sha256Hex(usbd), size: usbd.length, mode: "0755", label: "exec" };
  const platform = { ...base, files: new Map([...base.files, [entry.path, usbd]]),
    meta: { ...base.meta, runtime: { files: [...base.meta.runtime.files, entry] },
      mods: base.meta.mods.filter((mod) => mod.manifest.id.startsWith("core.")) } };
  const manifest = validateManifest({
    schema: 3, id: "alpha", name: "Alpha", version: "1.0.0", summary: "test",
    platforms: { zv902: "1.0.1600" },
    sdk: "^1.0.0", build: { preload: { src: ["main.c"] } },
  });
  const bytes = new TextEncoder().encode("alpha");
  const file: FileEntry = { path: "mods/alpha/alpha.so", sha256: await sha256Hex(bytes), size: bytes.length, mode: "0644", label: "lib" };
  const meta: ModReleaseMeta = { schema: 1, sdk: device.sdk, manifest, files: [file] };
  const archive = writeModRelease(meta, new Map([[file.path, bytes]]));
  const source = githubModSource("https://github.com/owner/tinkerglass-mod-alpha");
  const release = { source, archive, tag: "v1.0.0", releaseId: 1, assetId: 2,
    digest: await sha256Hex(archive), mod: await readModRelease(archive, "v1.0.0") };
  const initial = await planMarketplace(platform, null, [source], [], fw.version, async () => release, async () => release);
  const first = await install(dev, initial.bundle, { mods: ["alpha"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(first.ok, true, first.error);
  const snapshot = await readInstalledMods(dev);
  assert.equal(snapshot?.mods[0].release?.identity.sha256, release.digest);
  const localDev = await goggles();
  const localBase = await install(localDev, initial.bundle, { mods: ["alpha"], bootStart: false },
    { firmware: fw, target: "vendor", log: quiet });
  assert.equal(localBase.ok, true, localBase.error);
  const localManifest = validateManifest({
    schema: 3, id: "beta", name: "Beta", version: "1.0.0", summary: "test",
    platforms: { zv902: "1.0.1600" },
    sdk: "^1.0.0", build: { preload: { src: ["main.c"] } },
  });
  const localBytes = new TextEncoder().encode("local beta");
  const localFile: FileEntry = { path: "mods/beta/beta.so", sha256: await sha256Hex(localBytes),
    size: localBytes.length, mode: "0644", label: "lib" };
  const localBundle = { ...platform, source: "local" as const,
    files: new Map([...platform.files, [localFile.path, localBytes]]),
    meta: { ...platform.meta, mods: [...platform.meta.mods, { manifest: localManifest, files: [localFile] }] } };
  const gammaManifest = validateManifest({
    schema: 3, id: "gamma", name: "Gamma", version: "1.0.0", summary: "test",
    platforms: { zv902: "1.0.1600" },
    sdk: "^1.0.0", requires: { beta: "^1.0.0" }, build: { preload: { src: ["main.c"] } },
  });
  const gammaBytes = new TextEncoder().encode("gamma");
  const gammaFile: FileEntry = { path: "mods/gamma/gamma.so", sha256: await sha256Hex(gammaBytes),
    size: gammaBytes.length, mode: "0644", label: "lib" };
  const gammaMeta: ModReleaseMeta = { schema: 1, sdk: device.sdk, manifest: gammaManifest, files: [gammaFile] };
  const gammaArchive = writeModRelease(gammaMeta, new Map([[gammaFile.path, gammaBytes]]));
  const gammaSource = githubModSource("https://github.com/owner/tinkerglass-mod-gamma");
  const gamma = { source: gammaSource, archive: gammaArchive, tag: "v1.0.0", releaseId: 3, assetId: 4,
    digest: await sha256Hex(gammaArchive), mod: await readModRelease(gammaArchive, "v1.0.0") };
  const localPlan = await planLocalMods(localBundle, await readInstalledMods(localDev), ["beta"], fw.version,
    async () => release, undefined, { sources: [gammaSource], readLatest: async () => gamma });
  assert.deepEqual(localPlan.changes.map((change) => [change.id, change.action]),
    [["alpha", "keep"], ["gamma", "add"], ["beta", "add-local"]]);
  const localTry = await install(localDev, localPlan.bundle, { mods: ["alpha", "gamma", "beta"], bootStart: false },
    { firmware: fw, target: "ram", log: quiet });
  assert.equal(localTry.ok, true, localTry.error);
  const localSnapshot = await readInstalledMods(localDev);
  assert.equal(localSnapshot?.ram, true);
  assert.equal(localSnapshot?.mods.find((mod) => mod.id === "alpha")?.release?.identity.sha256, release.digest);
  assert.equal(localSnapshot?.mods.find((mod) => mod.id === "gamma")?.release?.identity.sha256, gamma.digest);
  assert.equal(localSnapshot?.mods.find((mod) => mod.id === "beta")?.release, null);
  const repeated = await planLocalMods(localBundle, localSnapshot, ["beta"], fw.version,
    async (source) => source.url === gammaSource.url ? gamma : release);
  assert.deepEqual(repeated.changes.map((change) => [change.id, change.action]),
    [["alpha", "keep"], ["gamma", "keep"], ["beta", "replace-with-local"]]);
  assert.ok(localSnapshot);
  const temporary = await planMarketplace(platform, localSnapshot, [], ["gamma"], fw.version,
    async () => release, async () => release,
    [], (mod) => readInstalledLocalMod(localSnapshot, mod, (path) => localDev.pull(path)));
  const priorCommands = localDev.commands.length;
  const temporaryResult = await install(localDev, temporary.bundle, { mods: ["alpha", "beta"], bootStart: false },
    { firmware: fw, target: "ram", log: quiet });
  assert.equal(temporaryResult.ok, true, temporaryResult.error);
  assert.equal((await readInstalledMods(localDev))?.ram, true);
  assert.deepEqual((await readInstalledMods(localDev))?.mods.map((mod) => mod.id).sort(), ["alpha", "beta"]);
  assert.ok(!localDev.commands.slice(priorCommands).some((cmd) => cmd.includes("mount -o remount,rw /vendor")));
  writeFileSync(join(dev.root, "data/vendor/tinkerglass/config/alpha.conf"), "value=kept\n");
  const removal = await planMarketplace(platform, snapshot, [], ["alpha"], fw.version, async () => release, async () => release);
  const second = await install(dev, removal.bundle, { mods: [], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(second.ok, true, second.error);
  assert.equal(readFileSync(join(dev.root, "data/vendor/tinkerglass/config/alpha.conf"), "utf8"), "value=kept\n");
  assert.deepEqual((await readInstalledMods(dev))?.mods, []);
});

test("ZIP mod installs unpacked panel and retains it through another install", async () => {
  const dev = await goggles();
  const base = await bundle("0.1.1");
  const usbd = new TextEncoder().encode("usbd");
  const entry: FileEntry = { path: "bin/tg-usbd", sha256: await sha256Hex(usbd), size: usbd.length, mode: "0755", label: "exec" };
  const platform = { ...base, files: new Map([...base.files, [entry.path, usbd]]),
    meta: { ...base.meta, runtime: { files: [...base.meta.runtime.files, entry] },
      mods: base.meta.mods.filter((mod) => mod.manifest.id.startsWith("core.")) } };
  const manifest = validateManifest({ schema: 3, id: "alpha", name: "Alpha", version: "1.0.0", summary: "test",
    platforms: { zv902: "1.0.1600" },
    sdk: "^1.0.0", build: { preload: { src: ["main.c"] } }, web: { panel: "web/Panel.svelte" } });
  const lib = new TextEncoder().encode("alpha"), html = new TextEncoder().encode("<p>panel</p>");
  const file: FileEntry = { path: "mods/alpha/alpha.so", sha256: await sha256Hex(lib), size: lib.length, mode: "0644", label: "lib" };
  const meta: ModReleaseMeta = { schema: 1, sdk: device.sdk, manifest, files: [file],
    panel: { entry: "index.html", files: [{ path: "index.html", sha256: await sha256Hex(html), size: html.length }] } };
  const archive = writeModRelease(meta, new Map([[file.path, lib]]), new Map([["index.html", html]]));
  const local = { sha256: await sha256Hex(archive), mod: await readModRelease(archive) };
  const unexpected = async () => { throw new Error("unexpected network"); };
  const firstPlan = await planMarketplace(platform, null, [], [], fw.version, unexpected, unexpected, [local]);
  const first = await install(dev, firstPlan.bundle, { mods: ["alpha"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(first.ok, true, first.error);
  const snapshot = await readInstalledMods(dev);
  assert.ok(snapshot?.mods[0].local);
  const retain = () => readInstalledLocalMod(snapshot, snapshot.mods[0], (path) => dev.pull(path));
  assert.deepEqual((await retain()).mod.panel.get("index.html"), html);
  const secondPlan = await planMarketplace(platform, snapshot, [], [], fw.version, unexpected, unexpected, [], retain);
  const second = await install(dev, secondPlan.bundle, { mods: ["alpha"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(second.ok, true, second.error);
  const installed = await readInstalledMods(dev);
  assert.equal(installed?.mods[0].local?.sha256, local.sha256);
  assert.ok(installed);
  const beta = validateManifest({ schema: 3, id: "beta", name: "Beta", version: "1.0.0", summary: "test",
    platforms: { zv902: "1.0.1600" },
    sdk: "^1.0.0", platforms: { zv902: "*" }, build: { preload: { src: ["main.c"] } } });
  const betaBytes = new TextEncoder().encode("local beta");
  const betaFile: FileEntry = { path: "mods/beta/beta.so", sha256: await sha256Hex(betaBytes),
    size: betaBytes.length, mode: "0644", label: "lib" };
  const localBundle = { ...platform, source: "local" as const,
    files: new Map([...platform.files, [betaFile.path, betaBytes]]),
    meta: { ...platform.meta, mods: [...platform.meta.mods, { manifest: beta, files: [betaFile] }] } };
  const readLocal = (mod: typeof installed.mods[number]) =>
    readInstalledLocalMod(installed, mod, (path) => dev.pull(path));
  const ramPlan = await planLocalMods(localBundle, installed, ["beta"], fw.version, unexpected, readLocal);
  assert.equal(ramPlan.changes[0].to.localSha256, local.sha256);
  const ramTry = await install(dev, ramPlan.bundle, { mods: ["alpha", "beta"], bootStart: false },
    { firmware: fw, target: "ram", log: quiet });
  assert.equal(ramTry.ok, true, ramTry.error);
  const ramSnapshot = await readInstalledMods(dev);
  assert.ok(ramSnapshot?.ram);
  const retained = ramSnapshot.mods.find((mod) => mod.id === "alpha");
  assert.ok(retained?.local);
  assert.equal(retained.local.sha256, local.sha256);
  assert.deepEqual((await readInstalledLocalMod(ramSnapshot, retained, (path) => dev.pull(path))).mod.panel.get("index.html"), html);
});

test("install preflight rejects before changing device state", async () => {
  const dev = await goggles();
  const prior = dev.commands.length;
  await assert.rejects(install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, {
    firmware: fw, target: "vendor", log: quiet, preflight: async () => { throw new Error("snapshot changed"); },
  }), /snapshot changed/);
  assert.deepEqual(dev.commands.slice(prior), []);
});

test("fresh install: staged, committed, started, healthy; no config written (the schema has the defaults)", async () => {
  const dev = await goggles();
  const res = await install(dev, await bundle("0.1.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(res.ok, true, res.error);
  const s = await status(dev);
  assert.equal(s?.version, "0.1.0");
  assert.equal(s?.session.running, true);
  assert.deepEqual(s?.mods?.map((m) => m.id), ["core.display", "background"]);
  assert.ok(!existsSync(join(dev.root, "data/vendor/tinkerglass/config/background.conf")));
  assert.ok(!existsSync(join(dev.root, "data/vendor/tinkerglass/stage")));
  assert.ok(!dev.commands.some((c) => /\/data\/local\/tmp|natartos/.test(c)), "nothing uses /data/local/tmp, no natartos lookup");
});

test("SELinux: switched once, when the connection opens; no operation probes or switches it again", async () => {
  const dev = await goggles();
  assert.equal(dev.firmware?.version, "01.00.1600");
  assert.equal(dev.selinux, "Permissive");
  assert.equal(dev.permissive, true);
  await connected(dev);
  assert.equal(dev.permissive, true, "a tinkerglass boot or a second connection: no switch");
  const n = dev.commands.length;
  const res = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, { firmware: fw, target: "ram", log: quiet });
  assert.equal(res.ok, true, res.error);
  assert.equal((await startSession(dev, { log: quiet })).ok, true);
  assert.deepEqual(dev.runconModes, ["Permissive", "Permissive"], "runcon only while permissive (install, start)");
  assert.equal(dev.commands.filter((c) => /busybox devmem/.test(c)).length, 1, "one switch, never back");
  assert.ok(!dev.commands.slice(n).some((c) => /getenforce|devmem/.test(c)), "operations assume permissive");
});

test("update: previous version removed after the new one is healthy; config kept", async () => {
  const dev = await goggles();
  await install(dev, await bundle("0.1.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  writeFileSync(join(dev.root, "data/vendor/tinkerglass/config/background.conf"), "enabled=0\n");
  const res = await install(dev, await bundle("0.2.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(res.ok, true, res.error);
  const s = await status(dev);
  assert.equal(s?.version, "0.2.0");
  assert.deepEqual(s?.other_versions, []);
  assert.equal(readFileSync(join(dev.root, "data/vendor/tinkerglass/config/background.conf"), "utf8"), "enabled=0\n");
});

test("an update switches the running session to the new version, without the stock UI in between", async () => {
  const dev = await goggles();
  await install(dev, await bundle("0.1.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  const before = sessionView(await status(dev)).ui;
  const log = () => readFileSync(join(dev.root, "data/vendor/tinkerglass/log/tinkerglass.log"), "utf8");
  const stockStarts = () => (log().match(/starting the stock UI/g) ?? []).length;
  const n = stockStarts();
  const lines: string[] = [];
  const res = await install(dev, await bundle("0.2.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "vendor", log: (s) => lines.push(s) });
  assert.equal(res.ok, true, res.error);
  assert.ok(lines.some((l) => /switching the running session/.test(l)), lines.join("\n"));
  assert.ok(!lines.some((l) => /stopping the running session/.test(l)));
  assert.match(log(), /switching to .*0\.2\.0/);
  assert.equal(stockStarts(), n, "the stock UI did not come back");
  const s = await status(dev);
  assert.equal(s?.version, "0.2.0");
  assert.ok(sessionView(s).ui !== before, "a new UI");
  assert.deepEqual(s?.other_versions, [], "the previous version is removed after the new one is healthy");
});

test("an update that never gets healthy is rolled back", async () => {
  const dev = await goggles();
  const first = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(first.ok, true);
  writeFileSync(join(dev.root, "ui.mode"), "silent");
  const res = await install(dev, await bundle("0.2.0"), { mods: [], bootStart: false }, { firmware: fw, target: "vendor", log: quiet, healthTimeoutMs: 15000 });
  assert.equal(res.ok, false);
  assert.equal(res.rolledBack, true);
  assert.equal(readlinkSync(join(dev.root, "vendor/tinkerglass/current")), first.plan.dir);
  assert.match(readFileSync(join(dev.root, "data/vendor/tinkerglass/state/last_crash"), "utf8"), /not healthy/);
});

test("uninstall keeps settings, removes /vendor files", async () => {
  const dev = await goggles();
  await install(dev, await bundle("0.1.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  writeFileSync(join(dev.root, "data/vendor/tinkerglass/config/background.conf"), "picture=Aurora\n");
  await uninstall(dev, false, quiet);
  assert.ok(!existsSync(join(dev.root, "vendor/tinkerglass")));
  assert.ok(existsSync(join(dev.root, "data/vendor/tinkerglass/config/background.conf")));
  assert.equal(await status(dev), null);
});

test("a firmware without a boot trigger installs the rc but does not arm", async () => {
  const dev = await goggles();
  const lines: string[] = [];
  const unknown = firmwareInfo(null);
  assert.equal(unknown.bootStart, false);
  const res = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: true }, { firmware: unknown, target: "vendor", log: (s) => lines.push(s) });
  assert.equal(res.ok, true, res.error);
  assert.ok(lines.some((l) => /no known boot trigger/.test(l)));
  assert.equal((await status(dev))?.boot_start_installed, true, "the rc is part of the version");
  assert.equal((await status(dev))?.armed, false);
});

test("install with --boot-start arms boot start and plants the trigger", async () => {
  const dev = await goggles();
  const res = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: true }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(res.ok, true, res.error);
  const s = await status(dev);
  assert.equal(s?.armed, true);
  assert.equal(s?.boot_trigger, true);
  const tag = readFileSync(join(dev.root, "cache/upgrade_test/upgrade_info"), "utf8");
  assert.match(tag, /upgrade_tag:client_saved_cmd_size/);
});

test("start at power-on turned off during the final check: the install leaves it off", async () => {
  const dev = await goggles();
  let off = false;
  const res = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: true }, {
    firmware: fw, target: "vendor", log: quiet,
    running: () => { off = true; },          // the early report: the check is still to come
    bootStartWanted: () => !off,
  });
  assert.equal(res.ok, true, res.error);
  const s = await status(dev);
  assert.equal(s?.armed, false);
  assert.equal(s?.boot_trigger, false);
});

test("tg boot never|off|on: the kill switch and boot start, no step in between opening more", async () => {
  const dev = await goggles();
  const res = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: true }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(res.ok, true, res.error);
  const mode = async () => {
    const s = await status(dev);
    return { never: s?.disabled, armed: s?.armed, trigger: s?.boot_trigger, running: s?.session.running };
  };

  await setBootMode(dev, "never");
  assert.deepEqual(await mode(), { never: true, armed: true, trigger: true, running: false },
    "the session stops; the trigger stays for the next boot to prove the handoff (tgd boot then removes it)");
  const byHand = await startSession(dev, { log: quiet }).catch((e: Error) => ({ ok: false, error: e.message }));
  assert.equal(byHand.ok, false, "not even started by hand");
  assert.equal((await status(dev))?.session.running, false);

  await setBootMode(dev, "off");
  assert.deepEqual(await mode(), { never: false, armed: false, trigger: false, running: false });

  await setBootMode(dev, "never");
  await setBootMode(dev, "on");
  assert.deepEqual(await mode(), { never: false, armed: true, trigger: true, running: false });

  // arming that fails leaves the kill switch as it was
  await setBootMode(dev, "off");
  await setBootMode(dev, "never");
  rmSync(join(dev.root, "vendor/tinkerglass/boot.rc"));
  await assert.rejects(setBootMode(dev, "on"), /boot start is not installed/);
  assert.deepEqual(await mode(), { never: true, armed: false, trigger: false, running: false });
});

test("RAM try: tgd mounts it, nothing persistent on /vendor; data dirs get the contract mode", async () => {
  const dev = await goggles();
  mkdirSync(join(dev.root, "vendor/tinkerglass"));
  const res = await install(dev, await bundle("0.1.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "ram", log: quiet });
  assert.equal(res.ok, true, res.error);
  const s = await status(dev);
  assert.equal(s?.ram, true);
  assert.equal(s?.tree, null);
  assert.ok(!existsSync(join(dev.root, "mounts/remount.log")), "/vendor never remounted");
  assert.equal((statSync(join(dev.root, "data/vendor/tinkerglass")).mode & 0o777).toString(8), "771");
  assert.ok(!dev.commands.some((c) => /mount -t tmpfs|mkdir -p '?\/vendor/.test(c)), "host code mounts nothing on /vendor");
  await uninstall(dev, false, quiet);
  assert.ok(!existsSync(join(dev.root, "mounts/vendor/tinkerglass.tmpfs")));
});

test("RAM try over an installed version does not remount vendor or change boot start", async () => {
  const dev = await goggles();
  const first = await install(dev, await bundle("0.1.0"), { mods: ["background"], bootStart: true }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(first.ok, true, first.error);
  const before = await status(dev);
  const remounts = readFileSync(join(dev.root, "mounts/remount.log"), "utf8");
  const result = await install(dev, await bundle("0.2.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "ram", log: quiet });
  assert.equal(result.ok, true, result.error);
  const after = await status(dev);
  assert.equal(after?.ram, true);
  assert.equal(after?.version, "0.2.0");
  assert.equal(after?.armed, before?.armed);
  assert.equal(after?.boot_trigger, before?.boot_trigger);
  assert.equal(readFileSync(join(dev.root, "mounts/remount.log"), "utf8"), remounts);
});

test("natartos files: a RAM try leaves them, a real install removes them", async () => {
  const dev = await goggles();
  mkdirSync(join(dev.root, "vendor/natartos"), { recursive: true });
  writeFileSync(join(dev.root, "vendor/natartos/manifest.json"), '{"natartos_version": "v0.1.0-test", "x": 1}');
  const ram = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, { firmware: fw, target: "ram", log: quiet, replaceNatartos: true });
  assert.equal(ram.ok, true, ram.error);
  assert.ok(existsSync(join(dev.root, "vendor/natartos")), "RAM try keeps them");
  const real = await install(dev, await bundle("0.2.0"), { mods: [], bootStart: false }, { firmware: fw, target: "vendor", log: quiet, replaceNatartos: true });
  assert.equal(real.ok, true, real.error);
  assert.ok(!existsSync(join(dev.root, "vendor/natartos")), "real install removes them");
  assert.equal((await status(dev))?.ram, false);
});

test("natartos-era leftovers in /data go with a real install, also without /vendor/natartos", async () => {
  const dev = await goggles();
  const tmp = join(dev.root, "data/local/tmp");
  mkdirSync(join(tmp, "eyepiece"), { recursive: true });
  for (const f of ["eyepiece/eyepiece_bridge", "eyepiece.lock", "eyepiece.log", "eyepiece.log.1", "fb_shared", "other.txt"])
    writeFileSync(join(tmp, f), "x");
  const ram = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, { firmware: fw, target: "ram", log: quiet, replaceNatartos: true });
  assert.equal(ram.ok, true, ram.error);
  assert.ok(existsSync(join(tmp, "eyepiece")), "RAM try keeps them");
  const real = await install(dev, await bundle("0.2.0"), { mods: [], bootStart: false }, { firmware: fw, target: "vendor", log: quiet, replaceNatartos: true });
  assert.equal(real.ok, true, real.error);
  for (const f of ["eyepiece", "eyepiece.lock", "eyepiece.log", "eyepiece.log.1", "fb_shared"])
    assert.ok(!existsSync(join(tmp, f)), `${f} removed`);
  assert.ok(existsSync(join(tmp, "other.txt")), "anything else stays");
});

test("without the natartos migration an install leaves natartos and its leftovers alone", async () => {
  const dev = await goggles();
  mkdirSync(join(dev.root, "vendor/natartos"), { recursive: true });
  mkdirSync(join(dev.root, "data/local/tmp/eyepiece"), { recursive: true });
  const real = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  assert.equal(real.ok, true, real.error);
  assert.ok(existsSync(join(dev.root, "vendor/natartos")) && existsSync(join(dev.root, "data/local/tmp/eyepiece")));
  assert.ok(!dev.commands.some((c) => /natartos|\/data\/local\/tmp/.test(c)), "not even looked for");
});

test("the mods count as running at the loader's early report; finalize still waits for tgd's check", async () => {
  const dev = await goggles();
  await install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  let at = -1;
  const phases: string[] = [];
  const res = await install(dev, await bundle("0.2.0"), { mods: [], bootStart: false }, {
    firmware: fw, target: "vendor", log: quiet,
    running: (s) => { at = dev.commands.length; assert.ok(isRunning(s)); },
    session: (p) => phases.push(p.phase),
  });
  assert.equal(res.ok, true, res.error);
  assert.ok(at > 0, "running was reported");
  assert.ok(!dev.commands.slice(0, at).some((c) => / finalize/.test(c)), "nothing finalized before the report");
  assert.ok(dev.commands.slice(at).some((c) => / finalize/.test(c)), "finalized afterwards");
  assert.equal(phases.at(-1), "healthy");
});

test("a start that looks fine early but never gets healthy is still rolled back", async () => {
  const dev = await goggles();
  const first = await install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  writeFileSync(join(dev.root, "ui.mode"), "late-crash");
  let early = false;
  const res = await install(dev, await bundle("0.2.0"), { mods: [], bootStart: false }, {
    firmware: fw, target: "vendor", log: quiet, healthTimeoutMs: 15000, running: () => { early = true; },
  });
  assert.equal(early, true, "the early report was seen");
  assert.equal(res.ok, false);
  assert.equal(res.rolledBack, true);
  assert.equal(readlinkSync(join(dev.root, "vendor/tinkerglass/current")), first.plan.dir);
});

test("settings: a running session reloads its UI, without the stock UI in between", async () => {
  const dev = await goggles();
  await install(dev, await bundle("0.1.0"), { mods: ["background"], bootStart: false }, { firmware: fw, target: "vendor", log: quiet });
  const before = sessionView(await status(dev)).ui;
  const stockStarts = () => (readFileSync(join(dev.root, "data/vendor/tinkerglass/log/tinkerglass.log"), "utf8").match(/starting the stock UI/g) ?? []).length;
  const n = stockStarts();
  const r = await reloadSession(dev, { log: quiet });
  assert.equal(r.ok, true);
  const after = sessionView(r.status);
  assert.ok(after.ui && after.ui !== before, "a new UI");
  assert.equal(stockStarts(), n, "the stock UI did not come back");
});

test("SELinux stays enforcing (no known address): the connection opens, status works, what needs permissive refuses", async () => {
  const dev = stock();
  dev.switchable = false;
  await connected(dev);   // polls the mode for ~6 s before giving up, as on the goggles
  assert.equal(dev.permissive, false);
  assert.equal(dev.selinux, "Enforcing");
  assert.equal(await status(dev), null, "status works: nothing installed");
  const why = /SELinux stays enforcing: firmware 01\.00\.1600 has no known selinux_state address; status, logs and the shell work, installing and starting the mods don't$/;
  await assert.rejects(install(dev, await bundle("0.1.0"), { mods: [], bootStart: false }, { firmware: fw, target: "ram", log: quiet }), why);
  await assert.rejects(startSession(dev, { log: quiet }), why);
  await assert.rejects(reloadSession(dev, { log: quiet }), why);
  await assert.rejects(setBootMode(dev, "on"), why);
  await assert.rejects(uninstall(dev, false, quiet), why);
  assert.deepEqual(dev.runconModes, [], "no runcon");
  assert.ok(!dev.commands.some((c) => /\bcommit\b|tgd (arm|disarm|safe|uninstall)/.test(c)), "no commit, no boot start change");
  // the kill switch is only a state file: tried, not refused (here tgd fails: nothing installed)
  await assert.rejects(setBootMode(dev, "never"), (e: Error) => !why.test(e.message));
  assert.ok(dev.commands.some((c) => /safe on/.test(c)));
});

test("a reconnect that did not finish leaves the SELinux mode unknown: refused as unknown", async () => {
  const dev = stock();
  dev.permissive = false;   // what a transport sets before connected() runs again
  await assert.rejects(startSession(dev, { log: quiet }), /the SELinux mode is not known/);
  assert.deepEqual(dev.runconModes, [], "no runcon");
});
