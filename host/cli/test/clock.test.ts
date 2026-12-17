import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { test } from "node:test";
import { parseRc, wrapRc, type Device } from "../../core/src/device.ts";
import {
  clockCommand, clockInfo, clockJson, clockText, parseClockCommand
} from "../src/clock.ts";

const flags = (o: Record<string, string | true> = {}) => new Map(Object.entries(o));

test("tg clock parses status, set and ntp flags", () => {
  assert.deepEqual(parseClockCommand(flags({ json: true }), []), { action: "status" });
  assert.deepEqual(parseClockCommand(flags(), ["status"]), { action: "status" });
  assert.deepEqual(parseClockCommand(flags(), ["set"]), { action: "set", spec: { kind: "now", offsetMinutes: undefined } });
  assert.deepEqual(parseClockCommand(flags(), ["set", "now"]), { action: "set", spec: { kind: "now", offsetMinutes: undefined } });
  assert.deepEqual(parseClockCommand(flags({ epoch: "1797449919", offset: "-06:00" }), ["set"]),
    { action: "set", spec: { kind: "epoch", value: 1797449919, offsetMinutes: -360 } });
  assert.deepEqual(parseClockCommand(flags({ utc: "2026-12-16T19:38:39Z" }), ["set"]),
    { action: "set", spec: { kind: "utc", value: 1797449919, offsetMinutes: undefined } });
  assert.deepEqual(parseClockCommand(flags({ local: "2026-12-16 13:38:39" }), ["set"]),
    { action: "set", spec: { kind: "local", value: "2026-12-16 13:38:39", offsetMinutes: undefined } });
  assert.deepEqual(parseClockCommand(flags({ server: "192.168.1.1:12345", offset: "+05:30" }), ["ntp"]),
    { action: "ntp", spec: { server: "192.168.1.1:12345", offsetMinutes: 330 } });
  for (const bad of [
    () => parseClockCommand(flags({ mode: "join" }), []),
    () => parseClockCommand(flags(), ["status", "extra"]),
    () => parseClockCommand(flags({ epoch: "1", utc: "2026-01-01T00:00:00Z" }), ["set"]),
    () => parseClockCommand(flags({ now: "yes" }), ["set"]),
    () => parseClockCommand(flags({ epoch: "-1" }), ["set"]),
    () => parseClockCommand(flags({ offset: true }), ["set"]),
    () => parseClockCommand(flags({ offset: "nope" }), ["set"]),
    () => parseClockCommand(flags({ local: "2026-12-16" }), ["set"]),
    () => parseClockCommand(flags({ local: "2026-02-30 10:00" }), ["set"]),
    () => parseClockCommand(flags({ local: "2026-12-16 25:00" }), ["set"]),
    () => parseClockCommand(flags({ utc: "not a date" }), ["set"]),
    () => parseClockCommand(flags({ server: "bad host" }), ["ntp"]),
    () => parseClockCommand(flags(), ["sync"]),
  ]) assert.throws(bad);
});

test("clock answers format to text and JSON", () => {
  const info = clockInfo({ ok: "1", action: "set", epoch: "1797449919", offset_minutes: "-360", previous_epoch: "1797449909", source: "manual" });
  assert.equal(info.skewS, 10);
  assert.match(clockText(info), /^clock set to Wed 2026-12-16 13:38:39 GMT-6 \(UTC 2026-12-16 19:38:39; moved \+10 s\)$/);
  const status = clockJson(clockInfo({ ok: "1", action: "status", epoch: "1797449919", offset_minutes: "-360", ntp_server: "pool.ntp.org" }));
  assert.equal(status.ok, true);
  assert.equal(status.local, "2026-12-16 13:38:39");
  assert.equal(status.utc, "2026-12-16 19:38:39");
  assert.equal(status.offset, "-06:00");
  assert.equal(status.ntp_server, "pool.ntp.org");
  const ntp = clockText(clockInfo({ ok: "1", action: "ntp", epoch: "1797449919", offset_minutes: "0", server: "192.168.1.1", rtt_ms: "12", stratum: "2" }));
  assert.match(ntp, /^clock synced over NTP from 192\.168\.1\.1 to Wed 2026-12-16 19:38:39 GMT\+0 \(UTC 2026-12-16 19:38:39; 12 ms, stratum 2\)$/);
  assert.throws(() => clockInfo({ ok: "0", error: "nope" }), /nope/);
});

test("tg clock runs the mod's binary with its env and resolves local time from the goggles offset", async () => {
  const calls: string[] = [];
  const dev: Device = {
    label: "fake",
    sh: async (cmd) => {
      calls.push(cmd);
      if (cmd.includes("'status'")) return { out: "state=done\naction=status\nok=1\nepoch=1797449919\noffset_minutes=-360\nntp_server=pool.ntp.org\n", code: 0 };
      if (cmd.includes("'ntp'")) return { out: "state=done\naction=ntp\nok=1\nepoch=1797449919\noffset_minutes=-360\nserver=192.168.1.1\n", code: 0 };
      return { out: "state=done\naction=set\nok=1\nepoch=1797449919\noffset_minutes=-360\nsource=manual\n", code: 0 };
    },
    push: async () => {},
    pull: async () => new Uint8Array(),
  };
  const set = await clockCommand(dev, parseClockCommand(flags({ local: "2026-12-16 13:38:39" }), ["set"]));
  assert.equal(calls.length, 2);
  assert.match(calls[0], /mods\/clock\/bin\/clock' 'status'/);
  assert.match(calls[1], /TG_RUN_DIR='\/data\/tinkerglass\/run\/clock'/);
  assert.match(calls[1], /TG_CONFIG_FILE='\/data\/tinkerglass\/config\/clock\.conf'/);
  assert.match(calls[1], /'set' '--epoch=1797449919'/);
  assert.equal(set.epoch, 1797449919);
  const direct = await clockCommand(dev, parseClockCommand(flags({ local: "2026-12-16 13:38:39", offset: "-06:00" }), ["set"]));
  assert.equal(direct.action, "set");
  assert.equal(calls.length, 3);
  assert.match(calls[2], /'set' '--epoch=1797449919' '--offset=-360'/);
  const ntp = await clockCommand(dev, parseClockCommand(flags({ server: "192.168.1.1" }), ["ntp"]));
  assert.equal(ntp.server, "192.168.1.1");
  assert.match(calls[3], /'ntp' '--server=192\.168\.1\.1'/);
  const failed: Device = { ...dev, sh: async () => ({ out: "action=set\nok=0\nerror=the goggles refused\n", code: 1 }) };
  await assert.rejects(() => clockCommand(failed, parseClockCommand(flags({ epoch: "1" }), ["set"])), /the goggles refused/);
  const missing: Device = { ...dev, sh: async () => ({ out: "the tinkerglass on the goggles has no clock mod: install a build with it\n", code: 127 }) };
  await assert.rejects(() => clockCommand(missing, { action: "status" }), /no clock mod/);
});

test("the missing-clock check keeps the shell's exit code marker", { skip: process.platform === "win32" }, async () => {
  const dev: Device = {
    label: "shell",
    sh: async (cmd) => {
      const r = spawnSync("sh", ["-c", wrapRc(cmd)], { encoding: "utf8" });
      assert.equal(r.status, 0, r.stderr);
      const parsed = parseRc(r.stdout);
      assert.equal(parsed.code, 127);
      return parsed;
    },
    push: async () => {},
    pull: async () => new Uint8Array(),
  };
  await assert.rejects(() => clockCommand(dev, { action: "status" }), /no clock mod/);
});
