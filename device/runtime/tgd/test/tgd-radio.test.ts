import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readlinkSync, statSync, unlinkSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { linuxC } from "../../../../host/testing.ts";
import { BIN_DIR, REPO, exited, killUi, makeRoot, read, session, sleep, stage, test, tgd, until, type Root } from "./tgd.fixture.ts";

const client = join(BIN_DIR, "radio-client");
linuxC.before(() => {
  execFileSync("cc", ["-std=gnu11", "-DTG_HOST", "-Wall", "-Wextra", "-Werror", "-O2",
    "-I", join(REPO, "device/sdk"), join(import.meta.dirname, "radio-client.c"), "-o", client]);
});

const probe = (r: Root, op: string) => spawnSync(client, [op], {
  cwd: join(r.dir, "data/tinkerglass/data"), env: r.env, timeout: 2000,
}).status;
const manager = [
  { path: "mods/radiomanager/bin/radiomanager", data: "manager", mode: "0755", label: "exec" },
  { path: "mods/radiomanager/assets/radio_hook.bin", data: "radio" },
  { path: "mods/radiomanager/assets/cp_hook.bin", data: "cp" },
];
const provider = ["mod radiomanager 1.0.0 mod", "dir radiomanager"];
const analog = ["mod analog 0.6.0 mod", "dir analog"];
const fox = ["mod foxhunt 0.6.0 mod", "dir foxhunt"];
const radio = (r: Root, name: string, version = "0.2.0") => stage(r, { version, addFiles: manager,
  extra: [...provider, ...(name === "analog" ? analog : fox)] });
const authority = (r: Root) => read(r, "data/tinkerglass/run/radio.authority");
const request = (r: Root, file: string) => writeFileSync(join(r.dir, "data/tinkerglass/run", file), "1\n");

function pairStage(r: Root, sdk?: string) {
  return stage(r, { version: "0.5.0-dev-6c5d899f", sdk, addFiles: [
    { path: "mods/analog/analog.so", data: "legacy provider", label: "lib" },
    { path: "mods/foxhunt/bin/foxhunt", data: "legacy app", mode: "0755", label: "exec" },
  ] });
}

function legacyPair(r: Root, sdk = "1.3.0", hunt = "0.1.0") {
  const old = tgd(r, "commit", pairStage(r));
  assert.ok(old.ok);
  assert.ok(tgd(r, "arm").ok);
  const path = `vendor/tinkerglass/${old.dir}/index`;
  const previous = read(r, path).replace(/^sdk .*$/m, `sdk ${sdk}`) +
    `preload mods/analog/analog.so\nmod analog 0.4.0 mod\nmod foxhunt ${hunt} mod\nmod network 0.5.1 mod\ndir analog\ndir foxhunt\ndir network\n`;
  writeFileSync(join(r.dir, path), previous);
  return String(old.dir);
}

test("a new stage cannot adopt an old index even if its directory already exists", () => {
  const r = makeRoot();
  const old = legacyPair(r);
  assert.equal(tgd(r, "commit", pairStage(r, "1.3.0")).ok, false);
  assert.equal(tgd(r, "commit", pairStage(r)).ok, false);
  assert.equal(readlinkSync(join(r.dir, "vendor/tinkerglass/current")), old);
});

test("only the exact pending migration can revert to the installed legacy pair after failed health", async () => {
  const r = makeRoot();
  const old = legacyPair(r);
  assert.match(String(tgd(r, "status").index_error), /index SDK/);
  assert.equal(tgd(r, "start").ok, false);
  assert.equal(await exited(session(r, "boot")), 0);
  assert.equal(read(r, "ui.log"), "");
  const first = tgd(r, "commit", radio(r, "foxhunt"));
  const next = tgd(r, "commit", radio(r, "foxhunt"));
  assert.equal(next.previous, old);
  const revert = () => tgd(r, "revert", String(next.dir), String(next.install_id), old);
  assert.equal(tgd(r, "rollback").ok, false);
  assert.equal(tgd(r, "revert", String(next.dir), String(first.install_id), old).ok, false);
  assert.equal(tgd(r, "revert", String(next.dir), String(next.install_id), "vother").ok, false);
  writeFileSync(join(r.dir, "ui.mode"), "silent");
  assert.equal(await exited(session(r, "start")), 1);
  assert.equal(probe(r, "drained"), 0);
  const receipt = "data/tinkerglass/state/install_id";
  const pinned = read(r, receipt);
  assert.match(pinned, / [0-9a-f]{64}\n$/);
  writeFileSync(join(r.dir, receipt), pinned.replace(/ [0-9a-f]{64}\n$/, "\n"));
  assert.equal(revert().ok, false);
  writeFileSync(join(r.dir, receipt), pinned);
  for (const path of [`${old}/index`, `${old}/mods/analog/analog.so`, "boot.rc"]) {
    const body = read(r, `vendor/tinkerglass/${path}`);
    const file = join(r.dir, "vendor/tinkerglass", path);
    writeFileSync(file, body + "\n");
    assert.equal(revert().ok, false, path);
    assert.equal(tgd(r, "status").dir, next.dir);
    writeFileSync(file, body);
  }
  const marker = join(r.dir, "data/tinkerglass/data/foxhunt/radio.owner");
  writeFileSync(marker, "pending\n");
  assert.equal(revert().ok, false);
  unlinkSync(marker);
  assert.equal(revert().current, old);
  assert.equal(readlinkSync(join(r.dir, "vendor/tinkerglass/current")), old);
  assert.equal(tgd(r, "start").ok, false);
  assert.equal(tgd(r, "status").armed, true);
  assert.equal(revert().ok, false);
});

