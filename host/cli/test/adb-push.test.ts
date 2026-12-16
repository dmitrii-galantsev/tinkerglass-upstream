import assert from "node:assert/strict";
import { chmodSync, mkdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { tmpDir } from "../../leftovers.ts";

// adb as far as pushMany uses it: `push SRC... DIR/` copies into DIR, `shell CMD` runs CMD here
const FAKE_ADB = `#!/bin/sh
echo "$*" >> "$ADB_LOG"
[ "$1" = -s ] && shift 2
cmd=$1; shift
case $cmd in
  push)
    for dest; do :; done
    while [ $# -gt 1 ]; do cp "$1" "$dest" || exit 1; shift; done ;;
  shell) sh -c "$1" ;;
  *) exit 1 ;;
esac
`;

test("pushMany: one adb push per directory, files and modes as single pushes leave them", { skip: process.platform === "win32" }, async () => {
  const dir = tmpDir("tg-adb-");
  const prev = { ADB: process.env.ADB, ADB_LOG: process.env.ADB_LOG };
  try {
    const adb = join(dir, "adb"), log = join(dir, "log"), dev = join(dir, "dev");
    writeFileSync(adb, FAKE_ADB);
    chmodSync(adb, 0o755);
    writeFileSync(log, "");
    process.env.ADB = adb;
    process.env.ADB_LOG = log;
    for (const d of ["files/bin", "files/mods/a", "files/mods/b"]) mkdirSync(join(dev, d), { recursive: true });
    const { AdbDevice } = await import("../src/adb.ts") as typeof import("../src/adb.ts");
    const files = [
      { path: `${dev}/files/bin/tgd`, data: new TextEncoder().encode("tgd"), mode: 0o755 },
      { path: `${dev}/files/mods/a/a.so`, data: new TextEncoder().encode("a"), mode: 0o644 },
      { path: `${dev}/files/mods/a/a it's.png`, data: new TextEncoder().encode("png"), mode: 0o644 },
      { path: `${dev}/files/mods/b/a.so`, data: new TextEncoder().encode("b"), mode: 0o600 },
      { path: `${dev}/index`, data: new TextEncoder().encode("index"), mode: 0o644 },
    ];
    await new AdbDevice("S").pushMany(files);
    for (const f of files) {
      assert.equal(readFileSync(f.path, "utf8"), new TextDecoder().decode(f.data), f.path);
      assert.equal(statSync(f.path).mode & 0o777, f.mode, f.path);
    }
    const calls = readFileSync(log, "utf8").trim().split("\n");
    assert.equal(calls.filter((c) => c.startsWith("-s S push ")).length, 4, "one push for each of the four directories");
    assert.equal(calls.filter((c) => c.startsWith("-s S shell ")).length, 1, "the modes in one shell");
  } finally {
    for (const [k, v] of Object.entries(prev)) if (v === undefined) delete process.env[k]; else process.env[k] = v;
    rmSync(dir, { recursive: true, force: true });
  }
});
