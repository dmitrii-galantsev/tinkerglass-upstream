// Fox Hunt on the host: the core in the simulated world, every package's C test, and the app end to end
// (a simulated session through the recorder, fhlog, a replay with the HUD drawn, a scripted run with keys).
// Run: pnpm test (or tsx --test mods/foxhunt/test/foxhunt.test.ts)
import assert from "node:assert/strict";
import { type ChildProcess, execFileSync, spawn, spawnSync } from "node:child_process";
import { appendFileSync, chmodSync, existsSync, mkdirSync, openSync, readdirSync, readFileSync, rmSync, truncateSync, unlinkSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { killAll, tmpDir } from "../../../host/leftovers.ts";
import { arm64C, arm64Cmd, ccArm64, linuxC } from "../../../host/testing.ts";
import { buildHostHub } from "../../../device/runtime/tgd/test/hostbuild.ts";
import { device } from "../../../host/core/src/contract.ts";
import type { Device } from "../../../host/core/src/device.ts";
import { deviceTransport, UiDriver, type UiTransport } from "../../../host/core/src/ui.ts";
import { mcpServer } from "../../../host/cli/src/mcp.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const MOD = resolve(DIR, "..");
const REPO = resolve(MOD, "../..");
const BIN = tmpDir("tg-foxhunt-");
const CC = ["-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror", "-std=gnu11"];
const UI_FLAGS = ["-DTG_HOST", "-Wno-unused-parameter", "-Wno-format-truncation",
  "-I", join(REPO, "device/lib/ui"), "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common")];
const UI_SRC = ["device/lib/ui/ui.c", "device/lib/ui/draw.c", "device/runtime/common/tgc.c"].map((p) => join(REPO, p));
const FONTS = join(REPO, "device/lib/ui/font");
const m = (...p: string[]) => p.map((x) => join(MOD, x));
const bin = (name: string) => join(BIN, name);

type Run = { status: number | null; out: string };
const runs = new Map<string, Promise<Run>>();
const procs: ChildProcess[] = [];

function start(name: string, args: string[], env: Record<string, string> = {}): void {
  runs.set(name, new Promise((res) => {
    const p = spawn(bin(name), args, { env: { ...process.env, ...env }, cwd: REPO });
    let out = "";
    p.stdout.on("data", (d) => { out += d; });
    p.stderr.on("data", (d) => { out += d; });
    p.on("close", (status) => res({ status, out }));
  }));
}

async function passes(name: string): Promise<void> {
  const r = await runs.get(name)!;
  assert.equal(r.status, 0, `${name} failed:\n${r.out}`);
  assert.doesNotMatch(r.out, /^FAIL/m, r.out);
}

before(() => {
  const asan = process.env.TG_ASAN === "1" ? ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] : [];
  const C = (out: string, flags: string[], ...src: string[]) => {
    const libs = flags.filter((f) => f.startsWith("-l"));
    execFileSync("cc", [...asan, ...CC, ...flags.filter((f) => !f.startsWith("-l")), "-o", bin(out), ...src, ...libs]);
  };
  execFileSync("cc", [...CC, "-o", bin("fh_math_test"), join(DIR, "fh_math_test.c"), "-lm"]);
  execFileSync("cc", [...CC, "-fopenmp", "-o", bin("fh_eval"), join(DIR, "fh_eval.c"), "-lm"]);
  C("fhlog", [], ...m("tools/fhlog.c", "log/fh_logread.c"));
  C("fh_s2w_test", ["-I", join(MOD, "radio"), "-I", DIR], ...m("test/fh_s2w_test.c", "radio/fh_s2w.c"));
  C("fh_tail_test", ["-I", join(MOD, "radio"), "-I", DIR], ...m("test/fh_tail_test.c", "radio/fh_tail.c", "radio/fh_s2w.c"));
  C("fh_log_test", ["-I", join(REPO, "device/sdk"), "-pthread"], ...m("test/fh_log_test.c", "log/fh_logread.c"));
  C("fh_front_test", ["-lm"], ...m("test/fh_front_test.c", "engine/fh_front.c"));
  C("fh_calfile_test", ["-lm"], ...m("test/fh_calfile_test.c", "engine/fh_calfile.c", "engine/fh_cfg.c"));
  C("fh_replay_test", ["-lm"], ...m("test/fh_replay_test.c", "engine/fh_front.c", "engine/fh_engine.c", "engine/fh_calfile.c", "engine/fh_cfg.c"));
  C("fh_field_test", ["-lm"], ...m("test/fh_field_test.c", "engine/fh_front.c", "engine/fh_engine.c", "engine/fh_calfile.c", "engine/fh_cfg.c", "log/fh_logread.c"));
  C("fh_hud_test", [...UI_FLAGS, "-pthread", "-lm"],
    ...m("test/fh_hud_test.c", "hud/fh_hud.c", "hud/fh_raster.c", "hud/fh_dirty.c", "hud/fh_panel.c"), ...UI_SRC);
  C("fh_blend_test", [...UI_FLAGS, "-lm"], ...m("test/fh_blend_test.c", "hud/fh_raster.c", "hud/fh_dirty.c"));
  C("fh_arrow_test", [...UI_FLAGS, "-DFH_TEST_REAL_RASTER", "-pthread", "-lm"],
    ...m("test/fh_arrow_test.c", "hud/fh_arrow.c", "hud/fh_map.c", "hud/fh_screens.c", "hud/fh_raster.c", "hud/fh_dirty.c"), ...UI_SRC);
  const hud = readdirSync(join(MOD, "hud")).filter((f) => f.endsWith(".c")).map((f) => `hud/${f}`);
  const engine = readdirSync(join(MOD, "engine")).filter((f) => f.endsWith(".c")).map((f) => `engine/${f}`);
  C("foxhunt", [...UI_FLAGS, "-pthread", "-lm"],
    ...m("app/foxhunt.c", "app/fh_flow.c", "app/fh_plog.c", "app/fh_antmap.c", "app/fh_axes.c", "app/fh_report.c", "radio/fh_hold.c", "radio/fh_s2w.c", "radio/fh_tail.c", "log/fh_log.c", "log/fh_logread.c",
      ...engine, ...hud), ...UI_SRC);
  C("fh_pick_test", [...UI_FLAGS, "-pthread", "-lm"], ...m("test/fh_pick_test.c", ...hud), ...UI_SRC);
  C("fh_plog_test", [...UI_FLAGS, "-pthread", "-lm"], ...m("test/fh_plog_test.c", "app/fh_plog.c", "app/fh_antmap.c", "app/fh_axes.c", "engine/fh_cfg.c", ...hud), ...UI_SRC);
  C("fh_antmap_test", [...UI_FLAGS, "-lm"], ...m("test/fh_antmap_test.c", "app/fh_antmap.c", "app/fh_plog.c", "app/fh_axes.c"));
  C("fh_axes_test", [...UI_FLAGS, "-lm"], ...m("test/fh_axes_test.c", "app/fh_axes.c"));
  C("fh_analog_stub", ["-D_GNU_SOURCE", "-I", join(REPO, "device/sdk")], join(DIR, "fh_analog_stub.c"));
  C("fh_s2w_feed", ["-I", DIR], ...m("test/fh_s2w_feed.c"));
  buildHostHub(REPO, bin("tinkerglass_hub"));
  for (const f of engine) execFileSync("cc", [...CC, "-c", "-o", bin(`${f.replace("/", "_")}.o`), join(MOD, f)]);

  start("fh_math_test", []);
  start("fh_eval", ["6", "20", "check"], { LAYOUT: "1", OMP_NUM_THREADS: "4" });
  start("fh_s2w_test", []);
  start("fh_tail_test", [], { TMPDIR: BIN });
  start("fh_log_test", [], { FHLOG: bin("fhlog"), TMPDIR: BIN });
  start("fh_front_test", []);
  start("fh_calfile_test", []);
  start("fh_replay_test", ["1", "20"], { TMPDIR: BIN });
  start("fh_field_test", [], { TMPDIR: BIN });
  start("fh_hud_test", [], { TG_UI_FONTS: FONTS });
  start("fh_arrow_test", [], { TG_UI_FONTS: FONTS });
  start("fh_pick_test", [], { TG_UI_FONTS: FONTS });
  start("fh_blend_test", []);
  start("fh_plog_test", [], { TG_UI_FONTS: FONTS });
  start("fh_antmap_test", []);
  start("fh_axes_test", []);
});
after(async () => {
  await killAll(procs);
  rmSync(BIN, { recursive: true, force: true });
});

