import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { chmodSync, existsSync, mkdirSync, readFileSync, unlinkSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { device } from "../../../../host/core/src/contract.ts";
import { linuxC } from "../../../../host/testing.ts";
import { BIN_DIR, REPO, TGD, exited, makeRoot, read, session, sessions, stage, test, tgd, until, type Root } from "./tgd.fixture.ts";

const client = join(BIN_DIR, "radio-reconcile-client");
const realManager = join(BIN_DIR, "radiomanager");
linuxC.before(() => {
  execFileSync("cc", ["-std=gnu11", "-DTG_HOST", "-Wall", "-Wextra", "-Werror", "-O2",
    "-I", join(REPO, "device/sdk"), join(import.meta.dirname, "radio-reconcile-client.c"), "-o", client]);
  const rm = join(REPO, "mods/radiomanager");
  execFileSync("cc", ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", "-DTG_HOST", "-O1",
    "-I", join(rm, "test"), "-I", join(rm, "gen"), "-I", join(REPO, "device/sdk"), "-include", join(import.meta.dirname, "rm-fake.h"),
    join(rm, "manager.c"), ...["load", "gfsk", "generation"].map((n) => join(rm, `view/${n}.c`)),
    join(import.meta.dirname, "rm-fake.c"), "-Wl,--wrap=radio_load", "-o", realManager]);
});

const OLD = "00000000-0000-4000-8000-000000000001\n";
const DATA = "data/tinkerglass/data";
const script = `#!/bin/sh
echo "argv $*" >> "$TG_ROOT/rm.log"
echo "fd4 $(readlink /proc/$$/fd/4)" >> "$TG_ROOT/rm.log"
ls /proc/$$/fd > "$TG_ROOT/rm.fds"
echo "env $(env | grep -v '^PWD=\\|^SHLVL=\\|^_=' | sort | tr '\\n' ' ')" >> "$TG_ROOT/rm.log"
[ -f "$TG_ROOT/rm.hang" ] && sleep 30
exit "$(cat "$TG_ROOT/rm.exit" 2>/dev/null || echo 1)"
`;
const manager = [
  { path: "mods/radiomanager/bin/radiomanager", data: script, mode: "0755", label: "exec" },
  { path: "mods/radiomanager/assets/radio_hook.bin", data: "radio" },
  { path: "mods/radiomanager/assets/cp_hook.bin", data: "cp" },
];
const apps = { analog: ["mod analog 0.6.0 mod", "dir analog"], foxhunt: ["mod foxhunt 0.6.0 mod", "dir foxhunt"] };
type App = keyof typeof apps;
const marker = (app: App) => join(DATA, app === "analog" ? "analog/radio" : "foxhunt/radio.owner");
const run = (r: Root, ...args: string[]) => spawnSync(client, args, { cwd: join(r.dir, DATA), env: r.env, encoding: "utf8", timeout: 2000 });
const state = (r: Root) => run(r, "state").stdout.trim();

async function dirty(app: App, boot = "old", env: Record<string, string> = {}): Promise<{ r: Root; lease: string }> {
  const r = makeRoot();
  Object.assign(r.env, { TG_TEST_RADIO_DRAIN_MS: "200", TG_TEST_RADIO_MANAGER_MS: "2000" }, env);
  assert.ok(tgd(r, "commit", stage(r, { addFiles: manager, extra: ["mod radiomanager 1.0.0 mod", "dir radiomanager", ...apps[app]] })).ok);
  const first = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(first), 0);
  const p = run(r, "prior", app, boot);
  assert.equal(p.status, 0, p.stderr);
  mkdirSync(join(r.dir, marker(app), ".."), { recursive: true });
  writeFileSync(join(r.dir, marker(app)), OLD);
  writeFileSync(join(r.dir, "rm.exit"), "0\n");
  return { r, lease: p.stdout.trim() };
}

async function start(r: Root): Promise<boolean> {
  const child = session(r, "start");
  await until(() => child.exitCode !== null || /healthy=1|radio=quarantined/.test(read(r, "data/tinkerglass/run/session")));
  const quarantined = read(r, "data/tinkerglass/run/session").includes("radio=quarantined");
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
  return quarantined;
}

