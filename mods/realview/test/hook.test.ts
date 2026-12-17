// mods/realview's proximity.h: scoped GOT redirect of libapp_util's ProximityManager::getAway,
// on stand-in libraries built for this machine (good symbols, missing symbols, missing size
// and missing import slot).
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdirSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = tmpDir("realview-hook-");
const BIN = join(TMP, "hook_driver");
const CFLAGS = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11"];
const VARIANTS: Record<string, number> = { good: 0, "no-caller": 1, "no-size": 2, "no-symbol": 3, "no-slot": 4 };
const RB_VARIANTS: Record<string, number> = { legacy: 0, ew: 1, "ew-missing": 2, none: 3 };
const GEN = resolve(HERE, "../gen");

before(() => {
  for (const [name, variant] of Object.entries(VARIANTS)) {
    const dir = join(TMP, name);
    mkdirSync(dir);
    execFileSync("cc", [...CFLAGS, "-shared", "-fPIC", "-Wl,-z,now,-z,relro", `-DVARIANT=${variant}`,
      "-o", join(dir, "libapp_util.so"), resolve(HERE, "hook_lib.c")]);
  }
  execFileSync("cc", [...CFLAGS, "-rdynamic", "-o", BIN, resolve(HERE, "hook_driver.c"), "-ldl"]);
  for (const [name, variant] of Object.entries(RB_VARIANTS))
    execFileSync("cc", [...CFLAGS, "-shared", "-fPIC", `-DVARIANT=${variant}`, "-o", join(TMP, `rb_${name}.so`), resolve(HERE, "fake_ew.c")]);
  execFileSync("cc", [...CFLAGS, "-I", GEN, "-o", join(TMP, "rb_driver"), resolve(HERE, "readback_driver.c"), "-ldl"]);
  let packed: string[] = [], hookcc = "cc";
  try {
    execFileSync("clang", ["-fuse-ld=lld", "-Wl,-z,pack-relative-relocs,-z,relro,-z,now", "-x", "c", "-shared", "-fPIC", "-o", join(TMP, "probe.so"), "-"], { input: "int x;\n", stdio: ["pipe", "ignore", "pipe"] });
    hookcc = "clang";
    packed = ["-fuse-ld=lld", "-Wl,-z,pack-relative-relocs,-z,relro,-z,now"];
  } catch { packed = ["-Wl,-z,relro,-z,now"]; }
  for (const [name, variant] of Object.entries({ ok: 0, noset: 1, dup: 2, stuck: 3, nopush: 4, early: 5 }))
    execFileSync(hookcc, [...CFLAGS, "-shared", "-fPIC", ...packed, `-DVARIANT=${variant}`, "-o", join(TMP, `ew_hook_${name}.so`), resolve(HERE, "hook_ew.c")]);
  execFileSync("cc", [...CFLAGS, "-shared", "-fPIC", "-I", GEN, "-o", join(TMP, "gate_hook.so"), resolve(HERE, "gate_hook.c"), "-ldl"]);
  for (const name of ["ok", "noset", "dup", "stuck", "nopush", "early"])
    execFileSync("cc", [...CFLAGS, "-o", join(TMP, `gate_driver_${name}`), resolve(HERE, "gate_driver.c"),
      "-L", TMP, `-l:ew_hook_${name}.so`, "-Wl,-rpath," + TMP, "-ldl"]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

const run = (variant: string, lines: string[]) =>
  execFileSync(BIN, [join(TMP, variant)], { input: lines.join("\n") + "\n" }).toString().trim().split("\n");

test("only doSetVirtualLvState sees not away; other callers keep the real value; restore undoes it", () => {
  assert.deepEqual(run("good", [
    "set 1", "arm", "patched", "prot", "inside", "other",
    "set 0", "inside", "other",
    "set 1", "restore", "patched", "inside", "other", "prot",
  ]), [
    "arm 0 ok",
    "patched 1",
    "prot 1",
    "inside 0",
    "other 1",
    "inside 0",
    "other 0",
    "restore 0",
    "patched 0",
    "inside -1",
    "other 1",
    "prot 1",
  ]);
});

test("missing symbol, size or import slot refuses to arm", () => {
  assert.deepEqual(run("no-caller", ["arm", "patched"]), [
    "arm -1 VirtualLvManager::doSetVirtualLvState symbol missing",
    "patched 0",
  ]);
  assert.deepEqual(run("no-size", ["arm", "patched"]), [
    "arm -1 VirtualLvManager::doSetVirtualLvState has no size",
    "patched 0",
  ]);
  assert.deepEqual(run("no-symbol", ["arm", "patched"]), [
    "arm -1 ProximityManager::getAway symbol missing",
    "patched 0",
  ]);
  assert.deepEqual(run("no-slot", ["arm", "patched"]), [
    "arm -1 ProximityManager::getAway import slot missing",
    "patched 0",
  ]);
});

const rb = (lib: string, status: string) =>
  execFileSync(join(TMP, "rb_driver"), [join(TMP, `rb_${lib}.so`)], { env: { ...process.env, FAKE_STATUS: status } }).toString().trim();

test("dewarp readback resolves the dji_glasses wrapper, then EW's camera device, and refuses without symbols", () => {
  assert.equal(rb("legacy", "1"), "raw 2 src 1");
  assert.equal(rb("legacy", "2"), "raw 1 src 1");
  assert.equal(rb("ew", "1"), "raw 2 src 2");
  assert.equal(rb("ew", "3"), "raw 2 src 2");
  assert.equal(rb("ew", "4"), "raw 1 src 2");
  assert.equal(rb("ew", "0"), "raw 0 src 0");
  assert.equal(rb("ew-missing", "3"), "raw 0 src 0");
  assert.equal(rb("none", "3"), "raw 0 src 0");
});

test("E0c preload interposes the EW condition getter/update and restores the real answer", () => {
  const hook = join(TMP, "gate_hook.so");
  const runOk = execFileSync(join(TMP, "gate_driver_ok"), [], { env: { ...process.env, LD_PRELOAD: hook } }).toString().trim().split("\n");
  assert.deepEqual(runOk, [
    "arm1 -1 condition: EW VST condition not seen yet",
    "inited 1",
    "arm2 0 ok slots 1",
    "push 1 last 0",
    "observed 1 stored 1 updates 3",
    "get 1",
    "update 0",
    "restored observed 0 stored 0",
    "push2 2 last 1",
    "get 0",
  ]);
  const bare = execFileSync(join(TMP, "gate_driver_ok"), [], { env: { ...process.env, LD_PRELOAD: "" } }).toString().trim();
  assert.equal(bare, "hook absent");
  const miss = execFileSync(join(TMP, "gate_driver_noset"), [], { env: { ...process.env, LD_PRELOAD: hook } }).toString().trim().split("\n");
  assert.equal(miss[0], "arm1 -1 symbols: EW VST condition symbols missing");
  assert.ok(miss[2].startsWith("arm2 -1 symbols: EW VST condition symbols missing"), miss[2]);
  const dup = execFileSync(join(TMP, "gate_driver_dup"), [], { env: { ...process.env, LD_PRELOAD: hook } }).toString().trim().split("\n");
  assert.equal(dup[0], "arm1 -1 binding: expected 1 EW getter slot(s), found 2");
  assert.equal(dup[2], "arm2 -1 binding: expected 1 EW getter slot(s), found 2 slots 0");
  const stuck = execFileSync(join(TMP, "gate_driver_stuck"), [], { env: { ...process.env, LD_PRELOAD: hook } }).toString().trim().split("\n");
  assert.equal(stuck[2], "arm2 -1 proximity: EW permission stayed 0 after attached push slots 0");
  assert.equal(stuck[3], "push 3 last 1");
  const nopush = execFileSync(join(TMP, "gate_driver_nopush"), [], { env: { ...process.env, LD_PRELOAD: hook } }).toString().trim().split("\n");
  assert.equal(nopush[0], "arm1 -1 symbols: EW proximity push symbol missing");
  assert.equal(nopush[2], "arm2 -1 symbols: EW proximity push symbol missing slots 0");
  const early = execFileSync(join(TMP, "gate_driver_early"), [], { env: { ...process.env, LD_PRELOAD: hook } }).toString().trim().split("\n");
  assert.equal(early[2], "arm2 -1 proximity: EW permission stayed 0 after attached push slots 0");
  assert.equal(early[3], "push 3 last 1");
});
