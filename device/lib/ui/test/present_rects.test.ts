// tg_ui_present_rects (device/lib/ui/tg_ui.h): only the declared boxes are converted and pushed.
// Host builds can't show a frame, so TG_UI_CHECK_RECTS=1 stands in: a shadow canvas that only the boxes
// update must equal the canvas at every present, and the three frame slots, filled the way the device
// fills them, must equal a full conversion.
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../../host/leftovers.ts";
import { arm64C, arm64Cmd, ccArm64, ccSanitized, linuxC } from "../../../../host/testing.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../../..");
const TMP = tmpDir("present-rects-");
const BIN = join(TMP, "driver");

before(() => {
  ccSanitized(BIN, join(REPO, "device/lib/ui/test/present_rects_driver.c"), [
    "-DTG_HOST", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-format-truncation", "-std=gnu11",
    "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"), "-I", join(REPO, "device/lib/ui"),
    join(REPO, "device/lib/ui/ui.c"), join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c"),
    "-lm", "-lpthread",
  ]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

function run(lines: string[], opts: { popup?: boolean; check?: boolean; dump?: string } = {}) {
  const root = mkdtempSync(join(TMP, "root-"));
  mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
  const env: Record<string, string> = { ...process.env as Record<string, string>, TG_ROOT: root,
    TG_UI_FONTS: join(REPO, "device/lib/ui/font") };
  if (opts.popup) {
    mkdirSync(join(root, "data/tinkerglass/run/display"), { recursive: true });
    env.TEST_POPUP = "1";
  }
  if (opts.check) env.TG_UI_CHECK_RECTS = "1";
  if (opts.dump) env.TG_UI_DUMP = join(opts.dump, "f-%03d.ppm");
  const p = spawnSync(BIN, [], { env, input: lines.join("\n") + "\n", encoding: "utf8", timeout: 120000 });
  return { ...p, answers: (p.stdout ?? "").split("\n").filter(Boolean) };
}

const dumpDir = () => mkdtempSync(join(TMP, "dump-"));
const frames = (d: string) => readdirSync(d).filter((n) => n.endsWith(".ppm")).sort();

test("popup publishes distant boxes as one frame without scanning between them", () => {
  const p = run([], { popup: true });
  assert.equal(p.status, 0, p.stderr);
  assert.deepEqual(p.answers, ["px 8"]);
});

test("boxes drawn and presented pass the check", () => {
  const p = run([
    "null",
    "fill 100 100 300 200 ff3060c0", "rects 100 100 300 200",
    "fill 120 120 50 40 ffc06030", "fill 800 500 64 64 ff20ff20", "rects 120 120 50 40 800 500 64 64",
    "fill 0 0 1920 1080 ff101010", "null",
    "fill 10 10 20 20 ffffffff", "rects 10 10 20 20",
  ], { check: true });
  assert.equal(p.status, 0, p.stderr);
  assert.deepEqual(p.answers.filter((a) => a.startsWith("rc")), ["rc 0", "rc 0", "rc 0", "rc 0", "rc 0"]);
});

test("a pixel changed outside the declared boxes aborts, naming the first differing pixel", () => {
  const p = run(["null", "fill 100 100 10 10 ff0000ff", "fill 500 300 2 1 ffff00ff", "rects 100 100 10 10"], { check: true });
  assert.equal(p.signal, "SIGABRT", p.stderr);
  assert.match(p.stderr, /undeclared change.*\(500,300\)/);
});

test("without the check an undeclared change is not noticed", () => {
  const p = run(["null", "fill 500 300 2 1 ffff00ff", "rects 100 100 10 10"]);
  assert.equal(p.status, 0, p.stderr);
});

test("an undeclared change next to an odd box still aborts: only the declared pixels count", () => {
  const p = run(["null", "fill 0 0 2 2 ff123456", "rects 1 1 1 1"], { check: true });
  assert.equal(p.signal, "SIGABRT", p.stderr);
  assert.match(p.stderr, /\(0,0\)/);
});

test("odd coordinates and sizes grow to even pixels and convert their chroma", () => {
  const p = run([
    "null",
    "fill 1 1 1 1 ffe04020", "rects 1 1 1 1",
    "fill 301 201 7 5 ff2080f0", "rects 301 201 7 5",
    "fill 1919 1079 1 1 ff00ff00", "rects 1919 1079 1 1",
    "fill 1917 1077 3 3 ffff00ff", "rects 1917 1077 3 3",
  ], { check: true });
  assert.equal(p.status, 0, p.stderr);
});

test("boxes are clipped to the canvas; empty and outside boxes do nothing", () => {
  const d = dumpDir();
  const p = run([
    "null",
    "fill 1850 1000 400 400 ff8040c0", "rects 1850 1000 400 400",
    "fill 0 0 30 30 ff40c080", "rects -20 -20 50 50",
    "rects 5000 5000 10 10", "rects 3 3 0 5", "rects 3 3 5 -2",
    "fill 0 0 1920 1080 ff202020", "rects -1000 -1000 30000 30000",
    "fill 0 0 1920 1080 ff808080", "rects 0 0 32767 32767",
  ], { check: true, dump: d });
  assert.equal(p.status, 0, p.stderr);
  assert.deepEqual(p.answers.filter((a) => a.startsWith("rc")), Array(8).fill("rc 0"));
});

test("n == 0 returns 0 and pushes nothing; so does a box list that clips to nothing", () => {
  const d = dumpDir(), base = dumpDir();
  assert.equal(run(["null"], { check: true, dump: base }).status, 0);
  const p = run(["null", "rects0", "rects0", "rects 5000 5000 10 10", "rects 4 4 0 0"], { check: true, dump: d });
  assert.equal(p.status, 0, p.stderr);
  assert.deepEqual(p.answers, ["rc 0", "rc 0", "rc 0", "rc 0", "rc 0"]);
  assert.equal(frames(d).length, frames(base).length, "the four empty presents add no frame");
});

test("n == 0 still checks the canvas against the declared boxes", () => {
  const p = run(["null", "fill 40 40 4 4 ff777777", "rects0"], { check: true });
  assert.equal(p.signal, "SIGABRT", p.stderr);
});

test("boxes == NULL gives the output of tg_ui_present, byte for byte", () => {
  const a = dumpDir(), b = dumpDir();
  const script = (last: string) => ["fill 0 0 1920 1080 ff204060", "fill 300 300 400 120 ffe0e0e0", last];
  assert.equal(run(script("plain"), { dump: a }).status, 0);
  assert.equal(run(script("null"), { dump: b }).status, 0);
  const fa = frames(a), fb = frames(b);
  assert.equal(fa.length, fb.length);
  assert.ok(fa.length >= 2);
  for (const f of fa) assert.ok(readFileSync(join(a, f)).equals(readFileSync(join(b, f))), f);
});

test("a box list gives the frame a full present would", () => {
  const a = dumpDir(), b = dumpDir();
  const paint = ["null", "fill 640 360 200 100 ff90a0b0", "fill 1000 700 33 17 ff102030"];
  assert.equal(run([...paint, "rects 640 360 200 100 1000 700 33 17"], { dump: a }).status, 0);
  assert.equal(run([...paint, "plain"], { dump: b }).status, 0);
  const fa = frames(a), fb = frames(b);
  assert.ok(readFileSync(join(a, fa[fa.length - 1])).equals(readFileSync(join(b, fb[fb.length - 1]))));
});

for (const [seed, count, most] of [[1, 150, 6], [2, 150, 20], [3, 80, 60], [4, 60, 200]] as const) {
  test(`random boxes, ${count} frames of up to ${most} (seed ${seed}): shadow canvas and frame slots stay exact`, () => {
    const p = run(["null", `stress ${seed} ${count} ${most}`, "null", `stress ${seed + 10} 20 ${most}`], { check: true });
    assert.equal(p.status, 0, p.stderr);
    assert.deepEqual(p.answers.filter((a) => a.startsWith("rc")), ["rc 0", "rc 0", "rc 0", "rc 0"]);
  });
}

// On the goggles the conversion is NEON (aarch64); built for that CPU and run under qemu, the frame slots must still
// equal the scalar reference conversion byte for byte, with every pixel random.
const ARM = join(TMP, "driver-arm64");
arm64C.test("the NEON conversion equals the scalar one, random pixels and boxes", () => {
  ccArm64(ARM, [join(REPO, "device/lib/ui/test/present_rects_driver.c"), join(REPO, "device/lib/ui/ui.c"),
    join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c")], [
    "-DTG_HOST", "-O2", "-std=gnu11", "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"),
    "-I", join(REPO, "device/lib/ui"), "-lm"]);
  const root = mkdtempSync(join(TMP, "root-"));
  mkdirSync(join(root, "data/tinkerglass/log"), { recursive: true });
  const p = spawnSync(arm64Cmd, [ARM], {
    env: { ...process.env as Record<string, string>, TG_ROOT: root, TG_UI_FONTS: join(REPO, "device/lib/ui/font"), TG_UI_CHECK_RECTS: "1" },
    input: ["null", "stress 7 60 12 noise", "stress 8 30 60 noise", "null", "stress 9 40 6"].join("\n") + "\n", encoding: "utf8", timeout: 300000,
  });
  assert.equal(p.status, 0, p.stderr);
  assert.deepEqual(p.stdout.split("\n").filter((a) => a.startsWith("rc")), ["rc 0", "rc 0", "rc 0", "rc 0", "rc 0"]);
});
