// boot.rc repeats the contract's USB mode values; tg dev build refuses a drift.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { checkBootRc } from "../src/build.ts";

const rc = readFileSync(join(dirname(fileURLToPath(import.meta.url)), "../../../device/runtime/boot/boot.rc"), "utf8");

test("boot.rc matches contract usb.*", () => {
  assert.doesNotThrow(() => checkBootRc(rc));
});

test("a renamed function in boot.rc fails the check", () => {
  assert.throws(() => checkBootRc(rc.replaceAll("tgc1", "tgx1")), /tgc1/);
});

test("boot.rc never links our functions onto interfaces 3-7 (DJI Assistant's driver claims them)", () => {
  const links = [...rc.matchAll(/functions\/(\S+) \S+\/configs\/c\.1\/f(\d+)/g)].map(
    (m) => [m[1], Number(m[2])] as const,
  );
  const iface = new Map<string, number>(),
    counts = new Map<string, number>([
      ["mass_storage.0", 1],
      ["ffs.adb", 1],
    ]);
  let n = 0;
  for (const [fn, slot] of links.sort((a, b) => a[1] - b[1])) {
    iface.set(fn, n);
    n += counts.get(fn) ?? 1;
    void slot;
  }
  for (const fn of ["ffs.tgc0", "ffs.tgc1", "ffs.tgv"]) {
    const i = iface.get(fn);
    assert.ok(i !== undefined && (i < 3 || i > 7), `${fn} is interface ${i}`);
  }
  assert.equal(iface.get("ffs.bulk4"), 4, "DJI's DUML stays on interface 4");
});
