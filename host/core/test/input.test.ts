import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { device } from "../src/contract.ts";
import { keysScript, pressKeys, type KeyName } from "../src/input.ts";
import { tmpDir } from "../../leftovers.ts";
import type { Device } from "../src/device.ts";

const EV = 24;
const decode = (b: Buffer) => Array.from({ length: b.length / EV }, (_, i) =>
  [b.readUInt16LE(i * EV + 16), b.readUInt16LE(i * EV + 18), b.readInt32LE(i * EV + 20)]);

function run(keys: KeyName[], opts: { holdMs?: number; gapMs?: number } = {}) {
  const dir = tmpDir("tg-input-");
  for (const dev of ["event0", "event3"]) writeFileSync(join(dir, dev), "");
  const t0 = Date.now();
  const r = spawnSync("sh", ["-c", keysScript(keys, { ...opts, inputDir: dir })], { encoding: "utf8" });
  assert.equal(r.status, 0, r.stderr);
  return { ms: Date.now() - t0, read: (dev: string) => decode(readFileSync(join(dir, dev))) };
}

test("tg dev key: every press is key down, SYN, key up, SYN, written in one process to its own device", () => {
  const { read } = run(["BACK", "DOWN", "OK"], { holdMs: 20, gapMs: 0 });
  const { BACK, DOWN, OK } = device.keys;
  assert.deepEqual(read(BACK.dev), [
    [BACK.type, BACK.code, 1], [0, 0, 0], [BACK.type, BACK.code, 0], [0, 0, 0],
    [OK.type, OK.code, 1], [0, 0, 0], [OK.type, OK.code, 0], [0, 0, 0],
  ]);
  assert.deepEqual(read(DOWN.dev), [[DOWN.type, DOWN.code, 1], [0, 0, 0], [DOWN.type, DOWN.code, 0], [0, 0, 0]]);
});

test("tg dev key: the gap between presses is the requested sleep, with no sendevent process in it", () => {
  const script = keysScript(["BACK", "BACK"], { holdMs: 100, gapMs: 150 });
  assert.doesNotMatch(script, /sendevent/);
  assert.equal(script.split("\n").filter((l) => l.startsWith("sleep")).join(" "), "sleep 0.100 sleep 0.150 sleep 0.100");
  const { ms } = run(["BACK", "BACK"], { holdMs: 100, gapMs: 150 });
  assert.ok(ms >= 340 && ms < 900, `${ms} ms`);
});

test("pressKeys sends one shell command for any number of keys", async () => {
  const commands: string[] = [];
  const dev = { label: "stub", sh: async (c: string) => { commands.push(c); return { out: "", code: 0 }; } } as unknown as Device;
  await pressKeys(dev, [], {});
  assert.equal(commands.length, 0);
  await pressKeys(dev, ["BACK", "BACK", "OK"], { holdMs: 20, gapMs: 20, oneProcess: true });
  assert.equal(commands.length, 1);
  assert.doesNotMatch(commands[0], /sendevent/);
  // the web remote and a plain tg dev key keep the sendevent path validated on hardware
  await pressKeys(dev, ["OK"]);
  assert.match(commands[1], /sendevent/);
});
