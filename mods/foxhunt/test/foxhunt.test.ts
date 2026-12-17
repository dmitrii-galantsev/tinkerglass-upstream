// Fox Hunt on the host: the core in the simulated world, every package's C test, and the app end to end
// (a simulated session through the recorder, fhlog, a replay with the HUD drawn, a scripted run with keys).
// Run: pnpm test (or tsx --test mods/foxhunt/test/foxhunt.test.ts)
import assert from "node:assert/strict";
import { type ChildProcess, execFileSync, spawn, spawnSync } from "node:child_process";
import { chmodSync, closeSync, existsSync, mkdirSync, openSync, readdirSync, readFileSync, rmSync, truncateSync, unlinkSync, writeFileSync, writeSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { createServer } from "node:net";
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
const BIN = tmpDir("fh-");
const GEN = join(MOD, "gen");
const CC = ["-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", GEN];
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
  C("fh_hunt_sample_test", ["-pthread", "-Wl,--wrap=rename", "-I", join(MOD, "radio"), "-lm"], ...m("test/fh_hunt_sample_test.c", "receiver/view/hold.c", "receiver/view/hold_levels.c", "radio/fh_meter.c"));
  C("fh_meter_test", ["-I", join(MOD, "radio"), "-lm"], ...m("test/fh_meter_test.c", "radio/fh_meter.c"));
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
  C("foxhunt", [...UI_FLAGS, "-pthread", "-lm", "-ldl"], ...m("app/fh_gfx.c"),
    ...m("app/foxhunt.c", "app/fh_flow.c", "app/fh_plog.c", "app/fh_antmap.c", "app/fh_axes.c", "app/fh_report.c", "radio/fh_hold.c", "radio/fh_s2w.c", "radio/fh_tail.c", "radio/fh_meter.c", "log/fh_log.c", "log/fh_logread.c",
      ...engine, ...hud), ...UI_SRC);
  C("fh_hud_bench", [...UI_FLAGS, "-pthread", "-lm", "-ldl"], ...m("test/fh_hud_bench.c", ...hud), ...UI_SRC);
  C("fh_view_test", [...UI_FLAGS, "-pthread", "-ldl"], ...m("test/fh_view_test.c"));
  C("libduml_hal.so", ["-shared", "-fPIC"], ...m("test/fh_view_hal.c"));
  C("fh_pick_test", [...UI_FLAGS, "-pthread", "-lm"], ...m("test/fh_pick_test.c", ...hud), ...UI_SRC);
  C("fh_plog_test", [...UI_FLAGS, "-pthread", "-lm"], ...m("test/fh_plog_test.c", "app/fh_plog.c", "app/fh_antmap.c", "app/fh_axes.c", "engine/fh_cfg.c", ...hud), ...UI_SRC);
  C("fh_antmap_test", [...UI_FLAGS, "-lm"], ...m("test/fh_antmap_test.c", "app/fh_antmap.c", "app/fh_plog.c", "app/fh_axes.c"));
  C("fh_axes_test", [...UI_FLAGS, "-lm"], ...m("test/fh_axes_test.c", "app/fh_axes.c"));
  C("fh_phase_test", ["-lm"], join(DIR, "fh_phase_test.c"));
  C("fh_radio_stub", ["-D_GNU_SOURCE", "-DTG_HOST", "-I", join(REPO, "device/sdk"), "-I", join(MOD, "receiver/view"), "-pthread", "-lm"], join(DIR, "fh_radio_stub.c"), join(MOD, "phaselog/cov4.c"));
  C("fh_guard_test", ["-DTG_HOST", "-pthread", "-Wl,--export-dynamic", "-I", join(REPO, "device/sdk"), "-I", MOD, "-I", GEN, "-I", DIR, "-ldl"],
    join(DIR, "fh_guard_test.c"), join(MOD, "guard/aircraft.c"));
  C("fh_s2w_feed", ["-I", DIR], ...m("test/fh_s2w_feed.c"));
  buildHostHub(REPO, bin("tinkerglass_hub"));
  for (const f of engine) execFileSync("cc", [...CC, "-c", "-o", bin(`${f.replace("/", "_")}.o`), join(MOD, f)]);

  start("fh_guard_test", [], { TMPDIR: BIN });
  start("fh_math_test", []);
  start("fh_eval", ["6", "20", "check"], { LAYOUT: "1", OMP_NUM_THREADS: "4" });
  start("fh_s2w_test", []);
  start("fh_hunt_sample_test", [], { TMPDIR: BIN });
  start("fh_meter_test", []);
  start("fh_tail_test", [], { TMPDIR: BIN });
  start("fh_log_test", [], { FHLOG: bin("fhlog"), TMPDIR: BIN });
  start("fh_front_test", []);
  start("fh_calfile_test", []);
  start("fh_replay_test", ["1", "20"], { TMPDIR: BIN });
  start("fh_field_test", [], { TMPDIR: BIN });
  start("fh_hud_test", [], { TG_UI_FONTS: FONTS });
  start("fh_arrow_test", [], { TG_UI_FONTS: FONTS });
  start("fh_hud_bench", ["picture"], { TG_UI_FONTS: FONTS });
  start("fh_view_test", []);
  start("fh_pick_test", [], { TG_UI_FONTS: FONTS });
  start("fh_phase_test", []);
  start("fh_blend_test", []);
  start("fh_antmap_test", []);
  start("fh_axes_test", []);
});
after(async () => {
  await killAll(procs);
  rmSync(BIN, { recursive: true, force: true });
});

test("guard: aircraft snapshot, armed and lost-link refusal, crash recovery", () => passes("fh_guard_test"));
test("conventions, harmonics, ring and range", () => passes("fh_math_test"));
test("calibration learns the patterns and the estimator finds the transmitter (simulated)", () => passes("fh_eval"));
test("the radio log parser (synthetic records)", () => passes("fh_s2w_test"));
test("Hunt: phase packet and meter scale from four simultaneous IQ channels", async () => {
  await passes("fh_hunt_sample_test");
  assert.match((await runs.get("fh_hunt_sample_test")!).out, /160 frames, overruns 2, .*consumer dropped 1\.25%/);
});
test("the hold's four antenna level FIFO: parser and dBm conversion", () => passes("fh_meter_test"));
test("following the newest radio log file", () => passes("fh_tail_test"));
test("the session recorder, reader and fhlog", () => passes("fh_log_test"));
test("front end: tick map, blocks, statistics", () => passes("fh_front_test"));
test("calibration file and settings text", () => passes("fh_calfile_test"));
test("engine replay reproduces BLK and EST and finds the transmitter", () => passes("fh_replay_test"));
// reads the owner's sessions from ~/git/ai/foxhunt-research (or FH_FIELD_DIR); skipped where they are not
test("Learn antennas on the field sessions of 2026-12-10: a Quick saves, bad runs fail with a reason", () => passes("fh_field_test"));
test("HUD: raster, dirty boxes and flat elements", () => passes("fh_hud_test"));
test("HUD: arrow, minimap and calibration screen", () => passes("fh_arrow_test"));
test("HUD: live picture clears stock OSD and log warning", () => passes("fh_hud_bench"));
test("Real View: only close a view opened by the hunt", () => passes("fh_view_test"));
test("Real View: GFX1 refusal, dirty slots, backpressure and release", () => {
  const out = execFileSync(bin("fh_hud_bench"), ["view"], { env: { ...process.env, TG_UI_FONTS: FONTS }, encoding: "utf8" });
  assert.match(out, /Real View draw \+ copy/);
});
test("PICK: scan results, rows, keys and the digit editor", () => passes("fh_pick_test"));
test("Six calibrated phase pairs: synthetic IQ, outliers, wrap, reset and noise", () => passes("fh_phase_test"));
test("Phase log: supervisor, Find, the screen, head signs and draw budget", async () => {
  start("fh_plog_test", [], { TG_UI_FONTS: FONTS });
  await passes("fh_plog_test");
});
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

  provision(root);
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

  provision(root);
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
  provision(root);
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