test("conventions, harmonics, ring and range", () => passes("fh_math_test"));
test("calibration learns the patterns and the estimator finds the transmitter (simulated)", () => passes("fh_eval"));
test("the radio log parser (synthetic records)", () => passes("fh_s2w_test"));
test("following the newest radio log file", () => passes("fh_tail_test"));
test("the session recorder, reader and fhlog", () => passes("fh_log_test"));
test("front end: tick map, blocks, statistics", () => passes("fh_front_test"));
test("calibration file and settings text", () => passes("fh_calfile_test"));
test("engine replay reproduces BLK and EST and finds the transmitter", () => passes("fh_replay_test"));
// reads the owner's sessions from ~/git/ai/foxhunt-research (or FH_FIELD_DIR); skipped where they are not
test("Learn antennas on the field sessions of 2026-12-10: a Quick saves, bad runs fail with a reason", () => passes("fh_field_test"));
test("HUD: raster, dirty boxes and flat elements", () => passes("fh_hud_test"));
test("HUD: arrow, minimap and calibration screen", () => passes("fh_arrow_test"));
test("PICK: scan results, rows, keys and the digit editor", () => passes("fh_pick_test"));
test("Phase log: the flow against a pretended runner, Find, the screen, its words, the head's signs and its cost", () => passes("fh_plog_test"));
test("Map antennas: the steps, verdicts and points against a model of the goggles and a wearer", () => passes("fh_antmap_test"));
test("Axes check: recorded nods, turns, a still boot and the fan boots; a scripted wearer with reversed axes and drift", () => passes("fh_axes_test"));

// libm rounds exp, log, pow and the trigonometry differently on the goggles (Android 9) and on a PC, so a replay there
// would not match the live session bit for bit: the engine uses core/fh_dmath.h instead.
test("the engine calls no libm function that rounds differently between platforms", () => {
  const banned = /^(a?sin|a?cos|a?tan|atan2|sincos|exp|exp2|exp10|expm1|log|log2|log10|log1p|pow|[sc]osh|tanh|cbrt|hypot)f?$/;
  const objs = readdirSync(BIN).filter((f) => f.startsWith("engine_") && f.endsWith(".o"));
  assert.ok(objs.length >= 4, `${objs}`);
  for (const o of objs) {
    const used = execFileSync("nm", ["-u", bin(o)], { encoding: "utf8" }).split("\n").map((l) => l.trim().split(/\s+/).pop() ?? "");
    assert.deepEqual(used.filter((n) => banned.test(n.replace(/@.*/, ""))), [], o);
  }
});
test("HUD: row blends equal fh_blend_px", () => passes("fh_blend_test"));
arm64C.test("HUD: the NEON row blends equal fh_blend_px (goggles' CPU under qemu)", () => {
  const out = join(BIN, "fh_blend_test-arm64");
  ccArm64(out, m("test/fh_blend_test.c", "hud/fh_raster.c", "hud/fh_dirty.c"), [...CC, ...UI_FLAGS, "-lm"]);
  const r = spawnSync(arm64Cmd, [out], { encoding: "utf8", timeout: 120000 });
  assert.equal(r.status, 0, r.stdout + r.stderr);
  assert.match(r.stdout, /^PASS/m);
});

function ppm(path: string): { w: number; h: number; px: Buffer } {
  const b = readFileSync(path);
  const head = b.subarray(0, 32).toString("latin1").split(/\s+/);
  const w = Number(head[1]), h = Number(head[2]);
  return { w, h, px: b.subarray(b.length - w * h * 3) };
}

