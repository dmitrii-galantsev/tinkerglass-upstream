import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { exec, limiter, ObjCache, parseDepfile } from "../src/objcache.ts";
import { tmpDir } from "../../leftovers.ts";

function hostCc(): string | null {
  for (const cc of ["cc", "gcc", "clang"]) {
    try {
      execFileSync(cc, ["--version"], { stdio: "ignore" });
      return cc;
    } catch { /* next */ }
  }
  return null;
}
const cc = process.platform === "win32" ? null : hostCc();

test("depfile parsing joins continuations and keeps escaped spaces", () => {
  assert.deepEqual(parseDepfile("out/a.o: a.c \\\n  inc/a\\ b.h /x/y.h\n"), ["a.c", "inc/a b.h", "/x/y.h"]);
  assert.deepEqual(parseDepfile("C:/o.o: C:/s.c\n"), ["C:/s.c"]);
});

test("the limiter never runs more than n at once", async () => {
  const run = limiter(2);
  let active = 0, peak = 0;
  await Promise.all(Array.from({ length: 6 }, () => run(async () => {
    peak = Math.max(peak, ++active);
    await new Promise((r) => setImmediate(r));
    active--;
  })));
  assert.equal(peak, 2);
});

test("a cached object is reused until a header it included changes", { skip: !cc && "no host C compiler" }, async () => {
  const dir = tmpDir("tg-objcache-");
  try {
    writeFileSync(join(dir, "v.h"), "#define V 1\n");
    writeFileSync(join(dir, "m.c"), '#include "v.h"\nint main(void) { return V; }\n');
    const exe = join(dir, "m");
    const once = async () => {
      const c = new ObjCache(join(dir, "cache"), { cc: cc! });
      const o = await c.object(join(dir, "m.c"), ["-O1"]);
      await exec(cc!, ["-o", exe, o]);
      let code = 0;
      try { execFileSync(exe); } catch (e) { code = (e as { status: number }).status; }
      return { code, ...c.stats };
    };
    assert.deepEqual(await once(), { code: 1, hits: 0, misses: 1 });
    assert.deepEqual(await once(), { code: 1, hits: 1, misses: 0 });
    writeFileSync(join(dir, "v.h"), "#define V 2\n");
    assert.deepEqual(await once(), { code: 2, hits: 0, misses: 1 });
    const c = new ObjCache(join(dir, "cache"), { cc: cc! });
    await c.object(join(dir, "m.c"), ["-O2"]);
    assert.equal(c.stats.misses, 1, "other flags are another object");
    assert.match(readFileSync(join(dir, "m.c"), "utf8"), /V/);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test("a compile error is reported and leaves nothing cached", { skip: !cc && "no host C compiler" }, async () => {
  const dir = tmpDir("tg-objcache-");
  try {
    writeFileSync(join(dir, "bad.c"), "int main(void) { return nope; }\n");
    const c = new ObjCache(join(dir, "cache"), { cc: cc! });
    await assert.rejects(c.object(join(dir, "bad.c"), []), /nope/);
    writeFileSync(join(dir, "bad.c"), "int main(void) { return 0; }\n");
    const d = new ObjCache(join(dir, "cache"), { cc: cc! });
    await d.object(join(dir, "bad.c"), []);
    assert.equal(d.stats.misses, 1);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
