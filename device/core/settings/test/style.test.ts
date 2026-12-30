// The console under a theme's layout and controls (tg_style_ext, <run>/ui/style_ext): what each value draws, and that
// a console shows a style file only beside the palette file it names.
import assert from "node:assert/strict";
import { spawn, spawnSync } from "node:child_process";
import { mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, symlinkSync, unlinkSync, writeFileSync } from "node:fs";
import { createInterface } from "node:readline";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { ccSanitized, linuxC } from "../../../../host/testing.ts";
import { settingsText } from "../../../../host/core/src/plan.ts";
import { validateManifest } from "../../../../host/core/src/mod/manifest.ts";
import type { BundleMod } from "../../../../host/core/src/bundle.ts";
import { tmpDir } from "../../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../../..");
const TMP = tmpDir("style-");
const BIN = join(TMP, "console");
const LIVE_BIN = join(TMP, "console-live");   // the console one step per line, to change files between refreshes
const FONTS = join(REPO, "device/lib/ui/font");

before(() => {
  const dirs = ["device/sdk", "device/runtime/common", "device/lib/ui"].flatMap((d) => ["-I", join(REPO, d)]);
  for (const [bin, main] of [[BIN, "settings.c"], [LIVE_BIN, "test/render_driver.c"]]) {
    ccSanitized(bin, join(REPO, "device/core/settings", main), ["-DTG_HOST", "-O1", "-w", "-std=gnu11", ...dirs,
      join(REPO, "device/lib/ui/ui.c"), join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c"), "-lm", "-lpthread"]);
  }
});
after(() => rmSync(TMP, { recursive: true, force: true }));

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
/** a goggles tree with the two mods; relabel changes a text of theirs */
function root(relabel?: [string, string]): string {
  const r = mkdtempSync(join(TMP, "root-"));
  const ver = join(r, "vendor/tinkerglass/v1");
  mkdirSync(ver, { recursive: true });
  symlinkSync("v1", join(r, "vendor/tinkerglass/current"));
  const text = settingsText([background, sounds]);
  writeFileSync(join(ver, "settings"), relabel ? text.replaceAll(relabel[0], relabel[1]) : text);
  for (const d of ["config", "run/display", "run/ui", "log"]) mkdirSync(join(r, "data/tinkerglass", d), { recursive: true });
  return r;
}

const SOUNDS = "DOWN,OK,DOWN,OK";
const SCREENS = {
  home: "",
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

// roles: bg_bottom line text muted accent accent_ink mark_end off card card_edge rail rail_row tile selection chip deep
const DARK = [
  0xff0d0807, 0x30ffffff, 0xffffffff, 0xffc5ada4, 0xffffb078, 0xff301709, 0xffff7059, 0xff57413a,
  0xff190f0c, 0xff593a2c, 0xff120b09, 0xff281a15, 0xff302019, 0xff432c22, 0xff39271f, 0xff512b19,
];
// a tg_style with every shape: square and raised edges, a title band, check boxes, trackbars
const SHAPES = [
  7, 100, 0xff8a8a8a, 0xff000000, 0xff000080, 0xff1084d0, 0xffffffff, 0xff1e1e1e, 0xff808080, 0xfff0f0f0, 0xff555555, 0,
];
const ACCENT = 0xff12ab34, LINE = 0xff654321, SEL = 0xff0a0b0c;
const colors = (over: Record<number, number> = {}) => {
  const c = [...DARK];
  for (const [i, v] of Object.entries({ 1: LINE, 4: ACCENT, 13: SEL, ...over })) c[Number(i)] = v;
  return c;
};

function file(magic: number, version: number, words: number[]): Buffer {
  const buf = Buffer.alloc(8 + words.length * 4);
  [magic, version, ...words].forEach((w, i) => buf.writeUInt32LE(w >>> 0, i * 4));
  return buf;
}
const palette = (c: number[], style?: number[]) => file(0x5447504c, style ? 2 : 1, [...c, ...(style ?? [])]);

/** tg_style_ext's fields, in their order; the palette's hash follows them */
const FIELDS = ["flags", "ring", "row_h", "row_gap", "rail_w", "tab_h", "tab_gap", "switch_off", "switch_on", "switch_knob", "font", "head_h"] as const;
type Looks = Partial<Record<(typeof FIELDS)[number], number>>;
const styleExt = (looks: Looks, hash = 0n) =>
  file(0x58534754, 1, [...FIELDS.map((f) => looks[f] ?? 0), Number(hash & 0xffffffffn), Number(hash >> 32n)]);
/** a style_ext file that names this palette file (tg_style_pair_hash: FNV-1a, 64 bit) */
function pairedExt(pal: Buffer, looks: Looks): Buffer {
  let h = 14695981039346656037n;
  for (const x of pal) h = ((h ^ BigInt(x)) * 1099511628211n) & 0xffffffffffffffffn;
  return styleExt(looks, h);
}

/** ext: the looks of a style_ext file made for this palette file, or the bytes of one as they are */
interface Run { palette?: Buffer; ext?: Buffer | Looks; keys: string; fonts?: string; conf?: string; relabel?: [string, string] }
/** the console run with these keys, in a tree of its own that `read` still sees */
function run<T>(o: Run, frame: string, read: (r: string) => T): T {
  const r = root(o.relabel);
  if (o.palette) put(r, "palette", o.palette);
  if (o.ext) put(r, "style_ext", Buffer.isBuffer(o.ext) ? o.ext : pairedExt(o.palette!, o.ext));
  if (o.conf) writeFileSync(join(r, "data/tinkerglass/config/sounds.conf"), o.conf);
  try {
    const p = spawnSync(BIN, [], {
      env: { ...process.env, TG_ROOT: r, TG_UI_KEYS: o.keys, TG_UI_FONTS: o.fonts ?? FONTS, TG_UI_DUMP: join(r, frame) },
      encoding: "utf8", timeout: 20000,
    });
    assert.equal(p.status, 0, p.stderr);
    return read(r);
  } finally {
    rmSync(r, { recursive: true, force: true });
  }
}
/** the last frame the console draws for these keys: every frame goes to the same file */
const render = (o: Run) => run(o, "frame.ppm", (r) => readFileSync(join(r, "frame.ppm")));
const put = (r: string, name: "palette" | "style_ext", b: Buffer) => writeFileSync(join(r, "data/tinkerglass/run/ui", name), b);

function reader(ppm: Buffer) {
  const head = ppm.length - 1920 * 1080 * 3;
  return (x: number, y: number) => [...ppm.subarray(head + (y * 1920 + x) * 3, head + (y * 1920 + x) * 3 + 3)];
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

test("zero, truncated, garbage, oversized and wrong-version style_ext files change nothing", () => {
  const pal = palette(DARK), good = pairedExt(pal, { row_h: 120 });
  const wrongVersion = Buffer.from(good);
  wrongVersion.writeUInt32LE(2, 4);
  const bad = [Buffer.from("not a style"), Buffer.alloc(60, 0xa5), good.subarray(0, 30), Buffer.concat([good, Buffer.alloc(1024 * 1024)]), wrongVersion];
  for (const keys of [SCREENS.mods, SCREENS.sounds_switch]) {
    const plain = render({ palette: pal, keys });
    assert.ok(!render({ palette: pal, ext: good, keys }).equals(plain), "a valid one does");
    assert.ok(render({ palette: pal, ext: {}, keys }).equals(plain));
    for (const ext of bad) assert.ok(render({ palette: pal, ext, keys }).equals(plain));
  }
});

test("a style_ext file without a palette file, or that names another one or none, is not used", () => {
  const keys = SCREENS.sounds_switch, looks = { row_h: 120 };
  assert.ok(render({ ext: styleExt(looks), keys }).equals(render({ keys })), "no palette file");
  const pal = palette(colors()), plain = render({ palette: pal, keys });
  assert.ok(render({ palette: pal, ext: pairedExt(palette(DARK), looks), keys }).equals(plain), "another palette file's");
  assert.ok(render({ palette: pal, ext: styleExt(looks), keys }).equals(plain), "no palette file named");
  // the palette file's bytes are what is named: a style of its own changes them
  const styled = palette(colors(), SHAPES);
  assert.ok(render({ palette: styled, ext: pairedExt(pal, looks), keys }).equals(render({ palette: styled, keys })));
});

test("a row's height and the gap below it, and the rail's width, come from the style", () => {
  const pal = palette(colors());
  const sel = (ext?: Looks) => runs(render({ palette: pal, ext, keys: SCREENS.mods_second }), 1450, SEL, 200, 1000);
  assert.deepEqual(sel(), [92], "96 px less a 2 px outline each side");
  assert.deepEqual(sel({ row_h: 106 }), [102]);
  assert.deepEqual(sel({ row_h: 9999 }), [196], "a height is limited");
  // the second row's top moves with the first row's height and gap
  const top = (ext?: Looks) => {
    const at = reader(render({ palette: pal, ext, keys: SCREENS.mods_second }));
    return [...Array(1080).keys()].findIndex((y) => same(at(1450, y), SEL));
  };
  assert.equal(top({ row_h: 106 }) - top(), 0, "106 px without a gap are the toolkit's 96 and 10");
  assert.equal(top({ row_h: 106, row_gap: 20 }) - top({ row_h: 106 }), 20);
  // the pane starts after the rail: PAD 26 + rail + PANE_GAP 24 from the card's left edge, 340
  const rule = (rail: number, ext?: Looks) => along(render({ palette: pal, ext, keys: SCREENS.mods }), 211, LINE, 340 + 26 + rail + 4, 1500);
  assert.equal(rule(300), 340 + 26 + 300 + 24);
  assert.equal(rule(244, { rail_w: 244 }), 340 + 26 + 244 + 24);
  assert.equal(rule(400, { rail_w: 9999 }), 340 + 26 + 400 + 24, "a width is limited");
});

test("the header's height moves the title's rule and the rows under it", () => {
  const pal = palette(colors());
  const rule = (b: Buffer) => [...Array(1080).keys()].filter((y) => along(b, y, LINE, 1000, 1001) === 1000);
  const own = render({ palette: pal, keys: SCREENS.mods_second });
  const low = render({ palette: pal, ext: { head_h: 78 }, keys: SCREENS.mods_second });
  // the card's top is at 70: the toolkit's rule 141 below it, the style's 78
  assert.ok(rule(own).includes(211) && !rule(own).includes(148));
  assert.ok(rule(low).includes(148) && !rule(low).includes(211));
  const sel = (b: Buffer) => [...Array(1080).keys()].find((y) => same(reader(b)(1450, y), SEL));
  assert.equal(sel(own)! - sel(low)!, 211 - 148, "the rows move up with it");
  assert.ok(rule(render({ palette: pal, ext: { head_h: 5 }, keys: SCREENS.mods })).includes(70 + 64), "limited");
});

test("a low header keeps the page title and the Applied note inside the card", () => {
  const pal = palette(colors());
  const at = reader(render({ palette: pal, ext: { head_h: 64 }, keys: SCREENS.mods }));
  for (let y = 0; y < 70; y++) for (let x = 700; x < 1580; x++) assert.deepEqual(at(x, y), [0, 0, 0], `${x},${y} is above the card`);
  // Background's page: change the picture, Apply. The rows of the accent pill at the page's right end, above the rule
  const pill = (rule: number, ext?: Looks) => {
    const b = run({ palette: pal, ext, keys: `${SCREENS.background},RIGHT,DOWN,DOWN,OK` }, "f-%d.ppm", (r) => readFileSync(join(r, "f-7.ppm")));   // after the 7th key
    const rows = [...Array(rule).keys()].filter((y) => along(b, y, ACCENT, 1000, 1560) >= 0);
    return [rows[0], rows.at(-1)];
  };
  assert.deepEqual(pill(211), [211 - 74, 211 - 15], "the toolkit's header: 60 px, 74 above the rule");
  assert.deepEqual(pill(134, { head_h: 64 }), [72, 131], "a 64 px header: centered under the card's top at 70");
});

test("tabs of the style's sizes give way to the rail when they do not fit it", () => {
  const ROW = 0xff445566;
  const pal = palette(colors({ 11: ROW }));
  // the tabs that are not focused are flat, of the rail row's color; the rail ends 26 px above the card's bottom at 1010
  const tabs = (ext: Looks) => runs(render({ palette: pal, ext, keys: SCREENS.home }), 432, ROW, 150, 1010);
  assert.deepEqual(tabs({ tab_h: 124, tab_gap: 8 }), [122, 122, 122, 122], "sizes that fit stay, less a 1 px edge each side");
  assert.deepEqual(tabs({ tab_h: 200, tab_gap: 40 }), [154, 154, 154, 154], "no gaps, then 156 px tabs: (888 - 92 - 12) / 5");
  // tabs that fit with smaller gaps keep their height: 5 * 150 + 4 * 8 = 782
  assert.deepEqual(tabs({ tab_h: 150, tab_gap: 40 }), [148, 148, 148, 148]);
  assert.deepEqual(tabs({ tab_gap: 40 }), tabs({}), "a gap without a tab height is not the style's: the toolkit's tabs");
});

// ---- the two files are not one transaction -------------------------------------------------------------------

/** the console of render_driver.c, one step per line: files can be changed between the steps */
async function live(r: string, steps: (step: () => Promise<Buffer>) => Promise<void>) {
  const frame = join(r, "frame.ppm");
  const p = spawn(LIVE_BIN, [], { env: { ...process.env, TG_ROOT: r, TG_UI_FONTS: FONTS, TG_UI_DUMP: frame } });
  const lines = createInterface({ input: p.stdout })[Symbol.asyncIterator]();
  /** the frame on screen after a refresh */
  const step = async (cmd = "poll") => {
    p.stdin.write(`${cmd}\n`);
    assert.equal((await lines.next()).done, false);
    return readFileSync(frame);
  };
  try {
    await step("down");
    await steps(step);
  } finally {
    const exited = new Promise((done) => p.once("exit", done));
    p.stdin.end();
    if (p.exitCode === null && p.signalCode === null) await exited;
  }
}

test("an open console shows a palette file with its own style file only, in whatever order the two change", async () => {
  const pals: Record<string, Buffer> = { A: palette(colors()), B: palette(colors({ 8: 0xff010203 })), C: palette(colors({ 8: 0xff030201 })) };
  const exts: Record<string, Buffer> = { A: pairedExt(pals.A, { head_h: 78 }), B: pairedExt(pals.B, { rail_w: 244, tab_h: 124, tab_gap: 8 }) };
  const r = root();
  const drop = (name: "palette" | "style_ext") => unlinkSync(join(r, "data/tinkerglass/run/ui", name));
  // what a console that finds these files when it opens shows
  const looks: Record<string, Buffer> = {};
  for (const [name, pal, ext] of [["none"], ["A", "A", "A"], ["B", "B", "B"], ["A plain", "A"], ["B plain", "B"], ["C plain", "C"], ["C with B's", "C", "B"]]) {
    const other = root();
    if (pal) put(other, "palette", pals[pal]);
    if (ext) put(other, "style_ext", exts[ext]);
    await live(other, async (step) => { looks[name] = await step(); });
    rmSync(other, { recursive: true, force: true });
  }
  const { "C with B's": stale, ...different } = looks;
  assert.equal(new Set(Object.values(different).map((b) => b.toString("latin1"))).size, 6, "the looks differ");
  assert.ok(stale.equals(looks["C plain"]), "a style file left from another theme is not used at the first read");
  put(r, "palette", pals.A);
  put(r, "style_ext", exts.A);
  await live(r, async (step) => {
    const shows = async (look: string, why: string) => assert.ok((await step()).equals(looks[look]), `${look}: ${why}`);
    await shows("A", "the pair");
    put(r, "style_ext", exts.B);
    await shows("A", "a writer's first half of A to B changes nothing");
    put(r, "palette", pals.B);
    await shows("B", "the pair is whole");
    put(r, "palette", pals.C);              // to a theme without a style file: that file goes last
    await shows("C plain", "B's style file beside C's palette file is not used");
    drop("style_ext");
    await shows("C plain", "nor missed");
    put(r, "style_ext", exts.A);
    put(r, "palette", pals.A);
    await shows("A", "a pair again");
    put(r, "palette", pals.A);              // the same colors without the looks: the palette file again,
    await shows("A", "its style file still names it");
    drop("style_ext");                      // then the style file goes
    await shows("A plain", "the same palette bytes do not keep the looks");
    put(r, "style_ext", exts.A);
    await shows("A", "a pair again");
    put(r, "palette", pals.B);              // a switch to a theme without looks whose removal failed
    await shows("B plain", "a stale style file is not used");
    put(r, "style_ext", exts.B);
    await shows("B", "its own is");
    drop("palette");                        // Original: the palette file goes first
    await shows("none", "no palette file, the style file left");
    drop("style_ext");
    await shows("none", "neither");
  });
});

test("a font set the style asks for, and the toolkit's own where it is not installed", () => {
  const pal = palette(colors()), keys = SCREENS.sounds;
  const own = render({ palette: pal, keys });
  assert.ok(!render({ palette: pal, ext: { font: 1 }, keys }).equals(own), "the humanist set draws other glyphs");
  assert.ok(render({ palette: pal, ext: { font: 9 }, keys }).equals(own), "a set this toolkit does not know");
  const fonts = mkdtempSync(join(TMP, "fonts-"));
  for (const f of readdirSync(FONTS).filter((n) => /^(body|strong|small|title|mono)\.tgf$/.test(n))) symlinkSync(join(FONTS, f), join(fonts, f));
  assert.ok(render({ palette: pal, ext: { font: 1 }, keys, fonts }).equals(own), "set 1 is not there: set 0");
  writeFileSync(join(fonts, "humanist-body.tgf"), "TGF1 broken");
  assert.ok(render({ palette: pal, ext: { font: 1 }, keys, fonts }).equals(own), "a broken file too");
});

test("a character the humanist set lacks is drawn from the toolkit's own face, not as a question mark", () => {
  const pal = palette(colors()), keys = SCREENS.sounds;
  for (const label of ["a~b|c", "Q$#"]) {   // left out of every humanist face (gen_font.py UNUSED)
    const text = (to: string, font: number) => render({ palette: pal, ext: { font }, keys, relabel: ["Melody / Mute", to] });
    const lack = text(label, 1);
    assert.ok(!lack.equals(text(label.replace(/[~|$#]/g, "?"), 1)), `${label} is drawn, not replaced by ?`);
    assert.ok(!lack.equals(text(label, 0)), "in the humanist set");
  }
});

// ---- what the control looks draw -----------------------------------------------------------------------------

const RING = 1, SWITCH = 2, STACKED = 4, STEPPER = 8, CENTER = 16, PANELS = 32, ALL = 63;
const SWOFF = 0xff1f1f20, SWON = 0xff00ee8b;
/** the frame with its alpha */
const alpha = (o: Run) => run(o, "frame.pam", (r) => {
  const b = readFileSync(join(r, "frame.pam")), head = b.length - 1920 * 1080 * 4;
  return (x: number, y: number) => b[head + (y * 1920 + x) * 4 + 3];
});
const count = (buf: Buffer, c: number) => {
  const at = reader(buf);
  let n = 0;
  for (let y = 0; y < 1080; y++) for (let x = 340; x < 1580; x++) if (same(at(x, y), c)) n++;
  return n;
};

test("a ring is the focus of a row: its width, no accent bar", () => {
  const pal = palette(colors());
  const frame = (ext?: Looks) => render({ palette: pal, ext, keys: SCREENS.mods_second });
  const ring = (b: Buffer) => runs(b, 1450, ACCENT, 200, 1000);
  const plain = frame(), ringed = frame({ flags: RING, ring: 4 });
  assert.deepEqual(ring(plain), [2, 2], "the toolkit's own: 2 px");
  assert.deepEqual(ring(ringed), [4, 4]);
  assert.deepEqual(ring(frame({ flags: RING, ring: 6 })), [6, 6]);
  assert.deepEqual(ring(frame({ flags: RING })), [4, 4], "0 is 4 px");
  // the accent bar inside the row's left edge, 40 px tall, is the toolkit's; a ring has none
  assert.ok(Math.max(0, ...runs(plain, 695, ACCENT, 300, 440)) >= 35, "a bar in the toolkit's own");
  assert.ok(Math.max(0, ...runs(ringed, 695, ACCENT, 300, 440)) < 30, "no bar with a ring");
});

test("a ring around the focused rail tab: outside one the accent fills, inside a stacked one", () => {
  const pal = palette(colors());
  const across = (ext?: Looks) => {
    const b = render({ palette: pal, ext, keys: SCREENS.home });
    return Math.max(...[...Array(240).keys()].map((i) => Math.max(0, ...runs(b, 400 + i, ACCENT, 150, 400))));
  };
  assert.equal(across(), 100 + 2 * 2, "the toolkit's own: 2 px");
  assert.equal(across({ flags: RING, ring: 6 }), 100 + 2 * 6);
  const stacked = render({ palette: pal, ext: { flags: RING | STACKED, ring: 4, rail_w: 244, tab_h: 124, tab_gap: 8 }, keys: SCREENS.home });
  assert.deepEqual(runs(stacked, 420, ACCENT, 180, 330).slice(0, 2), [4, 4]);
});

test("a switch is a pill of the style's colors", () => {
  const pal = palette(colors()), keys = SCREENS.sounds_switch;
  const pill = { flags: SWITCH, switch_off: SWOFF, switch_on: SWON, switch_knob: 0xffffffff };
  assert.equal(count(render({ palette: pal, keys }), SWON), 0);
  const n = count(render({ palette: pal, ext: pill, keys }), SWON);
  assert.ok(n > 1500 && n < 72 * 40, `a 72 x 40 pill less its knob: ${n}`);
  const off = render({ palette: pal, ext: pill, keys, conf: "all=0\n" });
  assert.equal(count(off, SWON), 0);
  assert.ok(count(off, SWOFF) > 1500, "an off switch's track");
  assert.equal(count(render({ palette: pal, ext: { flags: SWITCH }, keys }), SWON), 0, "without colors, the accent and the off color");
});

test("the rail and the page can be two panels with the screen between them, the rail's tabs across its panel", () => {
  const looks = { flags: RING | STACKED, ring: 4, rail_w: 244 }, panels = { ...looks, flags: looks.flags | PANELS };
  const at = alpha({ palette: palette(colors({ 8: 0xf2151718 })), ext: panels, keys: SCREENS.home });
  assert.equal(at(340 + 120, 900), 0xf2, "the rail's panel, from the card's left edge");
  assert.equal(at(340 + 244 + 8, 900), 0, "16 px of screen");
  assert.equal(at(340 + 244 + 16 + 100, 900), 0xf2, "the page's panel");
  const pal = palette(colors());
  const one = render({ palette: pal, ext: looks, keys: SCREENS.home }), two = render({ palette: pal, ext: panels, keys: SCREENS.home });
  // the page's title rule crosses its whole panel; in one card it starts at the page's text
  assert.equal(along(two, 211, LINE, 340 + 244 + 4, 1500), 340 + 244 + 16);
  assert.equal(along(one, 211, LINE, 340 + 26 + 244 + 4, 1500), 340 + 26 + 244 + 24);
  // a 1 px panel edge: the card's edge color, then the panel's own
  assert.ok(same(reader(two)(340, 900), DARK[9]) && !same(reader(two)(341, 900), DARK[9]));
  // the focused tab's ring: inside the rail's 12 px margins in one card, at the rail panel's edge in two
  assert.equal(along(one, 250, ACCENT, 340, 700), 340 + 26 + 12);
  assert.equal(along(two, 250, ACCENT, 340, 700), 340);
});

test("a centered title", () => {
  const pal = palette(colors({ 2: 0xffabcdef }));
  // the title's ink in the page's header, from the text's left edge at 690 to the page's right end at 1554
  const ink = (ext?: Looks) => {
    const b = render({ palette: pal, ext, keys: SCREENS.sounds });
    const xs = [...Array(864).keys()].map((i) => 690 + i).filter((x) => runs(b, x, 0xffabcdef, 72, 205).length);
    return [xs[0], xs.at(-1)!];
  };
  assert.ok(ink()[0] < 700, "the toolkit's: at the left");
  const [from, to] = ink({ flags: CENTER });
  assert.ok(Math.abs((from + to) / 2 - (690 + 1554) / 2) < 6, `${from} to ${to}`);
});

test("the pointer's targets are where a style draws its tabs, rows and steppers", () => {
  const looks = { flags: PANELS | RING | STACKED | STEPPER | SWITCH, ring: 4, row_h: 106, rail_w: 244, tab_h: 124, tab_gap: 8 };
  /** a mod's saved settings after these clicks */
  const saved = (id: string, keys: string) => run({ palette: palette(colors()), ext: looks, conf: "volume=50\n", keys }, "frame.ppm",
    (r) => readFileSync(join(r, "data/tinkerglass/config", `${id}.conf`), "utf8"));
  // tabs: 244 x 124 from 340,188 every 132 px. Rows: 106 px from y 221, x 626 to 1554, no gaps. Each y is
  // outside the same tab or row of the toolkit's own sizes, and x 345 is left of its tabs.
  const after = (clicks: string) => saved("sounds", `CLICK@345:430,CLICK@900:430,${clicks}`);
  const choice = (y: number) => saved("background", `CLICK@345:430,CLICK@900:225,CLICK@1523:${y}`);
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
  const pal = palette(colors({ 8: 0xf2151718, 12: 0 }), SHAPES);
  const same = (v: number): Looks => Object.fromEntries(FIELDS.map((f) => [f, v]));
  for (const looks of [{ ring: 4, row_h: 106, rail_w: 244, tab_h: 124, tab_gap: 8, font: 1 }, same(1), same(0xffffffff)])
    for (const keys of Object.values(SCREENS)) render({ palette: pal, ext: { ...looks, flags: ALL }, keys });
});