test("the app: a simulated session, fhlog, replay with the HUD, keys", () => {
  const root = join(BIN, "root");
  mkdirSync(join(root, "mnt/media_rw/sdcard0"), { recursive: true });
  mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
  const env = { ...process.env, TG_ROOT: root, TG_RUN_ROOT: join(root, "run"), TG_UI_FONTS: FONTS, TG_UI_CHECK_RECTS: "1" };
  const run = (args: string[], extra: Record<string, string> = {}) =>
    spawnSync(bin("foxhunt"), args, { env: { ...env, ...extra }, encoding: "utf8", timeout: 120000 });

  const sim = run(["--sim", "20"]);
  assert.equal(sim.status, 0, `--sim failed:\n${sim.stdout}${sim.stderr}`);
  const ses = /^session: (.+)$/m.exec(sim.stdout)?.[1];
  assert.ok(ses && existsSync(join(ses, "meta.txt")), sim.stdout);
  assert.match(sim.stdout, /calibration verdict [23]/, "Learn antennas (Full) saved a usable or good calibration");
  const chk = spawnSync(bin("fhlog"), ["check", ses], { encoding: "utf8" });
  assert.equal(chk.status, 0, chk.stdout);

  const dump = join(BIN, "dump");
  mkdirSync(dump);
  const rep = run(["--replay", ses, "--fps", "0.25", "--out", join(BIN, "replays")], { TG_UI_DUMP: join(dump, "f-%03d.ppm") });
  assert.equal(rep.status, 0, `--replay failed:\n${rep.stdout}${rep.stderr}`);
  const m1 = /replay: (\d+) blocks, (-?\d+) mismatches \((\d+) BLK and (\d+) EST/.exec(rep.stdout);
  assert.ok(m1, rep.stdout);
  assert.ok(Number(m1[1]) > 7000 && Number(m1[3]) > 700 && Number(m1[4]) > 700, rep.stdout);
  assert.equal(Number(m1[2]), 0, `the replay differs from the session:\n${rep.stdout}`);

  const frames = readdirSync(dump).filter((f) => f.endsWith(".ppm")).sort();
  assert.ok(frames.length >= 15, `${frames.length} frames`);
  const { w, px } = ppm(join(dump, frames[frames.length - 1]));
  const at = (x: number, y: number) => [px[(y * w + x) * 3], px[(y * w + x) * 3 + 1], px[(y * w + x) * 3 + 2]];
  const bg = at(5, 5);
  const drawn = (x0: number, y0: number, x1: number, y1: number) => {
    let n = 0;
    for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++) {
      const p = at(x, y);
      if (Math.abs(p[0] - bg[0]) + Math.abs(p[1] - bg[1]) + Math.abs(p[2] - bg[2]) > 30) n++;
    }
    return n;
  };
  assert.ok(bg[0] + bg[1] + bg[2] < 40, `background ${bg}`);
  assert.equal(drawn(0, 0, 1920, 90) + drawn(0, 990, 1920, 1080) + drawn(0, 90, 160, 990) + drawn(1760, 90, 1920, 990), 0,
    "nothing outside the safe area");
  assert.ok(drawn(700, 150, 1220, 510) > 20000, "the arrow is drawn during the hunt");
  assert.ok(drawn(660, 900, 1260, 924) > 2000, "the level bar is drawn");

  const keys = run(["--hunt"], { TG_UI_KEYS: "UP,UP*,UP*,OK,DOWN,DOWN,DOWN,DOWN,OK,BACK" });
  assert.equal(keys.status, 0, `the keys run failed:\n${keys.stdout}${keys.stderr}`);
  const base = dirname(ses);
  const live = readdirSync(base).map((d) => join(base, d)).filter((d) => d !== ses);
  assert.equal(live.length, 1, `sessions: ${readdirSync(base)}`);
  const meta = readFileSync(join(live[0], "meta.txt"), "utf8");
  assert.match(meta, /^running=0$/m, meta);
  const marks = spawnSync(bin("fhlog"), ["csv", "MARK", live[0]], { encoding: "utf8" }).stdout.trim().split("\n").slice(1);
  assert.deepEqual(marks.map((l) => l.split(",")[2]), ["0", "3"], "one user mark for a held UP, then the lag check's start");
  assert.equal(spawnSync(bin("fhlog"), ["check", live[0]], { encoding: "utf8" }).status, 0);
  assert.ok(!existsSync(join(root, "data/tinkerglass/run/foxhunt/status")), "the status file is removed on exit");
});

