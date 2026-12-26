// The console's look under themes: every theme that existed before the layout and control looks
// (tg_style_ext) renders pixel for pixel as it did, an old toolkit still reads what a new theme
// publishes, and the new toolkit reads what an old theme published. Frames are hashed by the program that
// drew them (frames_driver.c, frame_hash.h); the hashes in fixtures/theme-frames.json and
// fixtures/old-toolkit-frames.json were recorded from the toolkit before tg_style_ext, from the palettes in
// fixtures/theme-palettes.json (a theme's values only), so the tests need no git history.
// UPDATE_GOLDEN=<commit before tg_style_ext> builds that toolkit and records them again.
import assert from "node:assert/strict";
import { type ChildProcess, execFile, execFileSync, spawn, spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { once } from "node:events";
import { closeSync, mkdirSync, mkdtempSync, openSync, readFileSync, readSync, readdirSync, rmSync, symlinkSync, unlinkSync, writeFileSync, writeSync } from "node:fs";
import { createInterface } from "node:readline";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";
import { linuxC } from "../../../../host/testing.ts";
import { settingsText } from "../../../../host/core/src/plan.ts";
import { validateManifest } from "../../../../host/core/src/mod/manifest.ts";
import type { BundleMod } from "../../../../host/core/src/bundle.ts";
import { tmpDir } from "../../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const REPO = resolve(HERE, "../../../..");
const TMP = tmpDir("style-");
const RECORD = !!process.env.UPDATE_GOLDEN;
const NEW_BIN = join(TMP, "console-new");
const OLD_BIN = join(TMP, "console-old");
const LIVE_BIN = join(TMP, "console-live");   // the console one step per line, to change files between refreshes
const FIXTURES = join(HERE, "fixtures");
const palettes: Record<string, { colors: number[]; style: number[] | null }> =
  JSON.parse(readFileSync(join(FIXTURES, "theme-palettes.json"), "utf8"));
const goldenPath = join(FIXTURES, "theme-frames.json");
const oldFramesPath = join(FIXTURES, "old-toolkit-frames.json");

const CFLAGS = ["-DTG_HOST", "-O1", "-w", "-std=gnu11",
  ...(process.env.TG_ASAN === "1" ? ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] : [])];
const cc = (args: string[]) => promisify(execFile)("cc", [...CFLAGS, ...args]).then(({ stderr }) => { process.stderr.write(stderr); });
/** frames_driver.c around the console and toolkit of `root` */
function build(root: string, bin: string) {
  return cc(["-I", join(root, "device/sdk"), "-I", join(root, "device/runtime/common"), "-I", join(root, "device/lib/ui"),
    `-DSETTINGS_C="${join(root, "device/core/settings/settings.c")}"`, "-o", bin, join(HERE, "frames_driver.c"),
    join(root, "device/lib/ui/ui.c"), join(root, "device/lib/ui/draw.c"), join(root, "device/runtime/common/tgc.c"), "-lm", "-lpthread"]);
}

type Answer = "hash" | "ppm" | "pam";
// consoles of one group that run at once
const JOBS = 2;
/** One frames_driver.c for the whole file, asked and answered in turn through two FIFOs, so render() stays a plain call. */
class Frames {
  private readonly proc: ChildProcess;
  private readonly req: number;
  private readonly ans: number;
  private readonly log: string;
  constructor(bin: string) {
    const dir = mkdtempSync(join(TMP, "fifo-"));
    const req = join(dir, "req"), ans = join(dir, "ans");
    this.log = join(dir, "stderr");
    execFileSync("mkfifo", [req, ans]);
    // a file, not a pipe: nothing reads a pipe while a call here waits
    const err = openSync(this.log, "w");
    this.proc = spawn(bin, [req, ans, String(JOBS)], { stdio: ["ignore", err, err] });
    closeSync(err);
    this.req = openSync(req, "w");
    this.ans = openSync(ans, "r");
  }
  private read(n: number): Buffer {
    const b = Buffer.alloc(n);
    for (let got = 0; got < n;) {
      const k = readSync(this.ans, b, got, n - got, null);
      if (!k) throw new Error(`the frames driver ended: ${readFileSync(this.log, "utf8").slice(-2000)}`);
      got += k;
    }
    return b;
  }
  private line(): string {
    let s = "";
    for (let c = this.read(1).toString(); c !== "\n"; c = this.read(1).toString()) s += c;
    return s;
  }
  /** each console run in its root with its keys: the hash of its last frame, or the frame (PPM, or PAM with alpha) */
  ask(runs: { root: string; keys: string; fonts: string; what: Answer }[]): (string | Buffer)[] {
    writeSync(this.req, `${runs.length}\n${runs.map((r) => `${r.root}\t${r.keys}\t${r.fonts}\t${r.what}\n`).join("")}`);
    return runs.map((r) => {
      const head = this.line();
      assert.doesNotMatch(head, /^error/, `${head}: ${readFileSync(this.log, "utf8").slice(-2000)}`);
      if (r.what === "hash") return head;
      return this.read(Number(head));
    });
  }
  async close() {
    const exited = once(this.proc, "exit");
    closeSync(this.req);
    closeSync(this.ans);
    if (this.proc.exitCode === null && this.proc.signalCode === null) await exited;
  }
}
const drivers = new Map<string, Frames>();
const driver = (bin: string) => {
  if (!drivers.has(bin)) drivers.set(bin, new Frames(bin));
  return drivers.get(bin)!;
};

