// Fox Hunt on the host: the core in the simulated world, every package's C test, and the app end to end
// (a simulated session through the recorder, fhlog, a replay with the HUD drawn, a scripted run with keys).
// Run: pnpm test (or tsx --test mods/foxhunt/test/foxhunt.test.ts)
import assert from "node:assert/strict";
import { type ChildProcess, execFileSync, spawn, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { killAll, tmpDir } from "../../../host/leftovers.ts";
import { arm64C, arm64Cmd, ccArm64, linuxC } from "../../../host/testing.ts";
import { buildHostHub } from "../../../device/runtime/tgd/test/hostbuild.ts";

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
  C("fh_hud_test", [...UI_FLAGS, "-pthread", "-lm"],
    ...m("test/fh_hud_test.c", "hud/fh_hud.c", "hud/fh_raster.c", "hud/fh_dirty.c", "hud/fh_panel.c"), ...UI_SRC);
  C("fh_blend_test", [...UI_FLAGS, "-lm"], ...m("test/fh_blend_test.c", "hud/fh_raster.c", "hud/fh_dirty.c"));
  C("fh_arrow_test", [...UI_FLAGS, "-DFH_TEST_REAL_RASTER", "-pthread", "-lm"],
    ...m("test/fh_arrow_test.c", "hud/fh_arrow.c", "hud/fh_map.c", "hud/fh_screens.c", "hud/fh_raster.c", "hud/fh_dirty.c"), ...UI_SRC);
  const hud = readdirSync(join(MOD, "hud")).filter((f) => f.endsWith(".c")).map((f) => `hud/${f}`);
  const engine = readdirSync(join(MOD, "engine")).filter((f) => f.endsWith(".c")).map((f) => `engine/${f}`);
  C("foxhunt", [...UI_FLAGS, "-pthread", "-lm"],
    ...m("app/foxhunt.c", "radio/fh_s2w.c", "radio/fh_tail.c", "log/fh_log.c", "log/fh_logread.c", ...engine, ...hud), ...UI_SRC);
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
  start("fh_hud_test", [], { TG_UI_FONTS: FONTS });
  start("fh_arrow_test", [], { TG_UI_FONTS: FONTS });
  start("fh_blend_test", []);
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
test("HUD: raster, dirty boxes and flat elements", () => passes("fh_hud_test"));
test("HUD: arrow, minimap and calibration screen", () => passes("fh_arrow_test"));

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
  assert.match(sim.stdout, /calibration verdict [12]/, "Learn antennas saved a calibration");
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

  const keys = run([], { TG_UI_KEYS: "UP,UP*,UP*,OK,DOWN,OK,BACK" });
  assert.equal(keys.status, 0, `the keys run failed:\n${keys.stdout}${keys.stderr}`);
  const base = dirname(ses);
  const live = readdirSync(base).map((d) => join(base, d)).filter((d) => d !== ses);
  assert.equal(live.length, 1, `sessions: ${readdirSync(base)}`);
  const meta = readFileSync(join(live[0], "meta.txt"), "utf8");
  assert.match(meta, /^running=0$/m, meta);
  const marks = spawnSync(bin("fhlog"), ["csv", "MARK", live[0]], { encoding: "utf8" }).stdout.trim().split("\n").slice(1);
  assert.deepEqual(marks.map((l) => l.split(",")[2]), ["0", "1"], "one user mark for a held UP, then the sync wiggle's start");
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

  const app = spawn(bin("foxhunt"), [], { env, stdio: ["pipe", "pipe", "pipe"] });
  procs.push(app);
  let out = "";
  app.stdout.on("data", (d) => { out += d; });
  app.stderr.on("data", (d) => { out += d; });
  const done = new Promise<number | null>((res) => app.on("close", res));
  // mark, re-zero, expert overlay on and off, Target changed in the panel, Learn antennas started and cancelled,
  // the sync wiggle, the lag check, a mark, leave
  const script = ["UP", "DOWN", "RIGHT", "LEFT", "OK", "DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "RIGHT", "BACK", "OK", "OK",
    "+1500", "BACK", "OK", "DOWN", "OK", "+1000", "OK", "DOWN", "DOWN", "OK", "+1000", "UP", "+1000", "BACK"];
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

test("fh_hold against Analog FPV's radio service", () => {
  execFileSync("cc", [...CC, "-D_GNU_SOURCE", "-DFH_HOLD_TOUCH_MS=20", "-I", join(REPO, "device/sdk"), "-I", join(MOD, "radio"),
    "-o", bin("fh_hold_test"), join(DIR, "fh_hold_test.c"), join(MOD, "radio/fh_hold.c"), "-lpthread"]);
  const r = spawnSync(bin("fh_hold_test"), { env: { ...process.env, TMPDIR: BIN }, encoding: "utf8", timeout: 60_000 });
  assert.equal(r.status, 0, `fh_hold_test failed:\n${r.stdout}${r.stderr}`);
});