test("successful persistent migration retires the legacy rollback pin", async () => {
  const r = makeRoot();
  const old = legacyPair(r);
  const next = tgd(r, "commit", radio(r, "foxhunt"));
  assert.equal(next.previous, old);
  assert.match(read(r, "data/tinkerglass/state/install_id"), / [0-9a-f]{64}\n$/);
  const child = session(r, "start");
  await until(() => read(r, "data/tinkerglass/run/session").includes("healthy=1"));
  assert.ok(tgd(r, "settle", String(next.dir), String(next.install_id), "arm").ok);
  assert.equal(tgd(r, "revert", String(next.dir), String(next.install_id), old).ok, false);
  assert.equal(tgd(r, "status").dir, next.dir);
  assert.equal(tgd(r, "status").armed, true);
  assert.equal(read(r, "data/tinkerglass/state/install_id"), `vendor ${next.install_id} ${next.dir} -\n`);
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
});

test("legacy rollback excludes other SDKs and versions, and never crosses quarantine", async () => {
  for (const [sdk, hunt] of [["1.2.0", "0.1.0"], ["1.4.0", "0.1.0"], ["1.3.0", "0.2.0"], ["1.3.0", "0.1.0"]]) {
    const r = makeRoot();
    const old = legacyPair(r, sdk, hunt);
    const next = tgd(r, "commit", radio(r, "foxhunt"));
    assert.equal(next.previous, old);
    const dirty = sdk === "1.3.0" && hunt === "0.1.0";
    if (dirty) {
      const child = session(r, "start");
      await until(() => read(r, "ui.log").includes("start"));
      assert.ok(tgd(r, "stop").ok);
      await exited(child);
      assert.equal(probe(r, "prior-owner"), 0);
      session(r, "start");
      await until(() => read(r, "data/tinkerglass/run/session").includes("radio=quarantined"));
    }
    assert.equal(tgd(r, "revert", String(next.dir), String(next.install_id), old).ok, false);
    assert.equal(tgd(r, "status").dir, next.dir);
    if (dirty) assert.equal(probe(r, "prior-dirty"), 0);
  }
});

test("radio indexes require one complete compatible manager and coordinated clients", () => {
  const r = makeRoot();
  for (const extra of [analog, fox, [...provider, ...provider], [...provider, "mod foxhunt 0.5.0 mod"],
    [...provider, "mod analog 0.5.0 mod"], [...fox, "mod radiomanager 2.0.0 mod"],
    [...analog, "mod radiomanager 1.0.0-rc1 mod"]]) {
    assert.equal(tgd(r, "commit", stage(r, { extra, addFiles: manager })).ok, false, extra.join());
  }
  const extra = [...provider, ...analog, ...fox];
  for (const missing of manager)
    assert.equal(tgd(r, "commit", stage(r, { extra, addFiles: manager.filter((f) => f !== missing) })).ok, false);
  assert.equal(tgd(r, "commit", stage(r, { extra, addFiles: manager })).ok, true);
});

test("a retained manager without clients has no authority", async () => {
  const r = makeRoot();
  assert.ok(tgd(r, "commit", stage(r, { extra: provider, addFiles: manager })).ok);
  const child = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.equal(authority(r), "");
  assert.equal(existsSync(join(r.dir, "data/tinkerglass/data/radio.journal")), false);
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
});

test("a staged installer refuses to swap out a live pre-coordination runtime", async () => {
  const r = makeRoot();
  assert.ok(tgd(r, "commit", stage(r)).ok);
  const active = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  const path = "vendor/tinkerglass/current/index";
  const original = read(r, path);
  writeFileSync(join(r.dir, path), original.replace(/^sdk .*$/m, "sdk 1.3.0"));
  const attempt = tgd(r, "commit", radio(r, "foxhunt"));
  assert.equal(attempt.ok, false);
  assert.match(String(attempt.error), /stop.*session/);
  assert.equal(read(r, path), original.replace(/^sdk .*$/m, "sdk 1.3.0"));
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(active), 0);
  assert.ok(tgd(r, "commit", radio(r, "foxhunt")).ok);
});

