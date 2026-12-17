import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { chmodSync, existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { linuxC } from "../../../../host/testing.ts";
import { BIN_DIR, REPO, TGD, makeRoot, read, stage, test, tgd, type Root } from "./tgd.fixture.ts";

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
const MARKER = join(DATA, "foxhunt/radio.owner");
const script = `#!/bin/sh
echo "argv $0 $*" >> "$TG_ROOT/rm.log"
exit "$(cat "$TG_ROOT/rm.exit" 2>/dev/null || echo 1)"
`;
const managerFiles = (exe: string | Buffer) => [
  { path: "mods/radiomanager/bin/radiomanager", data: exe, mode: "0755", label: "exec" },
  { path: "mods/radiomanager/assets/radio_hook.bin", data: "radio" },
  { path: "mods/radiomanager/assets/cp_hook.bin", data: "cp" },
];
const coordinated = ["mod radiomanager 1.0.0 mod", "dir radiomanager", "mod foxhunt 0.6.0 mod", "dir foxhunt"];
const run = (r: Root, ...args: string[]) => spawnSync(client, args, { cwd: join(r.dir, DATA), env: r.env, encoding: "utf8", timeout: 2000 });
const state = (r: Root) => run(r, "state").stdout.trim();

function failedTrialAfterReboot(how: "owner" | "front-only" | "current" | "front-current" = "owner"): Root {
  const r = makeRoot();
  Object.assign(r.env, { TG_TEST_RADIO_DRAIN_MS: "200", TG_TEST_RADIO_MANAGER_MS: "3000" });
  assert.ok(tgd(r, "commit", stage(r, { version: "0.5.0" })).ok);
  assert.equal(run(r, "provision").status, 0);
  const p = run(r, "prior", "foxhunt", how.endsWith("current") ? "current" : "old", ...(how.startsWith("front") ? ["front-only"] : []));
  assert.equal(p.status, 0, p.stderr);
  mkdirSync(join(r.dir, DATA, "foxhunt"), { recursive: true });
  if (!how.startsWith("front")) writeFileSync(join(r.dir, MARKER), "restoring\n");
  writeFileSync(join(r.dir, DATA, "foxhunt/analog.status"), "state=failed\nlink=0\nreason=restore-unconfirmed\n");
  const fake = join(r.dir, "rm");
  mkdirSync(join(fake, "props"), { recursive: true });
  writeFileSync(join(fake, "props/init.svc.dji_sdrs_agent"), "running\n");
  writeFileSync(join(fake, "props/init.svc.dji_gfsk_agent"), "running\n");
  writeFileSync(join(fake, "reset"), "1");
  mkdirSync(join(fake, "sys/2-1"), { recursive: true });
  for (const [k, v] of Object.entries({ idVendor: "2ca3", idProduct: "1020", busnum: "2", devnum: "21", bConfigurationValue: "1" }))
    writeFileSync(join(fake, "sys/2-1", k), `${v}\n`);
  return r;
}

function commit(r: Root, files: ReturnType<typeof managerFiles> | [], extra: string[], ram = true, mutate?: () => void) {
  const st = stage(r, { version: "0.6.0", addFiles: files, extra });
  mutate?.();
  const p = spawnSync(TGD, ["commit", st, ...(ram ? ["--ram"] : [])], { env: r.env, cwd: join(r.dir, "rm"), encoding: "utf8", timeout: 20000 });
  const out = JSON.parse(p.stdout.trim().split("\n").filter(Boolean).pop() ?? "{}");
  return out as { ok: boolean; error?: string };
}
const privateCopies = (r: Root) => readdirSync(join(r.dir, "data/tinkerglass/state")).filter((n) => n.startsWith("radio-"));

test("a failed RAM trial, a reboot to the legacy platform and a corrected RAM commit reconcile with the staged manager", () => {
  const r = failedTrialAfterReboot();
  const res = commit(r, managerFiles(readFileSync(realManager)), coordinated);
  assert.ok(res.ok, res.error);
  assert.match(state(r), /^owner=0 front=0 lease=0 .* ticket=0$/);
  assert.equal(existsSync(join(r.dir, MARKER)), false);
  assert.equal(read(r, "rm/props.log"), "");
  assert.equal(read(r, "rm/reset"), "1");
  assert.deepEqual(privateCopies(r), []);
});

test("the staged manager runs only as a verified private copy, whatever mode the upload left", () => {
  const r = failedTrialAfterReboot();
  writeFileSync(join(r.dir, "rm.exit"), "0\n");
  const res = commit(r, managerFiles(script), coordinated, true, () =>
    chmodSync(join(r.dir, "data/tinkerglass/stage/files/mods/radiomanager/bin/radiomanager"), 0o666));
  assert.ok(res.ok, res.error);
  assert.match(read(r, "rm.log"), new RegExp(`^argv ${join(r.dir, "data/tinkerglass/state")}/radio-\\w+/radiomanager reconcile 2 \\d+$`, "m"));
  assert.deepEqual(privateCopies(r), []);
  assert.match(state(r), /^owner=0 front=0 /);
});

test("an old-boot selection without an owner is retired without running a manager", () => {
  const r = failedTrialAfterReboot("front-only");
  const res = commit(r, [], [], false);
  assert.ok(res.ok, res.error);
  assert.equal(read(r, "rm.log"), "");
  assert.match(state(r), /^owner=0 front=0 /);
});

test("any doubt defers the install and keeps the recovery state", () => {
  const cases: [string, () => Root, (r: Root) => ReturnType<typeof commit>, boolean][] = [
    ["manager refuses", () => failedTrialAfterReboot(), (r) => { writeFileSync(join(r.dir, "rm.exit"), "1\n"); return commit(r, managerFiles(script), coordinated); }, true],
    ["real manager sees no radio", () => failedTrialAfterReboot(), (r) => { writeFileSync(join(r.dir, "rm/props/init.svc.dji_sdrs_agent"), "stopped\n"); return commit(r, managerFiles(readFileSync(realManager)), coordinated); }, false],
    ["same boot", () => failedTrialAfterReboot("current"), (r) => { writeFileSync(join(r.dir, "rm.exit"), "0\n"); return commit(r, managerFiles(script), coordinated); }, false],
    ["same-boot selection", () => failedTrialAfterReboot("front-current"), (r) => commit(r, [], [], false), false],
    ["no manager anywhere", () => failedTrialAfterReboot(), (r) => commit(r, [], [], false), false],
    ["staged manager swapped after upload", () => failedTrialAfterReboot(), (r) => { writeFileSync(join(r.dir, "rm.exit"), "0\n");
      return commit(r, managerFiles(script), coordinated, true, () => writeFileSync(join(r.dir, "data/tinkerglass/stage/files/mods/radiomanager/bin/radiomanager"), script + "#\n")); }, false],
    ["pending journal", () => failedTrialAfterReboot(), (r) => { writeFileSync(join(r.dir, "rm.exit"), "0\n"); writeFileSync(join(r.dir, DATA, "radio.journal.new"), "x\n"); return commit(r, managerFiles(script), coordinated); }, false],
  ];
  for (const [name, make, act, runs] of cases) {
    const r = make();
    const before = state(r);
    const marker = read(r, MARKER);
    const res = act(r);
    assert.equal(res.ok, false, name);
    assert.equal(read(r, "rm.log").includes("reconcile"), runs, name);
    assert.equal(state(r).split(" ").slice(0, 3).join(" "), before.split(" ").slice(0, 3).join(" "), name);
    assert.equal(read(r, MARKER), marker, name);
    assert.deepEqual(privateCopies(r), [], name);
  }
});