test("a live run with the hub, a growing radio log and commands mid-session replays exactly", { timeout: 90_000 }, async () => {
  const root = join(BIN, "live");
  const run = join(root, "data/tinkerglass/run");
  for (const d of ["mnt/media_rw/sdcard0", "data/tinkerglass/log", "data/tinkerglass/run/hub", "blackbox/flight0007/sdrs"])
    mkdirSync(join(root, d), { recursive: true });
  const env = { ...process.env, TG_ROOT: root, TG_RUN_ROOT: run, TG_UI_FONTS: FONTS, TG_UI_KEYS: "-" };
  const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
  const hub = spawn(bin("tinkerglass_hub"), [], { env, stdio: "ignore" });
  procs.push(hub);
  const log = join(root, "blackbox/flight0007/sdrs/S2Whole-7-1.log");
  writeFileSync(log, "");
  const feed = spawn(bin("fh_s2w_feed"), [log, "30"], { env, stdio: "ignore" });
  procs.push(feed);
  for (let i = 0; i < 80 && !existsSync(join(run, "hub/hub.sock")); i++) await sleep(25);

  const app = spawn(bin("foxhunt"), ["--hunt"], { env, stdio: ["pipe", "pipe", "pipe"] });
  procs.push(app);
  let out = "";
  app.stdout.on("data", (d) => { out += d; });
  app.stderr.on("data", (d) => { out += d; });
  const done = new Promise<number | null>((res) => app.on("close", res));
  // mark, re-zero, expert overlay on and off, Target changed in the panel, Learn antennas opened, switched to Full and
  // left, the lag check, a mark, leave
  const script = ["UP", "DOWN", "RIGHT", "LEFT", "OK", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "RIGHT", "BACK",
    "OK", "DOWN", "DOWN", "OK", "+1000", "RIGHT", "+500", "BACK", "OK", "DOWN", "DOWN", "DOWN", "DOWN", "OK", "+1000", "UP", "+1000", "BACK"];
  await sleep(2500);
  for (const k of script) {
    if (k.startsWith("+")) await sleep(Number(k.slice(1)));
    else { app.stdin.write(`${k}\n`); await sleep(300); }
  }
  assert.equal(await done, 0, out);
  feed.kill("SIGTERM");
  hub.kill("SIGTERM");

  const base = join(root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt");
  const ses = join(base, readdirSync(base)[0]);
  const info = spawnSync(bin("fhlog"), ["info", ses], { encoding: "utf8" }).stdout;
  const count = (t: string) => Number(new RegExp(`^${t} +(\\d+)`, "m").exec(info)?.[1] ?? 0);
  assert.ok(count("IMU") > 0 && count("LVL") > 0 && count("CHAN") > 0, info);
  const cmds = spawnSync(bin("fhlog"), ["csv", "KEY", ses], { encoding: "utf8" }).stdout.trim().split("\n").slice(1)
    .map((l) => Number(l.split(",")[1])).filter((k) => k >= 128).map((k) => k - 128);
  assert.ok(new Set(cmds).size >= 6, `engine commands in the session: ${cmds}`);
  const rep = spawnSync(bin("foxhunt"), ["--replay", ses, "--fps", "0", "--out", join(BIN, "live-replay")], { env, encoding: "utf8" });
  const r = /replay: (\d+) blocks, (-?\d+) mismatches \((\d+) BLK/.exec(rep.stdout);
  assert.ok(r && Number(r[3]) > 100, `${rep.stdout}${rep.stderr}`);
  assert.equal(Number(r[2]), 0, rep.stdout);
});

test("DJI's radio log at the end of its last file: Radio log full, in the session and the log", { timeout: 30_000 }, async () => {
  const root = join(BIN, "full");
  const sdrs = join(root, "blackbox/flight0367/sdrs");
  for (const d of ["mnt/media_rw/sdcard0", "data/tinkerglass/log", "blackbox/flight0367/sdrs"]) mkdirSync(join(root, d), { recursive: true });
  writeFileSync(join(sdrs, "S2Whole-0367-98.log"), "");
  writeFileSync(join(sdrs, "S2Whole-0367-99.log"), "");
  truncateSync(join(sdrs, "S2Whole-0367-99.log"), 104866590);
  const env = { ...process.env, TG_ROOT: root, TG_RUN_ROOT: join(root, "data/tinkerglass/run"), TG_UI_FONTS: FONTS, TG_UI_KEYS: "-" };
  const app = spawn(bin("foxhunt"), ["--hunt"], { env, stdio: ["pipe", "pipe", "pipe"] });
  procs.push(app);
  let out = "";
  app.stdout.on("data", (d) => { out += d; });
  app.stderr.on("data", (d) => { out += d; });
  const done = new Promise<number | null>((res) => app.on("close", res));
  await new Promise((r) => setTimeout(r, 4000));
  app.stdin.write("BACK\n");
  assert.equal(await done, 0, out);
  const base = join(root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt");
  const ses = join(base, readdirSync(base)[0]);
  const txt = spawnSync(bin("fhlog"), ["csv", "TXT", ses], { encoding: "utf8" }).stdout;
  assert.match(txt, /Radio log full: S2Whole-0367-99\.log ended at 104866590 bytes/, txt);
  const src = spawnSync(bin("fhlog"), ["csv", "SRC", ses], { encoding: "utf8" }).stdout.trim().split("\n").slice(1).map((l) => l.split(",")[1]);
  assert.deepEqual(src, ["1", "7"], "the log is opened, then found full");
  assert.match(readFileSync(join(root, "data/tinkerglass/run/foxhunt/foxhunt.log"), "utf8"), /Radio log full/);
});

test("fh_hold against Analog FPV's radio service", () => {
  execFileSync("cc", [...CC, "-D_GNU_SOURCE", "-DFH_HOLD_TOUCH_MS=20", "-I", join(REPO, "device/sdk"), "-I", join(MOD, "radio"),
    "-o", bin("fh_hold_test"), join(DIR, "fh_hold_test.c"), join(MOD, "radio/fh_hold.c"), "-lpthread"]);
  const r = spawnSync(bin("fh_hold_test"), { env: { ...process.env, TMPDIR: BIN }, encoding: "utf8", timeout: 60_000 });
  assert.equal(r.status, 0, `fh_hold_test failed:\n${r.stdout}${r.stderr}`);
});

// The app against Analog FPV's real radio service (test/fh_analog_stub.c: service.c with a pretended radio, started by
// a stand-in for the preload's worker), keys on stdin as they come.
type Rig = { root: string; analog: string; status: string; env: Record<string, string>; worker?: ChildProcess };
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
const read = (p: string) => (existsSync(p) ? readFileSync(p, "utf8") : "");

function rig(name: string, workerEnv: Record<string, string> = {}): Rig {
  const root = join(BIN, name);
  const analog = join(root, "data/tinkerglass/data/analog");
  for (const d of ["mnt/media_rw/sdcard0", "data/tinkerglass/log", "data/tinkerglass/config", "data/tinkerglass/run/display",
    "vendor/tinkerglass/current"])
    mkdirSync(join(root, d), { recursive: true });
  mkdirSync(analog, { recursive: true });
  writeFileSync(join(root, "vendor/tinkerglass/current/settings"),
    "enum\tfoxhunt\twidth\t10\tReceive width (MHz)\t10|20\nlive\tfoxhunt\twidth\n" +
    "int\tfoxhunt\tfreq_mhz\t0\tLast channel\nlive\tfoxhunt\tfreq_mhz\n");
  const run = join(root, "data/tinkerglass/run");
  const env = { ...process.env, TG_ROOT: root, TG_RUN_ROOT: run, TG_UI_FONTS: FONTS, TG_UI_KEYS: "-", TG_UI_CHECK_RECTS: "1" } as Record<string, string>;
  const r: Rig = { root, analog, status: join(run, "foxhunt/status"), env };
  if (workerEnv.none !== "1") {
    r.worker = spawn(bin("fh_analog_stub"), ["worker", analog], { env: { ...env, ...workerEnv }, stdio: "ignore" });
    procs.push(r.worker);
  }
  return r;
}

async function until(what: string, ok: () => boolean, ms = 10000): Promise<void> {
  for (const end = Date.now() + ms; Date.now() < end; await sleep(25)) if (ok()) return;
  assert.fail(`waited ${ms} ms for ${what}`);
}

function app(r: Rig, extra: Record<string, string> = {}) {
  const p = spawn(bin("foxhunt"), [], { env: { ...r.env, ...extra }, stdio: ["pipe", "pipe", "pipe"] });
  procs.push(p);
  let out = "";
  p.stdout.on("data", (d) => { out += d; });
  p.stderr.on("data", (d) => { out += d; });
  const done = new Promise<number | null>((res) => p.on("close", res));
  return {
    keys: async (...k: string[]) => { for (const x of k) { p.stdin.write(`${x}\n`); await sleep(150); } },
    done, out: () => out,
  };
}

const home = (r: Rig) => read(r.status);
const radio = (r: Rig) => read(join(r.analog, "analog.status"));
const seen = (r: Rig) => read(join(r.analog, "analog.cmd.seen"));
const stub = (r: Rig) => read(join(r.analog, "stub.log"));

test("the radio lease: search, pick, hunt, width, a new pick, leave", { timeout: 60_000 }, async () => {
  const r = rig("lease");
  writeFileSync(join(r.analog, "scan-results.txt"), "# band ch freq_mhz nf_hex rms est_dbm hit\nR 2 5695 0 900.00 -48 1\nF 1 5740 0 300.00 -60 0\n");
  const dump = join(BIN, "lease-dump");
  mkdirSync(dump);
  const a = app(r, { TG_UI_DUMP: join(dump, "f-%03d.ppm") });
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await sleep(300);
  assert.equal(seen(r), "", "nothing is sent before OK");
  assert.ok(!existsSync(join(r.analog, "analog.cmd")));

  await a.keys("UP", "OK");                                   // Search: the radio is O4's, so it may
  await until("the search's results", () => read(join(r.analog, "scan-results.txt")).includes("5705"));
  await until("the search done", () => /^state=searched$/m.test(radio(r)));
  await sleep(500);
  await a.keys("DOWN", "OK");                                 // R2 5695, the strongest
  await until("HUNT on 5695", () => /^value=5695  ·  10$/m.test(home(r)), 15000);
  assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\nbw_mhz=10\n/);

  await a.keys("OK", "DOWN", "RIGHT", "BACK");                // the panel's Width: 20 MHz, the radio retuned
  await until("20 MHz", () => /^bw_mhz=20$/m.test(radio(r)) && /^value=5695  ·  20$/m.test(home(r)));
  await a.keys("OK", "OK");                                   // the panel's Channel: PICK, the radio kept
  await until("PICK with the radio kept", () => /^value=Pick$/m.test(home(r)));
  assert.match(radio(r), /^state=holding$/m);
  await sleep(1500);
  assert.match(radio(r), /^state=holding$/m, "the lease is touched while PICK is open");
  await a.keys("DOWN", "DOWN", "DOWN", "OK");                 // Last, Search off, R2, F1 5740
  await until("HUNT on 5740", () => /^value=5740  ·  20$/m.test(home(r)), 15000);
  await sleep(11000);                                         // longer than the lease's 10 s staleness
  assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5740\nbw_mhz=20\n/, "still held");

  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
  await until("the radio back on O4", () => /^state=digital$/m.test(radio(r)));
  assert.equal(seen(r), "search all\nhold freq 5695 bw 10 holder foxhunt\nhold freq 5695 bw 20 holder foxhunt\n" +
    "hold freq 5740 bw 20 holder foxhunt\n");
  assert.equal(stub(r), "load\nstock\n", "one load for the search and the hold, one stock at the end");
  assert.match(home(r), /^tone=grey\nvalue=Off\ndetail=5740  ·  20\n/, "Home keeps the channel");
  assert.doesNotMatch(home(r), /^pid=/m);
  const conf = read(join(r.root, "data/tinkerglass/config/foxhunt.conf"));
  assert.match(conf, /^freq_mhz=5740$/m);
  assert.match(conf, /^width=20$/m);
  assert.ok(readdirSync(dump).length >= 5, "screens were drawn");
  writeFileSync(join(BIN, "lease-dump.txt"), readdirSync(dump).sort().join("\n"));
});

test("the radio lease: opening over Analog FPV's picture takes its channel and gives the picture back", { timeout: 30_000 }, async () => {
  const r = rig("picture");
  appendFileSync(join(r.analog, "analog.cmd"), "set-mode analog band R ch 5 freq 5806\n");
  await until("the picture", () => /^state=viewing$/m.test(radio(r)));
  const a = app(r);
  await until("HUNT on the picture's channel", () => /^value=5806  ·  10$/m.test(home(r)), 15000);
  const log = read(join(r.root, "data/tinkerglass/run/foxhunt/foxhunt.log"));
  assert.match(log, /full screen in \d+ ms/, "the overlay gives way to the full screen");
  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
  await until("the picture back", () => /^state=viewing$/m.test(radio(r)) && /^freq_mhz=5806$/m.test(radio(r)));
  assert.equal(seen(r), "set-mode analog band R ch 5 freq 5806\nhold freq 5806 bw 10 holder foxhunt\n");
  assert.equal(stub(r), "load\n", "no reload and no stock: the picture comes back");
});

test("the radio lease: another holder, and Analog FPV not installed", { timeout: 30_000 }, async () => {
  const r = rig("busy", { none: "1" });
  const lock = spawn(bin("fh_analog_stub"), ["lock", join(r.analog, "hold.lock")], { stdio: "ignore" });
  procs.push(lock);
  writeFileSync(join(r.analog, "analog.status"), "state=holding\nlink=0\nholder=other\nfreq_mhz=5740\nbw_mhz=10\n");
  writeFileSync(join(r.analog, "service.lock"), "");
  await sleep(300);
  const a = app(r);
  await until("the note", () => /^tone=amber\nvalue=Radio busy\n/m.test(home(r).replace(/^(pid|start)=.*\n/gm, "")));
  await a.keys("OK");
  assert.equal(await a.done, 0, a.out());
  assert.ok(!existsSync(join(r.analog, "analog.cmd")), "nothing sent");
  lock.kill("SIGTERM");

  writeFileSync(join(r.root, "vendor/tinkerglass/current/index"), "tinkerglass-index 1\nmod foxhunt 0.1.0 mod\n");
  const b = app(r);
  await until("Analog off", () => /^detail=Analog off$/m.test(home(r)));
  await b.keys("OK", "BACK");                                 // OK takes nothing, Back leaves
  assert.equal(await b.done, 0, b.out());
  assert.ok(!existsSync(join(r.analog, "analog.cmd")), "nothing sent");
});

test("the radio lease: the radio fails while it is taken", { timeout: 30_000 }, async () => {
  const r = rig("fails", { STUB_LOAD_FAIL: "1" });
  writeFileSync(join(r.analog, "analog.status"), "state=failed\nlink=0\n");     // an old failure is not this one
  const a = app(r);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await a.keys("DOWN", "OK", "OK");                          // no results: Search, Type, Width; OK on Type, OK takes 5695
  await until("TAKE", () => /^value=Radio$/m.test(home(r)));
  await until("the failure", () => /^tone=red\nvalue=Pick\ndetail=Radio failed\n/m.test(home(r).replace(/^(pid|start)=.*\n/gm, "")), 15000);
  assert.equal(stub(r), "load failed\n".repeat(4) + "stock\n", "four tries, then the stock radio");
  assert.match(radio(r), /^state=failed$/m);
  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
  assert.equal(seen(r), "hold freq 5695 bw 10 holder foxhunt\n");
  assert.equal(home(r), "", "a failed take is not remembered");
});

// ---- tg ui and tg mcp over the host build (device/core/settings/test/rig.ts is the console's; this is
// Fox Hunt's): a fake sendevent turns the driver's key presses into lines on the app's stdin, and a
// watcher takes launch requests as core.menu does.
type UiRig = Rig & {
  run: string; fifo: string;
  state: string; req: string; dev: Device; transport: UiTransport;
  app: ChildProcess | null; watcher: ReturnType<typeof setInterval> | null;
};

function uiRig(name: string): UiRig {
  const base = rig(name);
  const run = join(base.root, "data/tinkerglass/run");
  mkdirSync(join(run, "menu"), { recursive: true });
  mkdirSync(join(base.root, "blackbox/flight0007/sdrs"), { recursive: true });
  const feedLog = join(base.root, "blackbox/flight0007/sdrs/S2Whole-7-1.log");
  writeFileSync(feedLog, "");
  const feed = spawn(bin("fh_s2w_feed"), [feedLog, "600"], { env: base.env, stdio: "ignore" });
  procs.push(feed);
  const binDir = join(base.root, "bin");
  mkdirSync(binDir);
  const fifo = join(base.root, "keys");
  execFileSync("mkfifo", [fifo]);
  const cases = Object.entries(device.keys)
    .map(([n, k]) => `  */${k.dev}:${k.code}:1) echo ${n} >> ${fifo};;`).join("\n");
  writeFileSync(join(binDir, "sendevent"), `#!/bin/sh\ncase "$1:$3:$4" in\n${cases}\nesac\n`);
  chmodSync(join(binDir, "sendevent"), 0o755);
  const sh = async (cmd: string) => {
    const mapped = cmd.replace(/(^|[\s'"=(;])\/(vendor|data|mnt)(?=\/)/g, `$1${base.root}/$2`);
    const p = spawnSync("sh", ["-c", mapped], { encoding: "utf8", timeout: 20000,
      env: { ...process.env, PATH: `${binDir}:${process.env.PATH}` } });
    return { out: (p.stdout ?? "") + (p.stderr ?? ""), code: p.status ?? -1 };
  };
  const dev: Device = { label: "foxhunt-rig", reconnect: async () => {}, sh, push: async () => {}, pull: async () => new Uint8Array() };
  const r: UiRig = { ...base, run, fifo, state: join(run, "ui.state"), req: join(run, "ui.state.req"), dev,
    transport: deviceTransport(dev), app: null, watcher: null };
  r.watcher = setInterval(() => takeLaunch(r), 25);
  return r;
}

function startApp(r: UiRig) {
  const fd = openSync(r.fifo, "r+");
  const p = spawn(bin("foxhunt"), [], { env: r.env, stdio: [fd, "ignore", "ignore"] });
  procs.push(p);
  r.app = p;
}

/** core.menu: takes a launch request and starts the entry it names */
function takeLaunch(r: UiRig) {
  let files: string[] = [];
  try { files = readdirSync(join(r.run, "menu")); } catch { return; }
  for (const f of files) {
    if (!f.startsWith("launch-")) continue;
    const text = read(join(r.run, "menu", f)).trim();
    unlinkSync(join(r.run, "menu", f));
    if (text.split(/\s+/)[0] === "foxhunt") startApp(r);
  }
}

function stopRig(r: UiRig) {
  if (r.watcher) clearInterval(r.watcher);
  r.watcher = null;
}

const channels = "# band ch freq_mhz nf_hex rms est_dbm hit\nR 2 5695 0 900.00 -48 1\nF 1 5740 0 300.00 -60 0\n";

test("tg ui drives Fox Hunt: PICK, Width, a channel, HUNT's numbers, the panel, back, leave", { timeout: 120_000 }, async () => {
  const r = uiRig("uidrive");
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  startApp(r);
  await sleep(800);
  assert.ok(!existsSync(r.state) && !existsSync(r.req), "no state is written while no host asks");
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    const s = await d.open();
    assert.equal(s.screen, "pick");
    await d.expect("screen=pick app=foxhunt");
    await d.set("Width", "20");
    await d.expect("row:Width=20");
    await d.select("R2 5695");
    await d.ok();
    const hunt = await d.wait("screen=hunt field:channel=5695 field:bw=20 field:radio=holding field:fps=60", 20000);
    assert.ok(Number(hunt!.fields.level_db) < 0, `level_db ${hunt!.fields.level_db}`);
    assert.match(hunt!.fields.ant, /^-?\d+ -?\d+ -?\d+ -?\d+$/);
    await d.expect("field:cal=None field:conf>=0 field:el>=-90 field:el<=90");
    await d.expect("field:level_db<-20");
    const seqs = new Set<string>();
    for (let i = 0; i < 40; i++) {
      const text = read(r.state);
      if (/^screen\thunt$/m.test(text)) assert.match(text, /^field\tchannel\t5695$/m, "a hunt state without its fields");
      seqs.add(/^seq\t(\d+)$/m.exec(text)?.[1] ?? "");
      await sleep(50);
    }
    assert.ok(seqs.size <= 12, `${seqs.size} writes in 2 s: live fields at most four a second`);
    await d.end();
    await sleep(600);
    assert.ok(!existsSync(r.state), "nothing is written once the request is withdrawn");
    const fresh = await new UiDriver(deviceTransport(r.dev), { log: () => {} }).read();
    assert.equal(fresh?.screen, "hunt", "a new host's first state is the screen that is up");
    assert.equal(fresh?.fields.channel, "5695", "with its fields");
    await d.read();
    await d.ok();
    await d.expect("screen=panel row:Width=20");
    await d.back();
    await d.wait("screen=hunt");
    await d.close();
    assert.ok(!d.state?.open, "the app closed");
    await until("the radio back on O4", () => /^state=digital$/m.test(radio(r)), 10000);
    await d.end();
    assert.ok(!existsSync(r.req), "the request is withdrawn");
  } finally {
    await d.end();
    stopRig(r);
  }
});

test("tg mcp opens Fox Hunt through a launch request and drives it", { timeout: 120_000 }, async () => {
  const r = uiRig("uimcp");
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  const s = mcpServer(async () => r.dev, { allow: [], allowConfig: false });
  let id = 0;
  type Reply = { content: { type: string; text: string }[]; isError?: boolean };
  const call = async (name: string, args: Record<string, unknown> = {}) =>
    ((await s.handle({ jsonrpc: "2.0", id: ++id, method: "tools/call", params: { name, arguments: args } })) as { result: Reply }).result;
  try {
    const open = await call("ui_open", { app: "foxhunt" });
    assert.notEqual(open.isError, true, open.content[0].text);
    assert.match(open.content[0].text, /screen "pick"/);
    await call("ui_expect", { predicate: "screen=pick" });
    await call("ui_set", { row: "Width", value: "20" });
    await call("ui_select", { row: "R2 5695" });
    await call("ui_press", { keys: ["OK"] });
    const hunt = await call("ui_wait", { predicate: "screen=hunt field:channel=5695 field:bw=20", timeout_ms: 20000 });
    assert.notEqual(hunt.isError, true, hunt.content[0].text);
    assert.match((await call("ui_state")).content[0].text, /^foxhunt: screen "hunt".*\nfields: .*channel=5695/m);
    await call("ui_close");
    assert.match((await call("ui_state")).content[0].text, /closed/);
    await s.close();
    assert.ok(!existsSync(r.req), "the server withdrew its request");
  } finally {
    await s.close();
    stopRig(r);
  }
});

// Map antennas through tg ui, as the worker on the goggles checks it: Skip through, Done on the folds, nothing written
// without Save, Redo, Back leaves Map and keeps the screen
async function mapScript(d: UiDriver, r: UiRig) {
  await d.select("Map");
  await d.ok();
  await d.wait("field:map.on=1 field:map.src=log field:map.step=still", 3000);
  for (const step of ["still", "fold_l", "fold_r", "brow_l", "brow_r", "nose", "fold_down", "unfold", "tilt_l", "tilt_r"]) {
    const st = await d.wait(`field:map.step=${step}`, 15000);
    if (step === "fold_down" || step === "unfold") {
      assert.deepEqual(st!.items.map((i) => i.label), ["Done", "Again", "Skip"], step);
      await d.select("Done");
      await d.ok();
      await d.wait(`field:map.last~${step}`, 15000);
    } else {
      await d.select("Skip");
      await d.ok();
    }
  }
  const end = await d.wait("field:map.step=summary", 5000);
  assert.deepEqual(end!.items.map((i) => i.label), ["Redo"], "nothing placed: only Redo");
  assert.match(end!.fields["map.steps"], /^skipped( skipped){5} \w+ \w+ skipped skipped$/);
  assert.equal(end!.fields["map.place"], "- - - - - -");
  assert.ok(!existsSync(join(r.root, "data/tinkerglass/data/foxhunt/antennas.txt")), "nothing written without Save");
  await d.select("Redo");
  await d.ok();
  await d.wait("field:map.step=still field:map.n=1", 3000);
  await d.back();
  await d.wait("screen=phase field:map.on=0 field:plog.state=ready", 3000);
}

// Axes check through tg ui, as the worker on the goggles can check it: Skip through, nothing written before Done or
// Wrong, Back leaves; then Done writes axes.txt
async function axesScript(d: UiDriver, r: UiRig) {
  const axesFile = join(r.root, "data/tinkerglass/data/foxhunt/axes.txt");
  for (const finish of ["Back", "Done"]) {
    await d.select("Axes");
    await d.ok();
    await d.wait("field:axes.on=1 field:axes.step=still", 3000);
    for (const step of ["still", "tilt_r", "tilt_l", "up", "down", "turn_r", "turn_l", "aim"]) {
      const st = await d.wait(`field:axes.step=${step}`, 5000);
      assert.deepEqual(st!.items.map((i) => i.label), step === "aim" ? ["OK", "Skip"] : ["Again", "Skip"], step);
      await d.select("Skip");
      await d.ok();
    }
    const end = await d.wait("field:axes.step=summary", 5000);
    assert.deepEqual(end!.items.map((i) => i.label), ["Done", "Wrong"]);
    assert.equal(end!.fields["axes.steps"], Array(10).fill("skipped").join(" "));
    assert.ok(!existsSync(axesFile), "nothing written before Done");
    if (finish === "Back") await d.back();
    else { await d.select("Done"); await d.ok(); }
    await d.wait("screen=phase field:axes.on=0", 3000);
  }
  assert.match(read(axesFile), /^made \S+ boot_s \d+\nrest skipped\nroll right - left - open\n[^]*arrow ok\n$/);
}

// The Phase log end to end: Analog FPV's real service (pretended radio) shows its picture, Fox Hunt holds the radio
// over it, and the real run-cov4.sh runs fakes of cov4, hold and analog_view: the radio lent, a log, a mark, Stop,
// our hook back, the radio held again; driven through tg ui as the indoor check will.
test("Phase log through tg ui: Ready, blocked, Start, REC, Mark, Stop, Saved, the hunt again", { timeout: 120_000 }, async () => {
  const r = uiRig("plog");
  const cur = join(r.root, "vendor/tinkerglass/current/mods");
  for (const d of ["foxhunt/bin", "foxhunt/assets", "analog/bin", "analog/assets"]) mkdirSync(join(cur, d), { recursive: true });
  mkdirSync(join(r.root, "sys/fs/selinux"), { recursive: true });
  const enforce = join(r.root, "sys/fs/selinux/enforce");
  writeFileSync(enforce, "0");
  const viewLog = join(r.root, "view.log");
  const exe = (p: string, text: string) => { writeFileSync(p, text); chmodSync(p, 0o755); };
  writeFileSync(join(cur, "foxhunt/assets/radio4_hook.bin"), "capture hook");
  writeFileSync(join(cur, "analog/assets/radio_hook.bin"), "our hook");
  // the copy Fox Hunt ships, which has to be the one iqcap's own tests run
  assert.equal(readFileSync(join(MOD, "phaselog/run-cov4.sh"), "utf8"), readFileSync(join(REPO, "mods/analog/tools/iqcap/run-cov4.sh"), "utf8"));
  execFileSync("cp", [join(MOD, "phaselog/run-cov4.sh"), join(cur, "foxhunt/assets/run-cov4.sh")]);
  exe(join(cur, "analog/bin/analog_view"), `#!/bin/sh\necho "$*" >> ${viewLog}\n`);
  exe(join(cur, "foxhunt/bin/plog_hold"), `#!/bin/sh
exec flock ${r.analog}/list.lock sh -c 'i=0; while [ $i -lt 150 ] && ! grep -q "^state=paused" ${r.analog}/analog.status; do sleep 0.1; i=$((i+1)); done
grep -q "^state=paused" ${r.analog}/analog.status || { echo "did not pause"; exit 1; }; sleep 0.2; sh -c "$1"' hold "$1"
`);
  exe(join(cur, "foxhunt/bin/cov4"), `#!/bin/sh
live=; secs=$2; while [ $# -gt 0 ]; do [ "$1" = --live ] && live=$2; shift; done
stop=0; trap 'stop=1' TERM
w() { echo "seq=$1\nstate=$2\npid=$$\nerr=\nt_ms=$3\nmax_ms=$((secs * 1000))\ngain=3\nseg=0\nrestarts=0\npauses=0\nflips=0\nlost=0\nwritten=$(($3 * 220))\np=-520,-550,-610,-500\nclip=0\nph=148,-34,-28\nco=99,97,98" > $live.tmp; mv $live.tmp $live; }
i=0; while [ $stop = 0 ] && [ $i -lt $((secs * 10)) ]; do i=$((i+1)); if [ $i -lt 4 ]; then w $i search 0; else w $i recording $(( (i - 3) * 100 )); fi; sleep 0.1; done
w $((i+1)) ended $(( i * 100 )); echo "COV4 OK"
`);
  const getenforce = join(r.root, "getenforce");
  exe(getenforce, "#!/bin/sh\necho Permissive\n");
  const sum = execFileSync("sha256sum", [join(cur, "foxhunt/assets/radio4_hook.bin")], { encoding: "utf8" }).split(" ")[0];
  Object.assign(r.env, { COV4_GETENFORCE: getenforce, COV4_AWK: "awk", COV4_SETSID: "setsid", FH_PLOG_CAPSUM: sum });

  appendFileSync(join(r.analog, "analog.cmd"), "set-mode analog band R ch 2 freq 5695\n");
  await until("the picture", () => /^state=viewing$/m.test(radio(r)));
  startApp(r);
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    await d.open();
    await d.wait("screen=hunt field:channel=5695 field:radio=holding", 20000);
    await d.ok();
    await d.select("Phase log");
    await d.ok();
    await d.wait("screen=phase field:plog.state=ready field:plog.unit=dBm field:plog.find=off", 5000);
    await mapScript(d, r);
    await axesScript(d, r);
    writeFileSync(enforce, "1");
    await d.wait("field:plog.state=blocked field:plog.why=selinux", 3000);
    writeFileSync(enforce, "0");
    await d.wait("field:plog.state=ready", 3000);
    await d.select("Start");
    await d.ok();
    await d.wait("field:plog.state=starting", 3000);
    const rec = await d.wait("field:plog.state=rec field:plog.unit=dB", 30000);
    assert.equal(rec!.fields["plog.level"], "-52 -55 -61 -50", "the live file's levels, dB");
    assert.equal(rec!.fields["plog.phase"], "148 -34 -28");
    assert.equal(rec!.fields["plog.coh"], "99 97 98");
    assert.match(radio(r), /^state=paused$/m, "the picture paused, the lease lent");
    await d.select("Mark");
    await d.ok();
    await d.wait("field:plog.marks=1", 3000);
    await d.select("Stop");
    await d.ok();
    const saved = await d.wait("field:plog.state=saved", 60000);
    const dir = saved!.fields["plog.dir"];
    assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\n/m, "the radio held for Fox Hunt again");
    assert.match(read(join(dir, "marks.txt")), /^mark 1 \d+\n$/);
    assert.equal(read(viewLog).split("\n").filter(Boolean).map((l) => l.replace(/ \/.*\//, " ")).join(","),
      "load radio4_hook.bin,load radio_hook.bin", "the capture hook in, our hook back");
    assert.match(read(join(r.root, "data/tinkerglass/run/foxhunt/phase.live")), /^state=ended$/m);
    assert.equal((seen(r).match(/^hold freq 5695 bw 10 holder foxhunt$/gm) ?? []).length, 2, seen(r));
    await until("the runner's last word", () => /^done ok, state=holding/.test(read(join(dir, "STATUS"))), 40000);
    assert.match(read(join(dir, "run.log")), /handed over after \d+ s/);
    await d.select("Done");
    await d.ok();
    await d.wait("screen=hunt field:radio=holding", 5000);
    await d.close();
    await until("the picture back", () => /^state=viewing$/m.test(radio(r)), 15000);
  } finally {
    await d.end();
    stopRig(r);
  }
});