test("a stranded owner permits core restart and stop but not radio access or replacement", async () => {
  const r = makeRoot();
  r.env.TG_TEST_RADIO_DRAIN_MS = "150";
  assert.ok(tgd(r, "commit", radio(r, "foxhunt")).ok);
  const old = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.equal(probe(r, "take"), 0);
  assert.ok(old.kill("SIGKILL"));
  await exited(old);
  killUi(r, "stranded radio owner");
  const marker = "data/tinkerglass/data/foxhunt/radio.owner";
  writeFileSync(join(r.dir, marker), "unresolved\n");
  const child = session(r, "start");
  await until(() => child.exitCode !== null || read(r, "data/tinkerglass/run/session").includes("radio=quarantined"));
  assert.equal(child.exitCode, null);
  assert.equal(probe(r, "live"), 1);
  assert.equal(probe(r, "take"), 2);
  assert.equal(probe(r, "recover"), 2);
  assert.equal(probe(r, "drained"), 1);
  const journal = read(r, "data/tinkerglass/data/radio.journal");
  assert.equal(tgd(r, "commit", stage(r)).ok, false);
  assert.equal(tgd(r, "uninstall", "--purge").ok, false);
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
  assert.equal(read(r, marker), "unresolved\n");
  assert.equal(read(r, "data/tinkerglass/data/radio.journal"), journal);
  assert.equal(probe(r, "drained"), 1);
});

test("radio-free sessions create no coordination files", async () => {
  const r = makeRoot();
  assert.ok(tgd(r, "commit", stage(r)).ok);
  const child = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.equal(authority(r), "");
  assert.equal(existsSync(join(r.dir, "data/tinkerglass/data/radio.journal")), false);
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
});

test("a boot change retires only a UI grant, never ownership or restoration obligations", async () => {
  for (const dirty of [false, true]) {
    const r = makeRoot();
    assert.ok(tgd(r, "commit", radio(r, "foxhunt")).ok);
    const first = session(r, "start");
    await until(() => read(r, "ui.log").includes("start"));
    assert.ok(tgd(r, "stop").ok);
    assert.equal(await exited(first), 0);
    assert.equal(probe(r, dirty ? "prior-owner" : "prior-front"), 0);
    const restarted = session(r, "start");
    await until(() => (read(r, "ui.log").match(/start pid/g) ?? []).length === 2);
    assert.equal(probe(r, "live"), dirty ? 1 : 0);
    if (dirty) assert.equal(probe(r, "prior-dirty"), 0);
    assert.ok(tgd(r, "stop").ok);
    assert.equal(await exited(restarted), 0);
    if (dirty) assert.equal(probe(r, "prior-dirty"), 0);
  }
});

test("a core-only install can run and stop after a RAM session left a dirty journal", async () => {
  const r = makeRoot();
  assert.ok(tgd(r, "commit", radio(r, "foxhunt")).ok);
  const first = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(first), 0);
  assert.ok(tgd(r, "commit", stage(r)).ok);
  assert.equal(probe(r, "prior-owner"), 0);
  const child = session(r, "start");
  await until(() => (read(r, "ui.log").match(/start pid/g) ?? []).length === 2);
  assert.match(read(r, "data/tinkerglass/run/session"), /radio=quarantined/);
  assert.equal(probe(r, "live"), 1);
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
  assert.equal(probe(r, "prior-dirty"), 0);
});

test("an interrupted journal write is not discarded by startup or install", async () => {
  const r = makeRoot();
  assert.ok(tgd(r, "commit", radio(r, "analog")).ok);
  const first = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(first), 0);
  const path = "data/tinkerglass/data/radio.journal.new";
  writeFileSync(join(r.dir, path), "interrupted\n");
  assert.equal(tgd(r, "commit", stage(r)).ok, false);
  const retry = session(r, "start");
  await until(() => retry.exitCode !== null || read(r, "data/tinkerglass/run/session").includes("radio=quarantined"));
  assert.equal(probe(r, "live"), 1);
  assert.equal(read(r, path), "interrupted\n");
});

