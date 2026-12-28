// The overlay cards (display.c itself, with the UI toolkit faked): one per slot, shown at the same time, the lower
// slot on top, and only what changed copied and repainted.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdirSync, rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const DEVICE = resolve(HERE, "../../..");
const TMP = tmpDir("cards-");
const BIN = join(TMP, "cards");
before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wno-format-truncation", "-std=gnu11", "-U_FORTIFY_SOURCE", "-rdynamic", "-I", join(DEVICE, "sdk"),
    "-I", join(DEVICE, "runtime/common"), "-o", BIN, join(HERE, "cards_driver.c"), join(DEVICE, "runtime/common/tgc.c"),
    "-ldl", "-lpthread"]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

let runs = 0;
/** Run commands in a fresh core; returns each answer (the lines before its "--"). */
function run(lines: string[]): string[] {
  const dir = join(TMP, `run${runs++}`);
  mkdirSync(join(dir, "display"), { recursive: true });
  const out = execFileSync(BIN, [dir], { input: lines.join("\n") + "\n", timeout: 20000 }).toString();
  return out.split("--\n").slice(0, -1).map((b) => b.trim());
}
/** The answers of the commands that have one. */
const said = (lines: string[]) => run(lines).filter((answer) => answer !== "");

const up = (n: number, x: number, colour: string) => [`lock ${n}`, `card ${n} ${x} ${colour}`, "run"];
const ALL = "300:ff000002 200:ff000001 100:ff000000";   // bottom first: slot 0 is on top

test("three cards at once, the lower slot on top whichever came first", () => {
  assert.deepEqual(said([...up(0, 100, "ff000000"), ...up(1, 200, "ff000001"), ...up(2, 300, "ff000002"), "stack"]), [ALL]);
  assert.deepEqual(said([...up(2, 300, "ff000002"), ...up(1, 200, "ff000001"), ...up(0, 100, "ff000000"), "stack"]), [ALL]);
  assert.deepEqual(said([...up(1, 200, "ff000001"), ...up(2, 300, "ff000002"), ...up(0, 100, "ff000000"), "stack"]), [ALL]);
});

test("a card restacked above a newer one is repainted", () => {
  const painted = said([...up(0, 100, "ff000000"), "damage", ...up(1, 200, "ff000001"), "damage"]).at(-1)!.split(" ");
  assert.ok(painted.includes("100,10,104,12"), `slot 0's place among ${painted}`);
});

test("each card goes with its own writer; slot 0's view is what overlay_shown says", () => {
  assert.deepEqual(said([...up(1, 200, "ff000001"), "shown", ...up(0, 100, "ff000000"), "shown",
    "unlock 0", "run", "stack", "shown", "unlock 1", "run", "stack"]), ["0", "1", "200:ff000001", "0"]);
});

test("a menu hides every card, and they come back in their order", () => {
  assert.deepEqual(said([...up(0, 100, "ff000000"), ...up(1, 200, "ff000001"), ...up(2, 300, "ff000002"),
    "busy 1", "run", "stack", "shown", "busy 0", "run", "stack", "shown"]), ["0", ALL, "1"]);
});

test("a change repaints only itself; still pictures repaint nothing", () => {
  const r = run([...up(0, 100, "ff000000"), ...up(1, 200, "ff000001"), "damage", "run", "damage", "dot 1 200 ff0000ff", "run", "damage", "stack"]);
  assert.equal(r.at(-5), "", "nothing changed, nothing painted");
  assert.equal(r.at(-2), "201,11,202,12");
  assert.equal(r.at(-1), "200:ff0000ff 100:ff000000");
});

test("a card moved to a new file goes to its new place, still below the lower slot", () => {
  assert.deepEqual(said([...up(0, 100, "ff000000"), ...up(1, 200, "ff000001"), "card 1 250 ff000001", "run", "stack",
    "card 0 150 ff000000", "run", "stack"]), ["250:ff000001 100:ff000000", "250:ff000001 150:ff000000"]);
});

test("the core says that it shows the slots", () => {
  assert.deepEqual(said(["cards"]), ["held"]);
});