test("fh_hold against Fox Hunt's guard snapshot and lease files", () => {
  execFileSync("cc", [...CC, "-D_GNU_SOURCE", "-DFH_HOLD_TOUCH_MS=20", "-I", join(REPO, "device/sdk"), "-I", join(MOD, "gen"),
    "-I", join(MOD, "radio"), "-o", bin("fh_hold_test"), join(DIR, "fh_hold_test.c"), join(MOD, "radio/fh_hold.c")]);
  const r = spawnSync(bin("fh_hold_test"), { env: { ...process.env, TMPDIR: BIN }, encoding: "utf8", timeout: 60_000 });
  assert.equal(r.status, 0, `fh_hold_test failed:\n${r.stdout}${r.stderr}`);
});

type Rig = { root: string; analog: string; status: string; env: Record<string, string>; worker?: ChildProcess; guard?: ChildProcess };
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
const read = (p: string) => (existsSync(p) ? readFileSync(p, "utf8") : "");

function provision(root: string) {
  mkdirSync(join(root, "data/tinkerglass/data/foxhunt"), { recursive: true });
  execFileSync(bin("fh_radio_stub"), ["init"], { env: { ...process.env, TG_ROOT: root } });
}

function coord(r: Rig, op: string) {
  return spawnSync(bin("fh_radio_stub"), [op], { env: r.env, timeout: 3000 }).status;
}

function rig(name: string, workerEnv: Record<string, string> = {}): Rig {
  const root = join(BIN, name);
  const analog = join(root, "data/tinkerglass/data/foxhunt");
  for (const d of ["mnt/media_rw/sdcard0", "data/tinkerglass/log", "data/tinkerglass/config", "data/tinkerglass/run/display",
    "vendor/tinkerglass/current"])
    mkdirSync(join(root, d), { recursive: true });
  provision(root);
  if (workerEnv.guard !== "late")
    writeFileSync(join(analog, "flying"), "safe=1\nstate=safe\nconnected=0\nmotors=0\n");
  const cfg = JSON.parse(readFileSync(join(MOD, "mod.json"), "utf8")).config as Record<string, { default: number; min: number; max: number; step: number; label: string }>;
  const phaseSettings = Object.entries(cfg).filter(([k]) => k.startsWith("phase_")).map(([k, v]) =>
    `int\tfoxhunt\t${k}\t${v.default}\t${v.label}\t${v.min}|${v.max}|${v.step}\nlive\tfoxhunt\t${k}\n`).join("");
  writeFileSync(join(root, "vendor/tinkerglass/current/settings"), phaseSettings +
    "enum\tfoxhunt\twidth\t10\tReceive width (MHz)\t10|20\nlive\tfoxhunt\twidth\n" +
    "int\tfoxhunt\tfreq_mhz\t0\tLast channel\nlive\tfoxhunt\tfreq_mhz\n");
  const run = join(root, "data/tinkerglass/run");
  const env = { ...process.env, TG_ROOT: root, TG_RUN_ROOT: run, TG_UI_FONTS: FONTS, TG_UI_KEYS: "-", TG_UI_CHECK_RECTS: "1" } as Record<string, string>;
  const r: Rig = { root, analog, status: join(run, "foxhunt/status"), env };
  if (workerEnv.guard !== "late") {
    r.guard = spawn(bin("fh_radio_stub"), ["guard", analog], { env, stdio: "ignore" });
    procs.push(r.guard);
  }
  if (workerEnv.none !== "1") {
    r.worker = spawn(bin("fh_radio_stub"), ["worker", analog], { env: { ...env, ...workerEnv }, stdio: "ignore" });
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
const stub = (r: Rig) => read(join(r.analog, "stub.log"));

for (const accept of [true, false]) test(`Real View: held channel, stock ${accept ? "opens" : "refuses"}`, { timeout: 30000 }, async () => {
  const r = rig(accept ? "view" : "refuse");
  const run = join(r.root, "data/tinkerglass/run");
  const planes = join(r.root, "proc/display/plane");
  mkdirSync(dirname(planes), { recursive: true });
  mkdirSync(join(run, "foxhunt"), { recursive: true });
  const free = "plane 6 - gfx1:\nuser disabled, actually disabled\nno input frame\n";
  writeFileSync(planes, free);
  let closed = false;
  const server = createServer((socket) => {
    socket.on("close", () => { closed = true; });
    if (accept) {
      writeFileSync(planes, "plane 5 - gfx0:\nfmt: argb8888\norder: 1, alpha: pixel\n" + free);
      socket.write("1");
    } else socket.end();
  });
  await new Promise<void>((resolve, reject) => server.on("error", reject).listen(join(run, "foxhunt/view.sock"), resolve));
  const a = app(r, { LD_LIBRARY_PATH: BIN });
  try {
    await until("picker", () => /^value=Pick$/m.test(home(r)));
    await a.keys("OK", "OK");
    await until("held", () => /^value=5695  ·  10$/m.test(home(r)), 15000);
    await a.keys("OK", "UP", "UP", "OK");
    const popup = join(run, "display/popup");
    if (accept) {
      await until("GFX frames", () => (a.out().match(/GFX push/g) ?? []).length >= 8);
      const frame = readFileSync(popup);
      assert.ok(frame.subarray(-1920 * 1080 * 4).every((b) => b === 0), "no second HUD in the virtual screen");
    } else {
      await until("refusal", () => closed && !existsSync(popup));
      assert.doesNotMatch(a.out(), /GFX push/);
    }
    assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\n/);
    await a.keys("BACK");
    assert.equal(await a.done, 0, a.out());
    if (accept) assert.equal(a.out().match(/GFX release/g)?.length, 1);
    await until("view released and stock returned", () => closed && /^state=digital$/m.test(radio(r)));
    assert.equal(existsSync(popup), false);
  } finally { server.close(); }
});

test("Real View: a 1280x720 type-0 display brings the HUD up", { timeout: 30000 }, async () => {
  const r = rig("view-1280");
  const run = join(r.root, "data/tinkerglass/run");
  const planes = join(r.root, "proc/display/plane");
  mkdirSync(dirname(planes), { recursive: true });
  mkdirSync(join(run, "foxhunt"), { recursive: true });
  const free = "plane 6 - gfx1:\nuser disabled, actually disabled\nno input frame\n";
  writeFileSync(planes, free);
  let closed = false;
  const server = createServer((socket) => {
    socket.on("close", () => { closed = true; });
    writeFileSync(planes, "plane 4 - video:\n\tframe    : res: 1280x720, fmt: yuv420sp-8, idx: 97265, phy: 0x24693000\n" +
      "\t\tcrop     : disabled\nplane 5 - gfx0:\n\tframe    : res: 1280x720, fmt: argb8888, idx: 0, phy: 0x2fee7000\n" +
      "\t\tcrop     : 0-0-1280-720\n\t\tblending : pos: 0-0, order: 1, alpha: pixel, alg: 0\n" + free);
    socket.write("1");
  });
  await new Promise<void>((resolve, reject) => server.on("error", reject).listen(join(run, "foxhunt/view.sock"), resolve));
  const a = app(r, { LD_LIBRARY_PATH: BIN, FH_HAL_W: "1280", FH_HAL_H: "720" });
  try {
    await until("picker", () => /^value=Pick$/m.test(home(r)));
    await a.keys("OK", "OK");
    await until("held", () => /^value=5695  ·  10$/m.test(home(r)), 15000);
    await a.keys("OK", "UP", "UP", "OK");
    const popup = join(run, "display/popup");
    await until("GFX frames", () => (a.out().match(/GFX push 1280x720/g) ?? []).length >= 8);
    assert.doesNotMatch(a.out(), /Real View unavailable/);
    const frame = readFileSync(popup);
    assert.ok(frame.subarray(-1920 * 1080 * 4).every((b) => b === 0), "no second HUD in the virtual screen");
    assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\n/);
    await a.keys("BACK");
    assert.equal(await a.done, 0, a.out());
    assert.equal(a.out().match(/GFX release/g)?.length, 1);
    await until("view released and stock returned", () => closed && /^state=digital$/m.test(radio(r)));
    assert.equal(existsSync(popup), false);
  } finally { server.close(); }
});