test("radio authority expires on a stalled supervisor and rotates on reload, crash and switch", async () => {
  const r = makeRoot();
  assert.ok(tgd(r, "commit", radio(r, "analog")).ok);
  const child = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.equal(probe(r, "live"), 0);
  try {
    assert.ok(child.kill("SIGSTOP"));
    await until(() => probe(r, "live") === 1, 5000);
  } finally { child.kill("SIGCONT"); }
  await until(() => probe(r, "live") === 0);
  for (const action of ["reload", "crash", "switch"]) {
    const old = authority(r);
    const starts = (read(r, "ui.log").match(/start pid/g) ?? []).length;
    if (action === "switch") {
      assert.ok(tgd(r, "commit", radio(r, "foxhunt", "0.3.0")).ok);
      assert.equal(probe(r, "drained"), 0);
    }
    if (action === "crash") killUi(r, "test radio session rollover");
    else request(r, `${action}.req`);
    await until(() => (read(r, "ui.log").match(/start pid/g) ?? []).length > starts);
    assert.notEqual(authority(r), old);
    assert.equal(probe(r, "live"), 0);
  }
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
  assert.equal(probe(r, "live"), 1);
  assert.equal(probe(r, "drained"), 0);
});

test("unresolved owner defers stop, install, rollback and uninstall until recovery", async () => {
  const r = makeRoot();
  r.env.TG_TEST_RADIO_DRAIN_MS = "150";
  assert.ok(tgd(r, "commit", stage(r)).ok);
  const current = tgd(r, "commit", radio(r, "foxhunt"));
  assert.ok(current.ok);
  const child = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.equal(probe(r, "take"), 0);
  try {
    for (const args of [["commit", stage(r, { version: "0.4.0" })], ["rollback"], ["uninstall", "--purge"], ["stop"], ["finalize"]]) {
      assert.equal(tgd(r, ...args).ok, false, args[0]);
      assert.equal(readlinkSync(join(r.dir, "vendor/tinkerglass/current")), current.dir);
      assert.equal(probe(r, "drained"), 1);
      assert.equal(probe(r, "live"), 0, "the recovery path still has a supervisor while admission is closed");
      assert.doesNotMatch(read(r, "ui.log"), /term pid/);
    }
  } finally { assert.equal(probe(r, "recover"), 0); }
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
  assert.ok(tgd(r, "rollback").ok);
  assert.ok(tgd(r, "uninstall", "--purge").ok);
});

test("stale snapshot cannot bypass a drain or a dead supervisor", async () => {
  const r = makeRoot();
  assert.ok(tgd(r, "commit", radio(r, "foxhunt")).ok);
  const child = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.equal(probe(r, "live"), 0);
  assert.ok(tgd(r, "commit", radio(r, "analog", "0.3.0")).ok);
  assert.equal(probe(r, "stale"), 1);
  request(r, "switch.req");
  await until(() => (read(r, "ui.log").match(/start pid/g) ?? []).length === 2);
  assert.equal(probe(r, "live"), 0);
  assert.ok(child.kill("SIGKILL"));
  await exited(child);
  killUi(r, "supervisor died");
  assert.equal(probe(r, "live"), 1);
});

test("reload keeps the authority live during a long drain without admitting another take", async () => {
  const r = makeRoot();
  r.env.TG_TEST_RADIO_DRAIN_MS = "6000";
  assert.ok(tgd(r, "commit", radio(r, "foxhunt")).ok);
  const child = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  const old = authority(r);
  assert.equal(probe(r, "take"), 0);
  request(r, "reload.req");
  await until(() => probe(r, "stale") === 1);
  try {
    await sleep(3300);
    assert.equal(probe(r, "live"), 0);
    assert.equal(probe(r, "take"), 2);
    assert.equal(authority(r), old);
  } finally { assert.equal(probe(r, "recover"), 0); }
  await until(() => (read(r, "ui.log").match(/start pid/g) ?? []).length === 2);
  assert.notEqual(authority(r), old);
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
});

test("legacy ownership and corrupt coordination state never get silently provisioned", async () => {
  for (const name of ["analog/radio", "foxhunt/radio.owner", "radio.journal"]) {
    const r = makeRoot();
    const mod = name === "analog/radio" ? "analog" : "foxhunt";
    assert.ok(tgd(r, "commit", radio(r, mod)).ok);
    const path = `data/tinkerglass/data/${name}`;
    writeFileSync(join(r.dir, path), "unresolved\n");
    assert.equal(tgd(r, "commit", stage(r)).ok, false);
    const child = session(r, "start");
    await until(() => child.exitCode !== null);
    assert.equal(child.exitCode, 1);
    assert.equal(read(r, path), "unresolved\n");
    assert.equal(read(r, "ui.log"), "");
  }
});

test("legacy data migration cannot replace a provisioned lock inode", async () => {
  const r = makeRoot();
  assert.ok(tgd(r, "commit", radio(r, "analog")).ok);
  const child = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
  const lock = join(r.dir, "data/tinkerglass/data/radio.lock");
  const previous = statSync(lock).ino;
  mkdirSync(join(r.dir, "data/vendor/tinkerglass/data"), { recursive: true });
  assert.equal(tgd(r, "commit", stage(r)).ok, false);
  assert.equal(statSync(lock).ino, previous);
});