test("the drain budget covers a manager run with room for the worker to stop", () => {
  assert.ok(device.limits.radio_drain_ms >= device.limits.radio_manager_ms + 10000);
  const header = readFileSync(join(REPO, "device/sdk/tg_contract.h"), "utf8");
  assert.match(header, new RegExp(`#define TG_LIMIT_RADIO_DRAIN_MS ${device.limits.radio_drain_ms}\\n`));
  assert.match(header, new RegExp(`#define TG_LIMIT_RADIO_MANAGER_MS ${device.limits.radio_manager_ms}\\n`));
});

test("a previous boot's owner is reconciled by the pinned manager and confirmed", async () => {
  for (const app of ["foxhunt", "analog"] as const) {
    const { r, lease } = await dirty(app);
    assert.equal(await start(r), false, app);
    const log = read(r, "rm.log");
    assert.match(log, new RegExp(`^argv reconcile ${app === "analog" ? 1 : 2} ${lease}$`, "m"));
    assert.match(log, new RegExp(`^fd4 ${join(r.dir, DATA, "radio.lock")}$`, "m"));
    const fds = read(r, "rm.fds").split("\n").filter((f) => f !== "" && Number(f) < 10).map(Number).sort();
    assert.deepEqual(fds, [0, 1, 2, 4]);
    assert.match(log, new RegExp(`^env TG_ROOT=${r.dir} TG_TEST_RUN=\\S* $`, "m"));
    assert.match(state(r), /^owner=0 front=0 lease=0 /);
    assert.equal(existsSync(join(r.dir, marker(app))), false);
    assert.equal(log.match(/^argv /gm)?.length, 1);
  }
});

test("reconciliation keeps the quarantine on any doubt and never runs the manager for a mismatch", async () => {
  const cases: [string, App, (r: Root) => void, boolean, string?, Record<string, string>?][] = [
    ["manager fails", "foxhunt", (r) => writeFileSync(join(r.dir, "rm.exit"), "1\n"), true],
    ["manager hangs", "foxhunt", (r) => writeFileSync(join(r.dir, "rm.hang"), ""), true, "old", { TG_TEST_RADIO_MANAGER_MS: "300" }],
    ["same boot", "foxhunt", (r) => writeFileSync(join(r.dir, marker("foxhunt")), readFileSync("/proc/sys/kernel/random/boot_id")), false, "current"],
    ["wrong obligations", "foxhunt", () => {}, false, "wrong"],
    ["foreign marker boot", "foxhunt", (r) => writeFileSync(join(r.dir, marker("foxhunt")), "00000000-0000-4000-8000-000000000002\n"), false],
    ["other app's marker", "analog", (r) => { mkdirSync(join(r.dir, DATA, "foxhunt"), { recursive: true }); writeFileSync(join(r.dir, marker("foxhunt")), OLD); }, false],
    ["pending journal", "analog", (r) => writeFileSync(join(r.dir, DATA, "radio.journal.new"), "x\n"), false],
    ["manager not executable", "analog", (r) => chmodSync(join(r.dir, "vendor/tinkerglass/current/mods/radiomanager/bin/radiomanager"), 0o775), false],
    ["manager missing", "analog", (r) => unlinkSync(join(r.dir, "vendor/tinkerglass/current/mods/radiomanager/bin/radiomanager")), false],
  ];
  for (const [name, app, spoil, runs, boot, env] of cases) {
    const { r } = await dirty(app, boot ?? "old", env ?? {});
    spoil(r);
    const before = state(r);
    const kept = read(r, marker(app));
    assert.equal(await start(r), true, name);
    assert.equal(read(r, "rm.log").includes("argv reconcile"), runs, name);
    assert.match(state(r), /^owner=[12] /, name);
    assert.equal(state(r).split(" ")[2], before.split(" ")[2], name);
    if (!["foreign marker boot", "other app's marker", "same boot"].includes(name)) assert.equal(read(r, marker(app)), kept, name);
  }
});