function picture(r: Rig) {
  const dir = join(r.analog, "../analog");
  mkdirSync(dir);
  writeFileSync(join(dir, "ui.lock"), "");
  writeFileSync(join(dir, "analog.status"), "state=viewing\nlink=1\nvideo=1\nfreq_mhz=5740\n");
  mkdirSync(join(r.root, "vendor/tinkerglass/current/mods/analog"), { recursive: true });
  assert.equal(coord(r, "picture"), 0);
}

for (const leave of ["back", "drain", "silence"]) test(`live Analog overlay: ${leave}`, { timeout: 10000 }, async () => {
  const r = rig(`overlay-${leave}`, { none: "1" });
  picture(r);
  const peer = join(r.analog, "../analog");
  writeFileSync(join(peer, "analog.status"), "state=viewing\nlink=1\nvideo=1\nfreq_mhz=5740\nhunt_bw=20\n");
  const pipe = join(peer, "picture.levels");
  execFileSync("mkfifo", [pipe]);
  const fd = openSync(pipe, "r+");
  const popup = join(r.root, "data/tinkerglass/run/display/popup");
  const log = join(r.root, "data/tinkerglass/run/foxhunt/foxhunt.log");
  const state = join(r.root, "data/tinkerglass/run/ui.state");
  writeFileSync(`${state}.req`, "overlay-test\n");
  const a = app(r);
  try {
    await until("popup", () => existsSync(popup), 2000);
    assert.equal(spawnSync("flock", ["-n", join(peer, "ui.lock"), "true"]).status, 1);
    const records = Buffer.alloc(48 * 40);
    for (let i = 0; i < 40; i++) {
      const rec = records.subarray(i * 48);
      rec.write("ANL1"); rec.writeUInt32LE(i, 4);
      rec.writeBigUInt64LE(process.hrtime.bigint() / 1000n - BigInt(40 - i) * 1000n, 8);
      for (let j = 0; j < 4; j++) rec.writeUInt32LE(1024 + j * 32, 16 + j * 4);
      rec.writeUInt16LE(5740, 36); rec[38] = 1; rec[39] = 20; rec[40] = 1;
    }
    writeSync(fd, records);
    await until("live levels", () => read(log).includes("radio levels from Analog picture"));
    await a.keys("UP", "DOWN", "OK");
    await until("picture hunt", () => /^field\tradio\tpicture$/m.test(read(state)), 1000);
    assert.match(read(state), /^field\tchannel\t5740$/m);
    assert.match(read(state), /^field\tbw\t20$/m);
    assert.match(read(state), /^field\tfps\t15$/m);
    assert.match(read(state), /^field\tmarks\t1$/m);
    if (leave === "back") await a.keys("BACK");
    if (leave === "drain") assert.equal(coord(r, "drain"), 0);
    assert.equal(await a.done, 0, a.out());
    if (leave === "silence") assert.match(read(log), /Analog levels stopped/);
    assert.equal(existsSync(popup), false);
    assert.equal(spawnSync("flock", ["-n", join(peer, "ui.lock"), "true"]).status, 0);
    assert.equal(stub(r), "");
    assert.equal(existsSync(join(r.analog, "analog.cmd")), false);
    assert.equal(existsSync(join(r.root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt")), false);
    assert.equal(coord(r, "still-viewing"), 0);
  } finally { closeSync(fd); }
});

for (const source of ["picture", "digital", "gone", "failed", "drain", "unconfirmed"]) test(`return after hunt: ${source}`, { timeout: 20000 }, async () => {
  const r = rig(`return-${source}`, source === "unconfirmed" ? { STUB_UNVERIFIED: "1" } : {});
  const menu = join(r.root, "data/tinkerglass/run/menu");
  mkdirSync(menu);
  if (source !== "digital") picture(r);
  const a = app(r);
  if (source !== "digital") await until("handoff", () => coord(r, "give") === 0);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await a.keys("OK", "OK");
  await until("HUNT", () => /^value=5695  ·  10$/m.test(home(r)));
  if (source === "gone") rmSync(join(r.root, "vendor/tinkerglass/current/mods/analog"), { recursive: true });
  if (source === "drain") assert.equal(coord(r, "drain"), 0);
  else await a.keys("BACK");
  if (source === "picture") {
    await until("remembered tune", () => readdirSync(menu).some(p => p.startsWith("launch-foxhunt-")), 3000);
    const path = join(menu, readdirSync(menu)[0]);
    const request = read(path).match(/^analog --remember (\d+)\n$/);
    assert.ok(request);
    unlinkSync(path);
    assert.equal(coord(r, `remember-${request[1]}`), 0);
    assert.notEqual(coord(r, `remember-${request[1]}`), 0);
  }
  assert.equal(await a.done, 0);
  if (source === "unconfirmed") {
    assert.match(radio(r), /restore-unconfirmed/);
    assert.notEqual(coord(r, "stock"), 0);
    assert.deepEqual(readdirSync(menu), []);
    return;
  }
  await until("confirmed stock", () => stub(r) === "load\nstock\n" && radio(r).includes("state=digital"));
  if (source !== "picture") await until("no owner", () => coord(r, "stock") === 0);
  assert.deepEqual(readdirSync(menu), []);
  if (source === "gone" || source === "failed") assert.match(read(join(r.root, "data/tinkerglass/run/foxhunt/foxhunt.log")), /Analog return failed/);
});

test("coordination: a worker needs the current lease and cannot start during handoff", () => {
  const r = rig("worker-check", { none: "1", guard: "late" });
  assert.equal(coord(r, "worker-check"), 0);
});

test("coordination: an idle picker excludes duplicate launches and yields on drain", { timeout: 15000 }, async () => {
  const r = rig("idle-drain");
  assert.equal(await app(r, { FH_TEST_DEAD: "1", TG_UI_KEYS: "BACK" }).done, 1);
  const a = app(r);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  assert.equal(coord(r, "idle"), 0);
  assert.equal(await app(r).done, 1);
  assert.equal(coord(r, "drain"), 0);
  assert.equal(await a.done, 0);
  assert.equal(coord(r, "drained"), 0);
  assert.equal(stub(r), "");
});

test("coordination: missing Radio Manager refuses the take before acquiring a lease", { timeout: 15000 }, async () => {
  const r = rig("no-manager", { STUB_NO_MANAGER: "1" });
  const a = app(r);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await a.keys("OK", "OK");
  await until("refused", () => radio(r).includes("no-manager"));
  assert.equal(coord(r, "idle"), 0);
  assert.equal(stub(r), "");
  assert.equal(coord(r, "drain"), 0);
  assert.equal(await a.done, 0);
  assert.equal(coord(r, "drained"), 0);
});

test("coordination: Analog selection requests its channel app and unverified stock blocks acceptance", { timeout: 20000 }, async () => {
  const r = rig("uncertain", { STUB_UNVERIFIED: "1" });
  mkdirSync(join(r.root, "vendor/tinkerglass/current/mods/analog"), { recursive: true });
  const menu = join(r.root, "data/tinkerglass/run/menu");
  mkdirSync(menu);
  const a = app(r);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await a.keys("OK", "OK");
  await until("HUNT", () => /^value=5695  ·  10$/m.test(home(r)));
  await a.keys("OK", "UP", "UP", "OK");
  assert.ok(readdirSync(menu).some((p) => p.startsWith("launch-foxhunt-") && read(join(menu, p)) === "analog\n"));
  assert.equal(coord(r, "peer"), 0);
  assert.equal(await a.done, 0);
  await until("stock attempted", () => stub(r) === "load\nstock\n" && radio(r).includes("restore-unconfirmed"));
  assert.match(radio(r), /restore-unconfirmed/);
  assert.notEqual(coord(r, "accept"), 0);
  assert.ok(existsSync(join(r.analog, "radio.owner")));
  await until("supervisor stopped", () => r.worker!.exitCode !== null);
  assert.equal(spawnSync(bin("fh_radio_stub"), ["recover", r.analog], { env: r.env }).status, 1);
  assert.equal(stub(r), "load\nstock\n", "no blind retry after a failed restore");
});

test("the radio lease: pick, hunt, width, a new pick, leave", { timeout: 60_000 }, async () => {
  const r = rig("lease");
  writeFileSync(join(r.analog, "scan-results.txt"), "# band ch freq_mhz nf_hex rms est_dbm hit\nR 2 5695 0 900.00 -48 1\nF 1 5740 0 300.00 -60 0\n");
  const dump = join(BIN, "lease-dump");
  mkdirSync(dump);
  const a = app(r, { TG_UI_DUMP: join(dump, "f-%03d.ppm") });
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await sleep(300);
  assert.ok(!existsSync(join(r.analog, "analog.cmd")));

  await a.keys("OK");                                         // R2 5695, the strongest
  await until("HUNT on 5695", () => /^value=5695  ·  10$/m.test(home(r)), 15000);
  assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\nbw_mhz=10\n/);

  await a.keys("OK", "DOWN", "RIGHT", "BACK");                // the panel's Width: 20 MHz, the radio retuned
  await until("20 MHz", () => /^bw_mhz=20$/m.test(radio(r)) && /^value=5695  ·  20$/m.test(home(r)));
  await a.keys("OK", "OK");                                   // the panel's Channel: PICK, the radio kept
  await until("PICK with the radio kept", () => /^value=Pick$/m.test(home(r)));
  assert.match(radio(r), /^state=holding$/m);
  await sleep(1500);
  assert.match(radio(r), /^state=holding$/m, "the lease is touched while PICK is open");
  await a.keys("DOWN", "DOWN", "OK");                         // Last, R2, F1 5740
  await until("HUNT on 5740", () => /^value=5740  ·  20$/m.test(home(r)), 15000);
  await sleep(11000);                                         // longer than the lease's 10 s staleness
  assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5740\nbw_mhz=20\n/, "still held");

  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
  await until("the radio back on O4", () => /^state=digital$/m.test(radio(r)));
  assert.equal(stub(r), "load\nstock\n", "one load for the hold, one stock at the end");
  assert.match(home(r), /^tone=grey\nvalue=Off\ndetail=5740  ·  20\n/, "Home keeps the channel");
  assert.doesNotMatch(home(r), /^pid=/m);
  const conf = read(join(r.root, "data/tinkerglass/config/foxhunt.conf"));
  assert.match(conf, /^freq_mhz=5740$/m);
  assert.match(conf, /^width=20$/m);
  assert.ok(readdirSync(dump).length >= 5, "screens were drawn");
  writeFileSync(join(BIN, "lease-dump.txt"), readdirSync(dump).sort().join("\n"));
});

test("the radio lease: an unsafe guard or missing snapshot refuses the take", { timeout: 30_000 }, async () => {
  const r = rig("guard");
  r.guard!.kill("SIGTERM");
  await sleep(300);
  unlinkSync(join(r.analog, "flying"));
  const a = app(r);
  await until("PICK with O4 armed", () => /^value=Pick$/m.test(home(r)) && /^tone=amber$/m.test(home(r)));
  await a.keys("OK", "OK");                                   // Type, edit, OK: 5695
  await until("O4 armed", () => /^detail=O4 armed$/m.test(home(r)));
  await sleep(400);
  assert.ok(!existsSync(join(r.analog, "analog.cmd")), "no command was sent");
  assert.equal(stub(r), "", "the receiver never loaded the radio");
  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
});

test("the radio lease: another holder", { timeout: 30_000 }, async () => {
  const r = rig("busy", { none: "1" });
  const lock = spawn(bin("fh_radio_stub"), ["lock", join(r.analog, "hold.lock")], { stdio: "ignore" });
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
});

test("the radio lease: the radio fails while it is taken", { timeout: 30_000 }, async () => {
  const r = rig("fails", { STUB_LOAD_FAIL: "1" });
  writeFileSync(join(r.analog, "analog.status"), "state=failed\nlink=0\n");     // an old failure is not this one
  const a = app(r);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await a.keys("OK", "OK");                                  // Type, edit, OK: 5695
  await until("TAKE", () => /^value=Radio$/m.test(home(r)));
  await until("the failure", () => /^tone=red\nvalue=Pick\ndetail=Radio failed\n/m.test(home(r).replace(/^(pid|start)=.*\n/gm, "")), 15000);
  assert.equal(stub(r), "load failed\nstock\n", "one failed load, then the stock radio");
  assert.match(radio(r), /^state=failed$/m);
  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
  assert.equal(home(r), "", "a failed take is not remembered");
});

test("the radio lease: guard loss ends the hunt without an unsafe reset", { timeout: 30_000 }, async () => {
  const r = rig("guardloss");
  const a = app(r);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await a.keys("OK", "OK");                                  // Type, edit, OK: 5695
  await until("HUNT", () => /^value=5695  ·  10$/m.test(home(r)), 15000);
  r.guard!.kill("SIGTERM");
  await sleep(300);
  writeFileSync(join(r.analog, "flying"), `safe=0\nstate=connected\nconnected=1\nmotors=0\nboot=${readFileSync("/proc/sys/kernel/random/boot_id", "utf8").trim()}\n`);
  await until("the guard's failure reported", () => /^tone=red\nvalue=Pick\ndetail=Radio failed\n/m.test(home(r).replace(/^(pid|start)=.*\n/gm, "")), 10000);
  await until("dirty lease", () => radio(r).includes("restore-unconfirmed"));
  assert.equal(stub(r), "load\n");
  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
  assert.ok(existsSync(join(r.analog, "radio.owner")));
  assert.equal(coord(r, "drain"), 0);
  assert.notEqual(coord(r, "drained"), 0);
});

test("the radio lease: 20 to 10 MHz reloads the radio", { timeout: 30_000 }, async () => {
  const r = rig("reload");
  const a = app(r);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await a.keys("OK", "OK");
  await until("HUNT 10", () => /^value=5695  ·  10$/m.test(home(r)), 15000);
  await a.keys("OK", "DOWN", "RIGHT", "RIGHT", "BACK");      // panel Width: 20, then 10 again
  await until("10 again", () => /^bw_mhz=10$/m.test(radio(r)) && /^value=5695  ·  10$/m.test(home(r)), 15000);
  assert.equal(stub(r), "load\nstock\nload\n", "the 20 to 10 transition restores and loads again");
  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
  await until("the radio back on O4", () => /^state=digital$/m.test(radio(r)));
  assert.equal(stub(r), "load\nstock\nload\nstock\n");
});

test("the radio lease: a hold worker that exits is a failure and restores the radio", { timeout: 30_000 }, async () => {
  const r = rig("worker", { STUB_HOLD_EXIT: "1" });
  const a = app(r);
  await until("PICK", () => /^value=Pick$/m.test(home(r)));
  await a.keys("OK", "OK");
  await until("the failure", () => /^tone=red\nvalue=Pick\ndetail=Radio failed\n/m.test(home(r).replace(/^(pid|start)=.*\n/gm, "")), 10000);
  assert.match(radio(r), /^state=failed\nlink=0\nreason=worker\n/m);
  assert.equal(stub(r), "load\nstock\n");
  await a.keys("BACK");
  assert.equal(await a.done, 0, a.out());
});

test("the receiver recovery requires the journal and restores a same-boot owner once", async () => {
  const r = rig("recover", { none: "1" });
  const boot = readFileSync("/proc/sys/kernel/random/boot_id", "utf8").trim();
  writeFileSync(join(r.analog, "radio.owner"), `${boot}\n`);
  writeFileSync(join(r.analog, "analog.status"), "state=holding\nlink=0\nholder=foxhunt\n");
  const run = () => spawnSync(bin("fh_radio_stub"), ["recover", r.analog], { env: r.env, encoding: "utf8", timeout: 10000 });
  await until("guard", () => read(join(r.analog, "flying")).includes(boot));
  assert.equal(run().status, 1);
  assert.equal(stub(r), "");
  assert.equal(coord(r, "orphan"), 0);
  assert.equal(spawnSync(bin("fh_radio_stub"), ["recover", r.analog], { env: { ...r.env, FH_TEST_DEAD: "1" } }).status, 1);
  writeFileSync(join(r.analog, "radio.owner"), "00000000-0000-0000-0000-000000000000\n");
  assert.equal(run().status, 1);
  assert.equal(stub(r), "");
  writeFileSync(join(r.analog, "radio.owner"), `${boot}\n`);
  let p = run();
  assert.equal(p.status, 0, p.stderr);
  assert.equal(stub(r), "stock\n");
  assert.ok(!existsSync(join(r.analog, "radio.owner")));
  assert.match(radio(r), /^state=digital\n/);
  p = run();
  assert.equal(p.status, 0, p.stderr);
  assert.equal(stub(r), "stock\n", "a second recovery finds no owner");
  r.guard!.kill("SIGTERM");
});

// ---- tg ui and tg mcp over the host build (device/core/settings/test/rig.ts is the console's; this is
// Fox Hunt's): a fake sendevent turns the driver's key presses into lines on the app's stdin, and a
// watcher takes launch requests as core.menu does.
type UiRig = Rig & {
  run: string; fifo: string;
  state: string; req: string; dev: Device; transport: UiTransport;
  app: ChildProcess | null; watcher: ReturnType<typeof setInterval> | null;
};

function uiRig(name: string, opts: { feed?: boolean; workerEnv?: Record<string, string> } = {}): UiRig {
  const base = rig(name, opts.workerEnv ?? {});
  const run = join(base.root, "data/tinkerglass/run");
  mkdirSync(join(run, "menu"), { recursive: true });
  mkdirSync(join(base.root, "blackbox/flight0007/sdrs"), { recursive: true });
  if (opts.feed !== false) {
    const feedLog = join(base.root, "blackbox/flight0007/sdrs/S2Whole-7-1.log");
    writeFileSync(feedLog, "");
    const feed = spawn(bin("fh_s2w_feed"), [feedLog, "600"], { env: base.env, stdio: "ignore" });
    procs.push(feed);
  }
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
    await d.select("Real View hunt");
    await d.ok();
    await d.wait("screen=hunt field:channel=5695 field:radio=holding field:view=Unavailable");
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

test("the radio levels come from Fox Hunt's hold FIFO while held", { timeout: 60_000 }, async () => {
  const r = uiRig("meter", { feed: false, workerEnv: { STUB_LEVELS: "1", STUB_SPREAD: "1" } });
  writeFileSync(join(r.root, "data/tinkerglass/config/foxhunt.conf"), "phase_hunt=0\n");
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  startApp(r);
  await sleep(800);
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    await d.open();
    await d.expect("screen=pick");
    await d.select("R2 5695");
    await d.ok();
    const hunt = await d.wait("screen=hunt field:radio=holding", 20000);
    assert.ok(hunt, "hunt with the hold");
    const st = await d.wait("field:level_db<-50", 10000);
    assert.ok(st, "levels from the hold FIFO");
    assert.match(st!.fields.level_db, /^-?\d+$/, `level_db ${st!.fields.level_db}`);
    assert.match(st!.fields.ant, /^-?\d+ -?\d+ -?\d+ -?\d+$/);
    const ant = st!.fields.ant.split(" ").map(Number);
    assert.ok(ant.every((v) => v < -70 && v > -110), `levels ${ant}`);
    assert.doesNotMatch(st!.title, /Radio log/);
    const log = read(join(r.root, "data/tinkerglass/run/foxhunt/foxhunt.log"));
    assert.match(log, /radio levels from Fox Hunt's receiver/);
    await d.close();
    assert.ok(!d.state?.open);
    await until("the radio back on O4", () => /^state=digital$/m.test(radio(r)), 10000);
    await d.end();
  } finally {
    await d.end();
    stopRig(r);
  }
  const base = join(r.root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt");
  const ses = join(base, readdirSync(base)[0]);
  const info = spawnSync(bin("fhlog"), ["info", ses], { encoding: "utf8" }).stdout;
  assert.ok(Number(/^LVL +(\d+)/m.exec(info)?.[1] ?? 0) > 0, info);
  const src = spawnSync(bin("fhlog"), ["csv", "SRC", ses], { encoding: "utf8" }).stdout;
  assert.match(src, /^[0-9]+,9,0,0,"fox hunt receiver"$/m, src);
  const lvl = spawnSync(bin("fhlog"), ["csv", "LVL", ses], { encoding: "utf8" }).stdout.trim().split("\n").slice(1);
  assert.ok(lvl.length > 0, "LVL records");
  const dbm = lvl[lvl.length - 1].split(",").slice(6).map(Number);
  assert.ok(dbm.every((v) => v < -70 && v > -110), `logged levels ${dbm}`);
  assert.equal(spawnSync(bin("fhlog"), ["check", ses], { encoding: "utf8" }).status, 0);
});

for (const fault of ["exit", "stall"]) test(`Hunt switches to CP levels on raw worker ${fault}`, { timeout: 30_000 }, async () => {
  const r = uiRig(`raw-${fault}`, { feed: false, workerEnv: { STUB_LEVELS: "1", STUB_RAW_FAULT: fault } });
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  startApp(r);
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    await d.open();
    await d.wait("screen=pick", 5000);
    await d.select("R2 5695");
    await d.ok();
    const st = await d.wait("screen=hunt field:radio=holding field:bearing_source=CP field:level_db<-50", 10000);
    assert.ok(st.fields.ant.split(" ").map(Number).every(v => v < -70 && v > -110));
    assert.equal(read(join(r.analog, "meter.log")), "raw\ncp\n");
    assert.equal(stub(r), "load\n");
    await d.close();
    await until("stock restored", () => stub(r) === "load\nstock\n");
    const base = join(r.root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt");
    const txt = execFileSync(bin("fhlog"), ["csv", "TXT", join(base, readdirSync(base)[0])], { encoding: "utf8" });
    assert.match(txt, /hunt source=CP fallback mhz=5695 frames=123 overruns=45 restarts=2/);
  } finally {
    await d.end();
    stopRig(r);
  }
});

test("Hunt receives Phase warnings over the meter FIFO without recording", { timeout: 40_000 }, async () => {
  const r = uiRig("hunt-phase", { feed: false, workerEnv: { STUB_LEVELS: "1", STUB_SPREAD: "1" } });
  writeFileSync(join(r.root, "data/tinkerglass/config/foxhunt.conf"), "phase_min_coh=60\n");
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  mkdirSync(join(r.run, "hub"), { recursive: true });
  procs.push(spawn(bin("tinkerglass_hub"), [], { env: r.env, stdio: "ignore" }));
  startApp(r);
  await sleep(800);
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    await d.open();
    await d.select("R2 5695");
    await d.ok();
    await d.wait("screen=hunt field:radio=holding", 20000);
    await d.wait("field:bearing_source=Spread field:cal=None", 8000);
    await d.close();
    const phase = join(r.root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt/phase");
    assert.ok(!existsSync(phase) || !readdirSync(phase).length);
    const base = dirname(phase);
    const ses = join(base, readdirSync(base).find(n => n !== "phase")!);
    const csv = (type: string) => execFileSync(bin("fhlog"), ["csv", type, ses], { encoding: "utf8" });
    assert.match(csv("TXT"), /hunt source=Spread best=.* next=.* split=.* spread=.* sweep=.* width=/);
    assert.match(csv("PH"), /^\d+,\d+,5695,10,-?\d+,\d+,60,\d+,\d+,\d+,\d+,[0-9a-f]{14}$/m);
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
  await d.wait("field:map.on=1 field:map.src=log field:map.step=polarisation", 3000);
  await d.select("Linear");
  await d.ok();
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
  await d.wait("field:map.step=polarisation field:map.n=1", 3000);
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

test("Phase settings: mod.json and the app agree on every key, default and range; automatic logs are off by default", () => {
  const cfg = JSON.parse(readFileSync(join(MOD, "mod.json"), "utf8")).config as Record<string, { default: number; min: number; max: number; step: number }>;
  const manifest = Object.entries(cfg).filter(([k]) => k.startsWith("phase_")).map(([k, v]) => `${k} ${v.default} ${v.min} ${v.max} ${v.step}`);
  const app = execFileSync(bin("fh_plog_test"), ["--fields"], { encoding: "utf8" }).trim().split("\n");
  assert.deepEqual(manifest, app);
  assert.equal(cfg.phase_auto.default, 0);
  assert.equal(cfg.phase_hunt.default, 1);
  const limits = JSON.parse(readFileSync(join(REPO, "contract/device.json"), "utf8")).limits as Record<string, number>;
  assert.ok(Object.keys(cfg).length <= limits.settings_fields);
});

const phaseDirs = (r: UiRig) => {
  const base = join(r.root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt/phase");
  return existsSync(base) ? readdirSync(base).sort().map((n) => join(base, n)) : [];
};
const appLog = (r: UiRig) => read(join(r.run, "foxhunt/foxhunt.log"));
const count = (text: string, re: RegExp) => (text.match(re) ?? []).length;

function autoRig(name: string, conf: string): UiRig {
  const r = uiRig(name, { feed: false, workerEnv: { STUB_LEVELS: "1" } });
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  mkdirSync(join(r.root, "sys/fs/selinux"), { recursive: true });
  writeFileSync(join(r.root, "sys/fs/selinux/enforce"), "0");
  writeFileSync(join(r.root, "data/tinkerglass/config/foxhunt.conf"), conf);
  return r;
}

test("Automatic Phase log: one bounded log on each newly held channel, the meter back, no repeat, Stop, leaving", { timeout: 240_000 }, async () => {
  const r = autoRig("pauto", "phase_auto=5\n");
  await sleep(500);
  startApp(r);
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    await d.open();
    await d.wait("screen=pick");
    assert.deepEqual(phaseDirs(r), [], "nothing is recorded in the picker");
    await d.select("R2 5695");
    await d.ok();
    await d.wait("screen=hunt field:channel=5695 field:radio=holding field:phase~soon", 20000);
    assert.deepEqual(phaseDirs(r), [], "the hunt screen stands first");
    const rec = await d.wait("screen=phase field:plog.state=rec field:plog.auto=rec", 40000);
    const first = rec!.fields["plog.dir"];
    assert.deepEqual(phaseDirs(r), [first]);
    assert.match(read(join(first, "options.txt")), /^mhz=5695\n[^]*^phase_seconds=5\n[^]*^phase_auto=5\n[^]*^trigger=auto\n/m);
    assert.equal(stub(r), "load\n", "no second hook or stock transition");
    await d.wait("screen=hunt field:radio=holding field:phase~saved", 60000);
    assert.equal(read(join(first, "STATUS")), "done ok\n");
    assert.ok(readFileSync(join(first, "cov.bin")).length > 256);
    assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\n/m, "the meter holds the channel again");
    const hunt = await d.wait("screen=hunt field:level_db<-20", 15000);
    assert.match(hunt!.fields.ant, /^-?\d+ -?\d+ -?\d+ -?\d+$/, "levels flow again");
    await sleep(4500);
    await d.expect("screen=hunt field:phase~saved");
    assert.deepEqual(phaseDirs(r), [first], "no second log on the held channel");
    assert.equal(count(appLog(r), /phase auto: new channel/g), 1);
    assert.match(appLog(r), /phase log: saved, \d+ s/);

    await d.ok();
    await d.select("Channel");
    await d.ok();
    await d.wait("screen=pick");
    await d.select("R2 5695");
    await d.ok();
    await d.wait("screen=hunt field:channel=5695 field:radio=holding", 20000);
    await sleep(4500);
    await d.expect("screen=hunt");
    assert.deepEqual(phaseDirs(r), [first], "the same channel taken again starts nothing");

    await d.ok();
    await d.set("Width", "20");
    await sleep(4500);
    await d.expect("screen=panel");
    assert.deepEqual(phaseDirs(r), [first], "nothing starts under the open panel");
    await d.back();
    await d.wait("screen=hunt field:bw=20 field:radio=holding field:phase~soon", 30000);
    const second = (await d.wait("screen=phase field:plog.state=rec field:plog.auto=rec", 40000))!.fields["plog.dir"];
    assert.match(read(join(second, "options.txt")), /^mhz=5695\nwidth=20\n[^]*^trigger=auto\n/m);
    await d.select("Stop");
    await d.ok();
    await d.wait("screen=hunt field:radio=holding field:phase~saved", 60000);
    assert.equal(read(join(second, "STATUS")), "done ok\n");
    await sleep(4500);
    await d.expect("screen=hunt");
    assert.deepEqual(phaseDirs(r), [first, second], "stopped by hand: no new log");

    await d.ok();
    await d.select("Channel");
    await d.ok();
    await d.wait("screen=pick");
    await d.select("F1 5740");
    await d.ok();
    await d.wait("screen=hunt field:channel=5740 field:radio=holding", 20000);
    await until("the stub's radio refuses 5740 for Phase", () => /phase log: failed: /.test(appLog(r)), 20000);
    await d.wait("screen=pick", 10000);
    assert.equal(phaseDirs(r).length, 3);
    await d.select("F1 5740");
    await d.ok();
    await d.wait("screen=hunt field:channel=5740 field:radio=holding field:phase~failed", 20000);
    await sleep(4500);
    await d.expect("screen=hunt field:radio=holding field:phase~failed");
    assert.equal(phaseDirs(r).length, 3, "a failed log is not tried again on its channel");
    assert.equal(count(appLog(r), /phase auto: new channel/g), 3);

    await d.ok();
    await d.select("Channel");
    await d.ok();
    await d.wait("screen=pick");
    await d.select("R2 5695");
    await d.ok();
    await d.wait("screen=hunt field:channel=5695 field:radio=holding", 20000);
    const last = (await d.wait("screen=phase field:plog.state=rec field:plog.auto=rec", 40000))!.fields["plog.dir"];
    writeFileSync(r.fifo, "EXIT\n", { flag: "a" });
    await until("the app left", () => r.app!.exitCode !== null, 15000);
    await until("stock", () => /^state=digital$/m.test(radio(r)), 15000);
    assert.match(appLog(r), /phase log: interrupted: Fox Hunt is closing/);
    assert.equal(read(join(r.run, "foxhunt/phase.run")), "");
    assert.match(read(join(last, "STATUS")), /^interrupted (lease|app|handoff)\n$/, "the receiver closed the cut log and says it is cut");
    assert.match(read(join(r.run, "foxhunt/phase.live")), /^state=ended$/m);
    assert.equal(phaseDirs(r).length, 4);
    const sessions = join(r.root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt");
    const session = readdirSync(sessions).filter((n) => n !== "phase").map((n) => join(sessions, n))[0];
    const txt = spawnSync(bin("fhlog"), ["csv", "TXT", session], { encoding: "utf8" }).stdout;
    assert.equal(count(txt, /phase auto: new channel/g), 4, "the session keeps the automatic logs' lines");
    assert.match(txt, /phase log: saved/);
    assert.match(txt, /phase log: interrupted: Fox Hunt is closing/);
    assert.equal(spawnSync(bin("fhlog"), ["check", session], { encoding: "utf8" }).status, 0);
    assert.match(read(join(session, "meta.txt")), /^running=0$/m);
  } finally {
    await d.end();
    stopRig(r);
  }
});

test("Automatic Phase log: off by default, skipped on a full card and under enforcing SELinux, never retried", { timeout: 120_000 }, async () => {
  const off = autoRig("pauto-off", "");
  const full = autoRig("pauto-full", "phase_auto=5\n");
  writeFileSync(join(full.root, "sys/fs/selinux/enforce"), "1");
  await sleep(500);
  for (const [r, word] of [[off, "Off"], [full, "skipped"]] as const) {
    startApp(r);
    const d = new UiDriver(r.transport, { log: () => {} });
    try {
      await d.open();
      await d.wait("screen=pick");
      await d.select("R2 5695");
      await d.ok();
      await d.wait("screen=hunt field:channel=5695 field:radio=holding", 20000);
      await sleep(4500);
      await d.expect(`screen=hunt field:radio=holding field:phase~${word}`);
      if (r === full) {
        writeFileSync(join(r.root, "sys/fs/selinux/enforce"), "0");
        await sleep(4500);
        await d.expect("screen=hunt field:phase~skipped");
        assert.equal(count(appLog(r), /phase auto: not started, no retry on this channel: Needs laptop/g), 1);
      } else assert.equal(count(appLog(r), /phase auto/g), 0);
      assert.deepEqual(phaseDirs(r), []);
      assert.equal(stub(r), "load\n");
      await d.close();
      await until("stock", () => /^state=digital$/m.test(radio(r)), 15000);
    } finally {
      await d.end();
      stopRig(r);
    }
  }
});

async function phaseTracker(d: UiDriver, r: UiRig) {
  mkdirSync(join(r.run, "hub"), { recursive: true });
  procs.push(spawn(bin("tinkerglass_hub"), [], { env: r.env, stdio: "ignore" }));
  await d.wait("field:plog.imu_hz>=1", 6000);
}

test("Phase log through the supervisor: four-chain IQ, live metrics, mark, stop and resume", { timeout: 120_000 }, async () => {
  const r = uiRig("plog", { feed: false, workerEnv: { STUB_LEVELS: "1" } });
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  mkdirSync(join(r.root, "sys/fs/selinux"), { recursive: true });
  const enforce = join(r.root, "sys/fs/selinux/enforce");
  writeFileSync(enforce, "0");
  await sleep(500);
  startApp(r);
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    await d.open();
    await d.wait("screen=pick");
    await d.select("R2 5695");
    await d.ok();
    await d.wait("screen=hunt field:channel=5695 field:radio=holding", 20000);
    await d.ok();
    await d.select("Phase log");
    await d.ok();
    await d.wait("screen=phase field:plog.state=ready field:plog.unit=dBm field:plog.find=off", 5000);
    await d.select("Options");
    await d.ok();
    assert.equal((await d.read())!.items[1].value, "120");
    await d.press(["DOWN", "LEFT", "OK"]);
    await d.wait("field:plog.state=ready");
    assert.match(read(join(r.root, "data/tinkerglass/config/foxhunt.conf")), /^phase_seconds=115$/m);
    await mapScript(d, r);
    await axesScript(d, r);
    writeFileSync(enforce, "1");
    await d.wait("field:plog.state=blocked field:plog.why=selinux", 3000);
    writeFileSync(enforce, "0");
    await d.wait("field:plog.state=ready", 3000);
    await d.select("Start");
    await phaseTracker(d, r);
    await d.ok();
    await d.wait("field:plog.state=starting", 3000);
    const rec = await d.wait("field:plog.state=rec field:plog.unit=dB", 30000);
    assert.equal(rec!.fields["plog.phase"], "90 -53 37");
    assert.equal(rec!.fields["plog.coh"], "100 100 100");
    assert.equal(rec!.fields["plog.deg"], "90.0000 -53.1301 36.8699");
    const live = read(join(r.run, "foxhunt/phase.live"));
    assert.match(live, /^valid=63$/m);
    assert.match(live, /^pair23=90.0000,1.0000,90.0000$/m);
    assert.ok(live.length < 1280);
    assert.equal(stub(r), "load\n", "no second hook or stock transition");
    await d.select("Mark");
    await d.ok();
    await d.wait("field:plog.marks=1", 3000);
    await d.select("Stop");
    await d.ok();
    const saved = await d.wait("field:plog.state=saved", 60000);
    const dir = saved!.fields["plog.dir"];
    assert.match(radio(r), /^state=holding\nlink=0\nholder=foxhunt\nfreq_mhz=5695\n/m, "the radio held for Fox Hunt again");
    assert.match(read(join(dir, "marks.txt")), /^mark 1 \d+ clear\n$/);
    assert.match(read(join(dir, "options.txt")), /^phase_seconds=115$/m);
    assert.match(read(join(dir, "options.txt")), /^reference_yaw=-?\d+\.\d{3}$/m);
    const data = readFileSync(join(dir, "cov.bin"));
    assert.ok(data.length > 256 && data.length <= 128 * 1024 * 1024);
    let pos = 256;
    while (pos < data.length) {
      const bytes = data.readUInt16LE(pos + 2);
      assert.ok(bytes >= 4);
      pos += bytes;
    }
    assert.equal(pos, data.length);
    assert.match(read(join(r.root, "data/tinkerglass/run/foxhunt/phase.live")), /^state=ended$/m);
    assert.equal(read(join(dir, "STATUS")), "done ok\n");
    assert.equal(stub(r), "load\n");
    await d.select("Done");
    await d.ok();
    await d.wait("screen=hunt field:radio=holding", 5000);
    await d.close();
    await until("stock", () => /^state=digital$/m.test(radio(r)), 15000);
    assert.equal(stub(r), "load\nstock\n");
  } finally {
    await d.end();
    stopRig(r);
  }
});

for (const loss of ["guard", "stuck", "supervisor", "handoff"]) test(`Phase stops on ${loss === "stuck" ? "guard loss with a worker that ignores SIGTERM" : `${loss} loss`}`, { timeout: 30000 }, async () => {
  const r = uiRig(`phase-${loss}`, { feed: false, workerEnv: { STUB_LEVELS: "1", ...(loss === "stuck" ? { STUB_PHASE_HANG: "1" } : {}) } });
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  mkdirSync(join(r.root, "sys/fs/selinux"), { recursive: true });
  writeFileSync(join(r.root, "sys/fs/selinux/enforce"), "0");
  await sleep(400);
  startApp(r);
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    await d.open();
    await d.wait("screen=pick");
    await d.select("R2 5695");
    await d.ok();
    await d.wait("screen=hunt field:radio=holding", 10000);
    await d.ok();
    await d.select("Phase log");
    await d.ok();
    await d.wait("field:plog.state=ready");
    await phaseTracker(d, r);
    await d.ok();
    const rec = await d.wait("field:plog.state=rec", 5000);
    assert.match(radio(r), /^state=phase$/m);
    const owner = join(r.analog, "radio.owner");
    const recover = () => spawnSync(bin("fh_radio_stub"), ["recover", r.analog], { env: r.env, encoding: "utf8", timeout: 5000 });
    assert.equal(recover().status, 0);
    assert.ok(existsSync(owner));
    assert.equal(stub(r), "load\n");
    if (loss === "handoff") {
      assert.equal(coord(r, "peer"), 0);
      await until("peer accepted", () => coord(r, "accept") === 0);
      const base = join(r.root, "mnt/media_rw/sdcard0/tinkerglass/foxhunt");
      assert.ok(readdirSync(base).some((name) => /^running=0$/m.test(read(join(base, name, "meta.txt")))));
      assert.equal(stub(r), "load\nstock\n");
      assert.match(read(join(rec!.fields["plog.dir"], "STATUS")), /^interrupted (handoff|lease|app)\n$/, "a cut log is not a finished one");
      assert.match(read(join(r.run, "foxhunt/phase.live")), /^state=ended$/m);
      assert.match(home(r), /^value=Off$/m);
      return;
    } else if (loss === "guard" || loss === "stuck") {
      r.guard!.kill("SIGTERM");
      await until("restore refused after lost guard", () => radio(r).includes("restore-unconfirmed"));
      assert.ok(existsSync(owner));
      if (loss === "guard") assert.match(read(join(rec!.fields["plog.dir"], "STATUS")), /^interrupted (guard|lease)\n$/);
      else assert.equal(read(join(rec!.fields["plog.dir"], "STATUS")), "failed worker\n", "a killed worker is a failure, and the radio still goes back");
      await until("the app's log has the ending", () => (loss === "guard" ? /phase log: interrupted: / : /phase log: STATUS failed worker/).test(appLog(r)));
      assert.doesNotMatch(appLog(r), /phase log: saved/);
    } else {
      r.worker!.kill("SIGKILL");
      await until("supervisor exit", () => r.worker!.signalCode !== null);
      await until("orphan released lock", () => recover().status === 0 && !existsSync(owner));
    }
    assert.equal(stub(r), loss === "supervisor" ? "load\nstock\n" : "load\n");
    await d.wait("screen=pick", 5000);
    if (loss === "supervisor") await until("the app closes the log a dead supervisor left", () => read(join(rec!.fields["plog.dir"], "STATUS")) === "failed supervisor\n", 10000);
  } finally {
    await d.end();
    stopRig(r);
  }
});

test("Phase: a worker that ignores Stop is a failure after the grace time, and the radio goes back", { timeout: 90000 }, async () => {
  const r = uiRig("phase-overrun", { feed: false, workerEnv: { STUB_LEVELS: "1", STUB_PHASE_HANG: "1" } });
  writeFileSync(join(r.analog, "scan-results.txt"), channels);
  mkdirSync(join(r.root, "sys/fs/selinux"), { recursive: true });
  writeFileSync(join(r.root, "sys/fs/selinux/enforce"), "0");
  await sleep(400);
  startApp(r);
  const d = new UiDriver(r.transport, { log: () => {} });
  try {
    await d.open();
    await d.wait("screen=pick");
    await d.select("R2 5695");
    await d.ok();
    await d.wait("screen=hunt field:radio=holding", 10000);
    await d.ok();
    await d.select("Phase log");
    await d.ok();
    await d.wait("field:plog.state=ready");
    await phaseTracker(d, r);
    await d.ok();
    const rec = await d.wait("field:plog.state=rec", 5000);
    const status = join(rec!.fields["plog.dir"], "STATUS");
    await d.select("Stop");
    await d.ok();
    await until("the supervisor gives up on the worker", () => /^failed /.test(read(status)), 40000);
    assert.equal(read(status), "failed timeout\n");
    await until("stock", () => !existsSync(join(r.analog, "radio.owner")), 10000);
    assert.equal(stub(r), "load\nstock\n");
    assert.match(radio(r), /^state=failed$/m);
    assert.doesNotMatch(appLog(r), /phase log: saved/);
  } finally {
    await d.end();
    stopRig(r);
  }
});