/** The toolkit before tg_style_ext, for recording: UPDATE_GOLDEN names a commit of it. */
function buildOld() {
  const base = process.env.UPDATE_GOLDEN!;
  const old = join(TMP, "base");
  mkdirSync(old);
  const archive = spawnSync("git", ["-C", REPO, "archive", base, "device/sdk", "device/lib/ui", "device/runtime/common", "device/core/settings"], { maxBuffer: 1 << 28 });
  if (archive.status !== 0) throw new Error(`git archive ${base}: ${archive.stderr}`);
  execFileSync("tar", ["-x", "-C", old], { input: archive.stdout });
  return build(old, OLD_BIN);
}

before(async () => {
  // the compiles at once: each takes a second or two
  await Promise.all([
    build(REPO, NEW_BIN),
    cc(["-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"), "-I", join(REPO, "device/lib/ui"),
      "-o", LIVE_BIN, join(REPO, "device/core/settings/test/render_driver.c"), join(REPO, "device/lib/ui/ui.c"), join(REPO, "device/lib/ui/draw.c"),
      join(REPO, "device/runtime/common/tgc.c"), "-lm", "-lpthread"]),
    RECORD && buildOld(),
  ]);
});
after(async () => {
  for (const f of drivers.values()) await f.close();
  rmSync(TMP, { recursive: true, force: true });
});

const mod = (m: unknown) => ({ manifest: validateManifest(m), files: [] }) as BundleMod;
const background = mod({
  schema: 2, id: "background", name: "Background", version: "3", summary: "s", build: { preload: { src: ["b.c"] } },
  config: {
    picture: { type: "enum", label: "Background", default: "tinkerglass", options: ["tinkerglass", "Aurora", "Stars", "Contours", "My picture", "DJI picture"] },
    screensaver: { type: "enum", label: "Screensaver", default: "DJI pictures", options: ["DJI pictures", "Background", "My picture"], live: true },
  },
});
const sounds = mod({
  schema: 2, id: "sounds", name: "Sounds", version: "1", summary: "s", build: { preload: { src: ["s.c"] } },
  config: {
    sound: { type: "enum", label: "Melody / Mute", default: "Tick", options: ["Original", "Soft click", "Chime", "Bubble", "Wood", "Tick", "Off"], live: true },
    volume: { type: "int", label: "Buzzer volume", default: 50, min: 10, max: 200, step: 10, unit: "%", live: true },
    all: { type: "bool", label: "Apply to all sounds", default: true, live: true },
    ch: { type: "enum", label: "Channel", default: "A", options: ["A", "B"], live: true },
  },
});
function root(relabel?: [string, string]): string {
  const r = mkdtempSync(join(TMP, "root-"));
  const ver = join(r, "vendor/tinkerglass/v1");
  mkdirSync(ver, { recursive: true });
  symlinkSync("v1", join(r, "vendor/tinkerglass/current"));
  const text = settingsText([background, sounds]);
  writeFileSync(join(ver, "settings"), relabel ? text.replaceAll(relabel[0], relabel[1]) : text);
  for (const d of ["config", "run/display", "run/ui", "log"]) mkdirSync(join(r, "data/tinkerglass", d), { recursive: true });
  mkdirSync(join(r, "proc"));
  writeFileSync(join(r, "proc/uptime"), "93784.35 1.0\n");      // Home shows the uptime
  return r;
}

const SOUNDS = "DOWN,OK,DOWN,OK";
// Home is not among them: it shows the host's uptime
export const SCREENS: Record<string, string> = {
  mods: "DOWN,OK",
  mods_second: "DOWN,OK,DOWN",
  background: "DOWN,OK,OK",
  sounds: SOUNDS,
  sounds_slider: `${SOUNDS},DOWN`,
  sounds_switch: `${SOUNDS},DOWN,DOWN`,
  dropdown: `${SOUNDS},OK`,
  logs: "DOWN,DOWN,OK",
  dialog: "DOWN,DOWN,DOWN,OK,DOWN,OK",
};

export function palette(colors: number[], style?: number[] | null): Buffer {
  const words = [...colors, ...(style ?? [])];
  const buf = Buffer.alloc(8 + words.length * 4);
  buf.writeUInt32LE(0x5447504c, 0);
  buf.writeUInt32LE(style ? 2 : 1, 4);
  words.forEach((c, i) => buf.writeUInt32LE(c >>> 0, 8 + i * 4));
  return buf;
}
/** a tg_style_ext_file with these at most 14 words after magic and version */
export function styleExt(words: number[]): Buffer {
  assert.ok(words.length <= 14);
  const buf = Buffer.alloc(8 + 56);
  buf.writeUInt32LE(0x58534754, 0);
  buf.writeUInt32LE(1, 4);
  words.forEach((c, i) => buf.writeUInt32LE(c >>> 0, 8 + i * 4));
  return buf;
}

/** FNV-1a, 64 bit, of the palette file's bytes: tg_style_pair_hash */
function pairHash(b: Buffer): bigint {
  let h = 14695981039346656037n;
  for (const x of b) h = ((h ^ BigInt(x)) * 1099511628211n) & 0xffffffffffffffffn;
  return h || 1n;
}
/** a style_ext file for this palette file: the words after flags, then the palette's hash in the last two */
export function pairedExt(pal: Buffer, words: number[]): Buffer {
  const w = [...words, ...new Array(14 - words.length).fill(0)];
  const h = pairHash(pal);
  w[12] = Number(h & 0xffffffffn);
  w[13] = Number(h >> 32n);
  return styleExt(w);
}