test("a live holder of the radio lock blocks reconciliation", async () => {
  const { r } = await dirty("foxhunt");
  const holder = spawn(client, ["hold"], { cwd: join(r.dir, DATA), env: r.env, stdio: ["ignore", "pipe", "inherit"] });
  let out = "";
  holder.stdout.on("data", (d) => { out += d; });
  await until(() => out.includes("held"));
  try {
    const child = session(r, "start");
    assert.notEqual(await exited(child), 0);
    assert.equal(read(r, "rm.log"), "");
    assert.match(state(r), /^owner=2 /);
  } finally {
    holder.kill("SIGKILL");
    await exited(holder);
  }
});

interface World { usb?: boolean; sdrs?: string; gfsk?: string; ticket?: boolean }

async function realDirty(app: App, w: World): Promise<Root> {
  const r = makeRoot();
  Object.assign(r.env, { TG_TEST_RADIO_DRAIN_MS: "200" });
  const files = manager.map((f) => (f.label === "exec" ? { ...f, data: readFileSync(realManager) } : f));
  assert.ok(tgd(r, "commit", stage(r, { addFiles: files, extra: ["mod radiomanager 1.0.0 mod", "dir radiomanager", ...apps[app]] })).ok);
  const first = session(r, "start");
  await until(() => read(r, "ui.log").includes("start"));
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(first), 0);
  const p = run(r, "prior", app, "old", ...(w.ticket ? ["ticket"] : []));
  assert.equal(p.status, 0, p.stderr);
  mkdirSync(join(r.dir, marker(app), ".."), { recursive: true });
  writeFileSync(join(r.dir, marker(app)), OLD);
  mkdirSync(join(r.dir, "rm/props"), { recursive: true });
  writeFileSync(join(r.dir, "rm/props/init.svc.dji_sdrs_agent"), `${w.sdrs ?? "running"}\n`);
  writeFileSync(join(r.dir, "rm/props/init.svc.dji_gfsk_agent"), `${w.gfsk ?? "running"}\n`);
  writeFileSync(join(r.dir, "rm/reset"), "1");
  const dev = join(r.dir, "rm/sys/2-1");
  mkdirSync(dev, { recursive: true });
  if (w.usb !== false)
    for (const [k, v] of Object.entries({ idVendor: "2ca3", idProduct: "1020", busnum: "2", devnum: "21", bConfigurationValue: "1" }))
      writeFileSync(join(dev, k), `${v}\n`);
  return r;
}

async function realStart(r: Root): Promise<boolean> {
  const child = spawn(TGD, ["start"], { env: r.env, cwd: join(r.dir, "rm"), stdio: "ignore" });
  sessions.push(child);
  await until(() => child.exitCode !== null || /healthy=1|radio=quarantined/.test(read(r, "data/tinkerglass/run/session")), 15000);
  const quarantined = read(r, "data/tinkerglass/run/session").includes("radio=quarantined");
  assert.ok(tgd(r, "stop").ok);
  assert.equal(await exited(child), 0);
  return quarantined;
}

test("tgd and the real radio manager reconcile a previous boot's owner from local state only", async () => {
  const cases: [string, App, World, boolean][] = [
    ["fox hunt", "foxhunt", {}, true],
    ["analog", "analog", {}, true],
    ["fox hunt with a pending selection ticket", "foxhunt", { ticket: true }, true],
    ["analog with a pending selection ticket", "analog", { ticket: true }, true],
    ["fox hunt without the remote agent", "foxhunt", { gfsk: "stopped" }, true],
    ["analog without the remote agent", "analog", { gfsk: "stopped" }, false],
    ["fox hunt with the radio agent stopped", "foxhunt", { sdrs: "stopped" }, false],
    ["analog without a radio on USB", "analog", { usb: false }, false],
  ];
  for (const [name, app, world, ok] of cases) {
    const r = await realDirty(app, world);
    assert.equal(await realStart(r), !ok, name);
    assert.equal(read(r, "rm/props.log"), "", name);
    assert.equal(read(r, "rm/reset"), "1", name);
    assert.match(state(r), ok ? /^owner=0 front=0 lease=0 .* ticket=0$/ : /^owner=[12] .* ticket=0$/, name);
    assert.equal(existsSync(join(r.dir, marker(app))), !ok, name);
  }
});