/** ext: the words of a style_ext file made for this palette file, or the bytes of one as they are */
export interface Render { bin?: string; palette?: Buffer; ext?: Buffer | number[]; keys: string; alpha?: boolean; fonts?: string; conf?: string; relabel?: [string, string] }
/** a root with what the run asks for in it */
function rootOf(o: Render): string {
  const r = root(o.relabel);
  if (o.palette) writeFileSync(join(r, "data/tinkerglass/run/ui/palette"), o.palette);
  if (o.ext) writeFileSync(join(r, "data/tinkerglass/run/ui/style_ext"), Array.isArray(o.ext) ? pairedExt(o.palette!, o.ext) : o.ext);
  if (o.conf) writeFileSync(join(r, "data/tinkerglass/config/sounds.conf"), o.conf);
  return r;
}
/** runs that share a driver (o.bin), with a root each */
function draw(os: Render[], what: Answer): (string | Buffer)[] {
  const roots = os.map(rootOf);
  try {
    return driver(os[0].bin ?? NEW_BIN).ask(os.map((o, i) => ({ root: roots[i], keys: o.keys, fonts: o.fonts ?? join(REPO, "device/lib/ui/font"), what })));
  } finally {
    for (const r of roots) rmSync(r, { recursive: true, force: true });
  }
}
/** the last frame the console draws for these keys: a PPM, or a PAM with the alpha when asked */
export function render(o: Render): Buffer {
  return draw([o], o.alpha ? "pam" : "ppm")[0] as Buffer;
}
/** the hashes of those frames (frame_hash.h), made where they were drawn */
const frameHashes = (os: Render[]) => draw(os, "hash") as string[];
const frameHash = (o: Render) => frameHashes([o])[0];

/** A frame that differs from its fixture is kept for a person to look at; the others are never written. */
const KEPT = join(REPO, "out/style-test-frames");
function keepFrame(o: Render, name: string): string {
  mkdirSync(KEPT, { recursive: true });
  const path = join(KEPT, `${name.replace(/[^A-Za-z0-9._-]/g, "_")}.ppm`);
  writeFileSync(path, render(o));
  return path;
}

const sha = (b: Buffer) => createHash("sha256").update(b).digest("hex");

test("themes without layout and control looks render as they did before tg_style_ext", () => {
  const variants: [string, Buffer | undefined][] = [["stock", undefined],
    ...Object.entries(palettes).map(([k, v]) => [k, palette(v.colors, v.style)] as [string, Buffer])];
  const asked: Record<string, Render> = {};
  for (const [name, buf] of variants)
    for (const [screen, keys] of Object.entries(SCREENS)) asked[`${name}/${screen}`] = { bin: RECORD ? OLD_BIN : NEW_BIN, palette: buf, keys };
  const hashes = frameHashes(Object.values(asked));
  const got = Object.fromEntries(Object.keys(asked).map((k, i) => [k, hashes[i]]));
  if (RECORD) {
    writeFileSync(goldenPath, JSON.stringify(got).replace(/,"/g, ',\n"') + "\n");
    return;
  }
  const want = JSON.parse(readFileSync(goldenPath, "utf8")) as Record<string, string>;
  assert.deepEqual(Object.keys(got), Object.keys(want));
  const changed = Object.keys(want).filter((k) => got[k] !== want[k]);
  rmSync(KEPT, { recursive: true, force: true });   // an earlier run's
  // the first few are enough to look at; one change in the toolkit can change all 261
  assert.deepEqual(changed.map((k, i) => (i < 3 ? `${k}: ${keepFrame(asked[k], k)}` : k)), [], "frames that changed (the first kept as PPM files)");
});

test("zero, truncated, garbage, oversized and wrong-version style_ext files change nothing", () => {
  const pal = palette(palettes["ember.dark"].colors);
  const wrongVersion = pairedExt(pal, [1, 4]);
  wrongVersion.writeUInt32LE(2, 4);
  const bad = [Buffer.from("not a style"), Buffer.alloc(60, 0xa5), pairedExt(pal, [1, 4]).subarray(0, 30),
    Buffer.concat([pairedExt(pal, [1, 4]), Buffer.alloc(1024 * 1024)]), wrongVersion];
  for (const keys of [SCREENS.mods, SCREENS.sounds_switch]) {
    const plain = render({ palette: pal, keys });
    assert.ok(render({ palette: pal, ext: [], keys }).equals(plain));
    for (const ext of bad) assert.ok(render({ palette: pal, ext, keys }).equals(plain));
  }
});

test("without a palette file a style_ext file is not used", () => {
  const stock = render({ keys: SCREENS.sounds_switch });
  assert.ok(render({ ext: styleExt([1 | 2 | 4 | 8 | 16, 4]), keys: SCREENS.sounds_switch }).equals(stock));
});

test("a style_ext file that names another palette file, or none, is not used", () => {
  const pal = palette(colors());
  const other = palette(colors({ 8: 0xff010203 }));
  for (const keys of [SCREENS.mods_second, SCREENS.sounds_switch]) {
    const plain = render({ palette: pal, keys });
    const mine = render({ palette: pal, ext: [RING | SWITCH, 4], keys });
    assert.ok(!mine.equals(plain), "its own palette file: used");
    assert.ok(render({ palette: pal, ext: pairedExt(other, [RING | SWITCH, 4]), keys }).equals(plain), "another palette file's");
    assert.ok(render({ palette: pal, ext: styleExt([RING | SWITCH, 4]), keys }).equals(plain), "no palette file named");
    assert.ok(render({ palette: pal, ext: styleExt([RING | SWITCH, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xffffffff, 0xffffffff]), keys }).equals(plain));
  }
  // the palette file's bytes are what is named: a style of its own changes them
  const styled = palette(colors(), palettes["windows_98.dark"].style);
  assert.ok(render({ palette: styled, ext: pairedExt(pal, [RING, 4]), keys: SCREENS.mods_second }).equals(render({ palette: styled, keys: SCREENS.mods_second })));
});

// what a new theme publishes for an old toolkit: its palette file and a style_ext file beside it
const XP = palette(palettes["windows_xp.dark"].colors, palettes["windows_xp.dark"].style);
const XP_EXT = styleExt([1 | 2 | 4 | 8 | 16, 4, 106, 0, 236, 128, 10, 0xff1f1f20, 0xff00ee8b, 0xffffffff, 1]);

test("an old toolkit reads a theme with a style_ext file as the theme without it", () => {
  const screens = { mods: SCREENS.mods, sounds_switch: SCREENS.sounds_switch };
  if (RECORD) {
    const frames: Record<string, string> = { ext: sha(XP_EXT) };
    for (const [screen, keys] of Object.entries(screens)) frames[`windows_xp.dark+style_ext/${screen}`] = frameHash({ bin: OLD_BIN, palette: XP, ext: XP_EXT, keys });
    writeFileSync(oldFramesPath, JSON.stringify(frames).replace(/,"/g, ',\n"') + "\n");
    return;
  }
  const old = JSON.parse(readFileSync(oldFramesPath, "utf8")) as Record<string, string>;
  const golden = JSON.parse(readFileSync(goldenPath, "utf8")) as Record<string, string>;
  assert.equal(sha(XP_EXT), old.ext, "the frames were recorded with this style_ext file");
  for (const screen of Object.keys(screens)) {
    assert.equal(old[`windows_xp.dark+style_ext/${screen}`], golden[`windows_xp.dark/${screen}`], `${screen}: the old toolkit ignores the file`);
    assert.notEqual(golden[`windows_xp.dark/${screen}`], golden[`stock/${screen}`], `${screen}: and uses the palette`);
  }
});

test("the toolkit reads palette files that older themes wrote, version 1 and 2, as the old toolkit did", () => {
  const golden = JSON.parse(readFileSync(goldenPath, "utf8")) as Record<string, string>;
  for (const name of ["ember.dark", "windows_98.dark", "windows_7.dark"]) {
    const buf = palette(palettes[name].colors, palettes[name].style);
    for (const screen of ["mods", "sounds_switch", "dialog"])
      assert.equal(frameHash({ palette: buf, keys: SCREENS[screen] }), golden[`${name}/${screen}`], `${name}: ${screen}`);
  }
});

// ---- what the layout and control looks draw -------------------------------------------------------------------

const ACCENT = 0xff12ab34, LINE = 0xff654321, SEL = 0xff0a0b0c, SWON = 0xff00ee8b;
const colors = (over: Record<number, number> = {}) => {
  const c = [...palettes["ember.dark"].colors];
  // role order: bg_bottom line text muted accent accent_ink mark_end off card card_edge rail rail_row tile selection chip deep
  Object.entries({ 1: LINE, 4: ACCENT, 13: SEL, ...over }).forEach(([i, v]) => { c[Number(i)] = v; });
  return c;
};
const RING = 1, SWITCH = 2, STACKED = 4, STEPPER = 8, CENTER = 16, PANELS = 32;
// flags ring row_h row_gap rail_w tab_h tab_gap switch_off switch_on switch_knob font head_h
const ext = (flags: number, more: number[] = []) => [flags, ...more];

function reader(buf: Buffer) {
  const pam = buf.subarray(0, 2).toString() === "P7";
  const head = pam ? buf.indexOf("ENDHDR\n") + 7 : 17;
  const n = pam ? 4 : 3;
  return (x: number, y: number) => {
    const i = head + (y * 1920 + x) * n;
    return pam ? [buf[i], buf[i + 1], buf[i + 2], buf[i + 3]] : [buf[i], buf[i + 1], buf[i + 2]];
  };
}
const rgb = (c: number) => [(c >> 16) & 255, (c >> 8) & 255, c & 255];
const same = (a: number[], c: number) => rgb(c).every((v, i) => a[i] === v);
/** the lengths of the runs of a color down a column */
function runs(buf: Buffer, x: number, c: number, y0 = 0, y1 = 1080) {
  const at = reader(buf), out: number[] = [];
  let len = 0;
  for (let y = y0; y < y1; y++) {
    if (same(at(x, y), c)) len++;
    else { if (len) out.push(len); len = 0; }
  }
  return out;
}
const along = (buf: Buffer, y: number, c: number, x0 = 0, x1 = 1920) => {
  const at = reader(buf);
  for (let x = x0; x < x1; x++) if (same(at(x, y), c)) return x;
  return -1;
};
const count = (buf: Buffer, c: number) => {
  const at = reader(buf);
  let n = 0;
  for (let y = 0; y < 1080; y++) for (let x = 340; x < 1580; x++) if (same(at(x, y), c)) n++;
  return n;
};

test("a ring is the focus of a row: its width, no accent bar", () => {
  const pal = palette(colors());
  const plain = render({ palette: pal, keys: SCREENS.mods_second });
  const ringed = render({ palette: pal, ext: ext(RING, [4]), keys: SCREENS.mods_second });
  assert.deepEqual(runs(plain, 1450, ACCENT, 200, 1000), [2, 2], "the toolkit's own: 2 px");
  assert.deepEqual(runs(ringed, 1450, ACCENT, 200, 1000), [4, 4]);
  assert.deepEqual(runs(render({ palette: pal, ext: ext(RING, [6]), keys: SCREENS.mods_second }), 1450, ACCENT, 200, 1000), [6, 6]);
  assert.deepEqual(runs(render({ palette: pal, ext: ext(RING, [0]), keys: SCREENS.mods_second }), 1450, ACCENT, 200, 1000), [4, 4], "0 is 4 px");
  // the accent bar inside the row's left edge, 40 px tall, is the toolkit's; a ring has none
  assert.ok(Math.max(0, ...runs(plain, 695, ACCENT, 300, 440)) >= 35, "a bar in the toolkit's own");
  assert.ok(Math.max(0, ...runs(ringed, 695, ACCENT, 300, 440)) < 30, "no bar with a ring");
});

test("a row's height and the gap below it, and the rail's width, come from the style", () => {
  const pal = palette(colors());
  const sel = (b: Buffer) => runs(b, 1450, SEL, 200, 1000);
  assert.deepEqual(sel(render({ palette: pal, keys: SCREENS.mods_second })), [92], "96 px less a 2 px outline each side");
  assert.deepEqual(sel(render({ palette: pal, ext: ext(RING, [4, 106, 0]), keys: SCREENS.mods_second })), [98], "106 less 4 px rings");
  // the next row starts where the gap ends: the header rule and the first row's detail are not what moves, the list's length is
  const gap0 = render({ palette: pal, ext: ext(RING, [4, 106, 0]), keys: `${SCREENS.mods},DOWN,DOWN,DOWN,DOWN,DOWN,DOWN` });
  const gap20 = render({ palette: pal, ext: ext(RING, [4, 106, 20]), keys: `${SCREENS.mods},DOWN,DOWN,DOWN,DOWN,DOWN,DOWN` });
  assert.ok(!gap0.equals(gap20));
  // the pane starts after the rail: PAD 26 + rail + PANE_GAP 24 from the card's left edge, 340
  const rule = (b: Buffer, rail: number) => along(b, 211, LINE, 340 + 26 + rail + 4, 1500);
  assert.equal(rule(render({ palette: pal, keys: SCREENS.mods }), 300), 340 + 26 + 300 + 24);
  assert.equal(rule(render({ palette: pal, ext: ext(0, [0, 0, 0, 244]), keys: SCREENS.mods }), 244), 340 + 26 + 244 + 24);
  assert.equal(rule(render({ palette: pal, ext: ext(0, [0, 0, 0, 9999]), keys: SCREENS.mods }), 400), 340 + 26 + 400 + 24, "a width is limited");
  render({ palette: pal, ext: ext(RING | SWITCH | STACKED | STEPPER | CENTER, [99, 9999, 9999, 9999, 9999, 9999, 0, 0, 0, 77]), keys: SCREENS.sounds_slider });
});

test("the header's height moves the title's rule and the rows under it", () => {
  const pal = palette(colors());
  const rule = (b: Buffer) => [...Array(1080).keys()].filter((y) => along(b, y, LINE, 1000, 1001) === 1000);
  const own = render({ palette: pal, keys: SCREENS.mods_second });
  const low = render({ palette: pal, ext: ext(CENTER, [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 78]), keys: SCREENS.mods_second });
  // the card's top is at 70: the toolkit's rule 141 below it, the style's 78
  assert.ok(rule(own).includes(211) && !rule(own).includes(148));
  assert.ok(rule(low).includes(148) && !rule(low).includes(211));
  const sel = (b: Buffer) => [...Array(1080).keys()].find((y) => same(reader(b)(1450, y), SEL));
  assert.equal(sel(own)! - sel(low)!, 211 - 148, "the rows move up with it");
  assert.ok(rule(render({ palette: pal, ext: ext(CENTER, [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5]), keys: SCREENS.mods })).includes(70 + 64), "limited");
});

test("a switch is a pill of the style's colors", () => {
  const pal = palette(colors());
  const on = render({ palette: pal, ext: ext(SWITCH, [0, 0, 0, 0, 0, 0, 0xff1f1f20, SWON, 0xffffffff]), keys: SCREENS.sounds_switch });
  const plain = render({ palette: pal, keys: SCREENS.sounds_switch });
  assert.equal(count(plain, SWON), 0);
  const n = count(on, SWON);
  assert.ok(n > 1500 && n < 72 * 40, `a 72 x 40 pill less its knob: ${n}`);
  const off = render({ palette: pal, ext: ext(SWITCH, [0, 0, 0, 0, 0, 0, 0xff1f1f20, SWON, 0xffffffff]), keys: SCREENS.sounds_switch, conf: "all=0\n" });
  assert.equal(count(off, SWON), 0);
  assert.ok(count(off, 0xff1f1f20) > 1500, "an off switch's track");
  assert.ok(count(render({ palette: pal, ext: ext(SWITCH), keys: SCREENS.sounds_switch }), SWON) === 0, "without colors, the accent and the off color");
});

test("a ring around the focused rail tab, and stacked tabs", () => {
  const pal = palette(colors());
  const plain = render({ palette: pal, ext: ext(0), keys: "" });
  const stacked = render({ palette: pal, ext: ext(RING | STACKED, [4, 0, 0, 244, 124, 8]), keys: "" });
  assert.ok(!stacked.equals(plain));
  // the focused tab: a ring in the accent, 4 px, around a box the width of the rail less its 12 px margins
  assert.deepEqual(runs(stacked, 420, ACCENT, 180, 330).slice(0, 2), [4, 4]);
});

test("a ring of the style's width around the focused rail tab that does not stack", () => {
  const pal = palette(colors());
  // the focused tab is filled with the accent: its ring lies outside it, so a column across it is tab and ring
  const across = (b: Buffer) => Math.max(...[...Array(240).keys()].map((i) => Math.max(0, ...runs(b, 400 + i, ACCENT, 150, 400))));
  assert.equal(across(render({ palette: pal, keys: "" })), 100 + 2 * 2, "the toolkit's own: 2 px");
  assert.equal(across(render({ palette: pal, ext: ext(RING, [6]), keys: "" })), 100 + 2 * 6);
});

test("tabs of the style's sizes give way to the rail when they do not fit it", () => {
  const ROW = 0xff445566;
  const pal = palette(colors({ 11: ROW }));
  // the other tabs are flat, of the rail row's color; the rail ends 26 px above the card's bottom at 1010
  const below = (b: Buffer) => Math.max(...[...Array(1080).keys()].filter((y) => same(reader(b)(400, y), ROW)));
  const fits = render({ palette: pal, ext: ext(STACKED, [0, 0, 0, 0, 124, 8]), keys: "" });
  assert.deepEqual(runs(fits, 400, ROW, 150, 1010), [124, 124, 124, 124], "sizes that fit stay");
  const tall = render({ palette: pal, ext: ext(STACKED, [0, 0, 0, 0, 200, 40]), keys: "" });
  assert.ok(below(tall) <= 1010 - 26 - 12, `the last tab ends in the rail: ${below(tall)}`);
  assert.deepEqual(runs(tall, 400, ROW, 150, 1010), [4 * 156], "no gaps, then 156 px tabs: (888 - 92 - 12) / 5");
  // tabs that fit with smaller gaps keep their height: 5 * 150 + 4 * 8 = 782
  assert.deepEqual(runs(render({ palette: pal, ext: ext(STACKED, [0, 0, 0, 0, 150, 40]), keys: "" }), 400, ROW, 150, 1010), [150, 150, 150, 150]);
  // a gap without a tab height is not the style's: the toolkit's tabs
  assert.ok(render({ palette: pal, ext: ext(STACKED, [0, 0, 0, 0, 0, 40]), keys: "" }).equals(render({ palette: pal, ext: ext(STACKED), keys: "" })));
});

test("a low header keeps the page title and its note inside the card", () => {
  const pal = palette(colors());
  const above = (b: Buffer) => {
    const at = reader(b);
    let n = 0;
    for (let y = 0; y < 70; y++) for (let x = 700; x < 1580; x++) if (at(x, y).some((v) => v)) n++;
    return n;
  };
  assert.equal(above(render({ palette: pal, keys: SCREENS.mods })), 0);
  const low = render({ palette: pal, ext: ext(0, [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 64]), keys: SCREENS.mods });
  assert.equal(above(low), 0, "nothing above the card's top");
});

test("translucent colors reach the frame as alpha", () => {
  const pal = palette(colors({ 8: 0xf2151718, 12: 0x00151718, 13: 0xb3000000 }));
  const frame = render({ palette: pal, keys: SCREENS.mods, alpha: true });
  const at = reader(frame);
  assert.equal(at(900, 900)[3], 0xf2, "the card");
  assert.equal(at(100, 100)[3], 0, "the screen around it");
});

test("the rail and the page can be two panels with the screen between them, the rail's tabs across its panel", () => {
  const pal = palette(colors({ 8: 0xf2151718 }));
  const split = render({ palette: pal, ext: ext(PANELS | RING | STACKED, [4, 0, 0, 244]), keys: "", alpha: true });
  const at = reader(split);
  assert.equal(at(340 + 120, 900)[3], 0xf2, "the rail's panel, from the card's left edge");
  assert.equal(at(340 + 244 + 8, 900)[3], 0, "16 px of screen");
  assert.equal(at(340 + 244 + 16 + 100, 900)[3], 0xf2, "the page's panel");
  assert.equal(at(900, 900)[3], at(340 + 120, 900)[3]);
  const opaque = palette(colors());
  const one = render({ palette: opaque, ext: ext(RING | STACKED, [4, 0, 0, 244]), keys: "" });
  const two = render({ palette: opaque, ext: ext(PANELS | RING | STACKED, [4, 0, 0, 244]), keys: "" });
  // the page's title rule crosses its whole panel; in one card it starts at the page's text
  assert.equal(along(two, 211, LINE, 340 + 244 + 4, 1500), 340 + 244 + 16);
  assert.equal(along(one, 211, LINE, 340 + 26 + 244 + 4, 1500), 340 + 26 + 244 + 24);
  // a 1 px panel edge: the card's edge color, then the panel's own
  assert.ok(same(reader(two)(340, 900), colors()[9]) && !same(reader(two)(341, 900), colors()[9]));
  // the focused tab's ring: inside the rail's 12 px margins in one card, at the rail panel's edge in two
  assert.equal(along(one, 250, ACCENT, 340, 700), 340 + 26 + 12);
  assert.equal(along(two, 250, ACCENT, 340, 700), 340);
});

test("a font set the style asks for, and the toolkit's own where it is not installed", () => {
  const pal = palette(colors());
  const own = render({ palette: pal, ext: ext(STEPPER), keys: SCREENS.sounds });
  const humanist = render({ palette: pal, ext: ext(STEPPER, [0, 0, 0, 0, 0, 0, 0, 0, 0, 1]), keys: SCREENS.sounds });
  assert.ok(!humanist.equals(own), "the humanist set draws other glyphs");
  const only = mkdtempSync(join(TMP, "fonts-"));
  for (const f of readdirSync(join(REPO, "device/lib/ui/font")).filter((n) => /^(body|strong|small|title|mono)\.tgf$/.test(n)))
    writeFileSync(join(only, f), readFileSync(join(REPO, "device/lib/ui/font", f)));
  const fallback = render({ palette: pal, ext: ext(STEPPER, [0, 0, 0, 0, 0, 0, 0, 0, 0, 1]), keys: SCREENS.sounds, fonts: only });
  assert.ok(fallback.equals(own), "set 1 is not there: set 0");
  writeFileSync(join(only, "humanist-body.tgf"), "TGF1 broken");
  assert.ok(render({ palette: pal, ext: ext(STEPPER, [0, 0, 0, 0, 0, 0, 0, 0, 0, 1]), keys: SCREENS.sounds, fonts: only }).equals(own), "a broken file too");
  rmSync(only, { recursive: true, force: true });
});

test("a character the humanist set lacks is drawn from the toolkit's own face, not as a question mark", () => {
  const pal = palette(colors());
  const humanist = [STEPPER, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1];
  // "~" is left out of every humanist face (no label uses it); the page title is in the title face, which lacks more
  for (const [label, keys] of [["a~b|c", SCREENS.sounds], ["Q$#", SCREENS.sounds]] as const) {
    const lack = render({ palette: pal, ext: ext(humanist[0], humanist.slice(1)), keys, relabel: ["Melody / Mute", label] });
    const question = render({ palette: pal, ext: ext(humanist[0], humanist.slice(1)), keys, relabel: ["Melody / Mute", label.replace(/[~|$#]/g, "?")] });
    assert.ok(!lack.equals(question), `${label} is drawn, not replaced by ?`);
    assert.ok(!lack.equals(render({ palette: pal, ext: ext(STEPPER), keys, relabel: ["Melody / Mute", label] })), "in the humanist set");
  }
});

/** a mod's saved settings after these keys */
function saved(id: string, o: Render): string {
  const r = rootOf(o);
  try {
    driver(NEW_BIN).ask([{ root: r, keys: o.keys, fonts: join(REPO, "device/lib/ui/font"), what: "hash" }]);
    return readFileSync(join(r, "data/tinkerglass/config", `${id}.conf`), "utf8");
  } finally {
    rmSync(r, { recursive: true, force: true });
  }
}

test("the pointer's targets are where a style draws its tabs, rows and steppers", () => {
  const look = { palette: palette(colors()), ext: ext(PANELS | RING | STACKED | STEPPER | SWITCH, [4, 106, 0, 244, 124, 8]), conf: "volume=50\n" };
  // tabs: 244 x 124 from 340,188 every 132 px. Rows: 106 px from y 221, x 626 to 1554, no gaps. Each y is
  // outside the same tab or row of the toolkit's own sizes, and x 345 is left of its tabs.
  const after = (clicks: string) => saved("sounds", { ...look, keys: `CLICK@345:430,CLICK@900:430,${clicks}` });
  const choice = (y: number) => saved("background", { ...look, keys: `CLICK@345:430,CLICK@900:225,CLICK@1523:${y}` });
  assert.match(after("CLICK@1523:350"), /^volume=60$/m, "the up arrow");
  assert.match(after("CLICK@1523:410"), /^volume=40$/m, "the down arrow");
  assert.match(after("CLICK@1300:380"), /^volume=50$/m, "where the toolkit's own bar would be");
  assert.match(choice(350), /^screensaver=Background$/m, "a choice's up arrow");
  assert.match(choice(410), /^screensaver=My picture$/m, "its down arrow");
  assert.match(after("CLICK@900:535"), /^all=0$/m, "a switch, at its row's foot");
  // between the two panels: the card, not beside it, which would close the console
  assert.match(after("CLICK@592:900,CLICK@1523:350"), /^volume=60$/m);
});

test("every flag on screens of every kind draws without crashing, with hostile sizes too", () => {
  const pal = palette(colors({ 8: 0xf2151718, 12: 0 }), palettes["windows_xp.dark"].style);
  const all = RING | SWITCH | STACKED | STEPPER | CENTER | PANELS;
  const runs = [[4, 106, 0, 244, 124, 8, 0xff1f1f20, SWON, 0xffffffff, 1], [255, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0, 0, 0, 0xffffffff], [1, 1, 1, 1, 1, 1, 1]]
    .flatMap((words) => Object.values(SCREENS).map((keys) => ({ palette: pal, ext: ext(all, words), keys })));
  frameHashes(runs);   // a console that crashes or fails answers an error, which fails the test
});

// ---- the two files are not one transaction -------------------------------------------------------------------

/** the console of render_driver.c, one step per line: files can be changed between the steps */
async function live(r: string, run: (step: (cmd?: string) => Promise<string>) => Promise<void>) {
  const p = spawn(LIVE_BIN, [], { env: { ...process.env, TG_ROOT: r, TG_UI_FONTS: join(REPO, "device/lib/ui/font"), TG_FRAME_HASH: "1" } });
  const lines = createInterface({ input: p.stdout })[Symbol.asyncIterator]();
  /** the hash of the frame the step drew */
  const step = async (cmd = "poll") => {
    p.stdin.write(`${cmd}\n`);
    const line = await lines.next();
    assert.equal(line.done, false);
    return String(line.value).split(" ")[1];
  };
  try {
    await step("down");   // off Home, whose "Data N% used" line is no part of these looks
    await run(step);
  } finally {
    const exited = new Promise((done) => p.once("exit", done));
    p.stdin.end();
    if (p.exitCode === null && p.signalCode === null) await exited;
  }
}
const put = (r: string, name: "palette" | "style_ext", b: Buffer) => writeFileSync(join(r, "data/tinkerglass/run/ui", name), b);

test("an open console shows a palette file with its own style file only, whichever file of a pair lands first", async () => {
  const A = palette(colors()), B = palette(colors({ 8: 0xff010203 })), C = palette(colors({ 8: 0xff030201 }));
  const eA = pairedExt(A, [RING | SWITCH, 4]), eB = pairedExt(B, [RING | SWITCH | STACKED, 4, 0, 0, 244, 124, 8]);
  const refs: Record<string, string> = {};
  for (const [name, pal, x] of [["A", A, eA], ["B", B, eB], ["B plain", B, undefined], ["C plain", C, undefined], ["C with B's", C, eB]] as const) {
    const r = root();
    put(r, "palette", pal);
    if (x) put(r, "style_ext", x);
    await live(r, async (step) => { refs[name] = await step(); });
    rmSync(r, { recursive: true, force: true });
  }
  assert.ok(refs.A !== refs.B && refs.B !== refs["B plain"] && refs["B plain"] !== refs["C plain"], "the looks differ");
  assert.equal(refs["C with B's"], refs["C plain"], "a style file left from another theme is not used at the first read");
  const r = root();
  put(r, "palette", A);
  put(r, "style_ext", eA);
  await live(r, async (step) => {
    assert.equal(await step(), refs.A);
    put(r, "style_ext", eB);                                   // a writer's first half of A -> B
    assert.equal(await step(), refs.A, "the new style file beside the old palette file: nothing changes");
    put(r, "palette", B);
    assert.equal(await step(), refs.B, "the pair is whole");
    put(r, "palette", C);                                      // B -> C, a theme without a style file: it goes last
    assert.equal(await step(), refs["C plain"], "B's style file beside C's palette file is not used");
    unlinkSync(join(r, "data/tinkerglass/run/ui/style_ext"));
    assert.equal(await step(), refs["C plain"]);
    put(r, "style_ext", eB);
    assert.equal(await step(), refs["C plain"], "a style file that names another palette file is not used");
    unlinkSync(join(r, "data/tinkerglass/run/ui/palette"));
    assert.notEqual(await step(), refs["C plain"], "no palette file: the toolkit's own");
  });
  rmSync(r, { recursive: true, force: true });
});

test("an open console drops the style file when it goes, with the same palette bytes, a stale one, or no palette", async () => {
  const A = palette(colors()), B = palette(colors({ 8: 0xff010203 }));
  const eA = pairedExt(A, [RING | SWITCH | STACKED, 4, 0, 0, 244, 124, 8]);
  const refs: Record<string, string> = {};
  for (const [name, pal, x] of [["A", A, eA], ["A plain", A, undefined], ["B plain", B, undefined], ["none", undefined, undefined]] as const) {
    const r = root();
    if (pal) put(r, "palette", pal);
    if (x) put(r, "style_ext", x);
    await live(r, async (step) => { refs[name] = await step(); });
    rmSync(r, { recursive: true, force: true });
  }
  assert.ok(refs.A !== refs["A plain"] && refs["A plain"] !== refs["B plain"] && refs["B plain"] !== refs.none, "the looks differ");
  const ext = (r: string) => join(r, "data/tinkerglass/run/ui/style_ext");
  const r = root();
  put(r, "palette", A);
  put(r, "style_ext", eA);
  await live(r, async (step) => {
    assert.equal(await step(), refs.A);
    put(r, "palette", A);                    // the same theme's colors without its looks: the palette file again
    assert.equal(await step(), refs.A, "its style file still names it");
    unlinkSync(ext(r));                      // then the style file goes
    assert.equal(await step(), refs["A plain"], "the same palette bytes do not keep the looks");
    assert.equal(await step(), refs["A plain"]);
    put(r, "style_ext", eA);
    put(r, "palette", A);
    assert.equal(await step(), refs.A, "the pair again");
    put(r, "palette", B);                    // a switch to a theme without looks whose removal failed
    assert.equal(await step(), refs["B plain"], "a stale style file beside a new palette file is not used");
    assert.equal(await step(), refs["B plain"]);
    put(r, "style_ext", eA);
    put(r, "palette", A);
    assert.equal(await step(), refs.A);
    unlinkSync(join(r, "data/tinkerglass/run/ui/palette"));   // Original: the palette file goes first
    assert.equal(await step(), refs.none, "no palette file: the toolkit's own, the style file left");
    unlinkSync(ext(r));
    assert.equal(await step(), refs.none);
  });
  rmSync(r, { recursive: true, force: true });
});
