import assert from "node:assert/strict";
import { test } from "node:test";
import { ClockGoggles, utc } from "../../core/test/clock-goggles.ts";
import type { Device, ShellResult } from "../../core/src/device.ts";
import { clockCommand, clockJson, clockText, parseClockCommand } from "../src/clock.ts";

const flags = (o: Record<string, string | true> = {}) => new Map(Object.entries(o));
const fixed = utc(2026, 12, 16, 19, 38, 39);   // 2026-12-16 13:38:39 at GMT-6

test("tg clock parses status, set and ntp", () => {
  assert.deepEqual(parseClockCommand(flags({ json: true }), []), { action: "status" });
  assert.deepEqual(parseClockCommand(flags(), ["status"]), { action: "status" });
  assert.deepEqual(parseClockCommand(flags(), ["set"]), { action: "set", spec: { kind: "now", offsetMinutes: undefined } });
  assert.deepEqual(parseClockCommand(flags({ now: true }), ["set"]), { action: "set", spec: { kind: "now", offsetMinutes: undefined } });
  assert.deepEqual(parseClockCommand(flags(), ["set", "now"]), { action: "set", spec: { kind: "now", offsetMinutes: undefined } });
  assert.deepEqual(parseClockCommand(flags({ epoch: String(fixed), offset: "-06:00" }), ["set"]),
    { action: "set", spec: { kind: "epoch", value: fixed, offsetMinutes: -360 } });
  assert.deepEqual(parseClockCommand(flags({ utc: "2026-12-16T19:38:39Z" }), ["set"]),
    { action: "set", spec: { kind: "utc", value: fixed, offsetMinutes: undefined } });
  assert.deepEqual(parseClockCommand(flags({ local: "2026-12-16 13:38:39" }), ["set"]),
    { action: "set", spec: { kind: "local", value: "2026-12-16 13:38:39", offsetMinutes: undefined } });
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
    () => parseClockCommand(flags({ utc: "not a date" }), ["set"]),
    () => parseClockCommand(flags(), ["sync"]),
  ]) assert.throws(bad);
  assert.deepEqual(parseClockCommand(flags(), ["ntp"]), { action: "ntp" });
});

test("answers format to the mod's text and JSON fields", () => {
  const set = { action: "set", epoch: fixed, offsetMinutes: -360, source: "manual", previousEpoch: fixed - 10, skewS: 10 } as const;
  assert.match(clockText(set), /^clock set to Wed 2026-12-16 13:38:39 GMT-6 \(UTC 2026-12-16 19:38:39; moved \+10 s\)/);
  assert.deepEqual(clockJson(set), {
    ok: true, action: "set", epoch: fixed, offset_minutes: -360, offset: "-06:00", timezone: "GMT-6", weekday: "Wed",
    local: "2026-12-16 13:38:39", utc: "2026-12-16 19:38:39", source: "manual", previous_epoch: fixed - 10, skew_s: 10,
  });
  const status = clockJson({ action: "status", epoch: fixed, offsetMinutes: -360 });
  assert.equal(status.ok, true);
  assert.equal(status.local, "2026-12-16 13:38:39");
  assert.equal(status.offset, "-06:00");
});

test("status shows the goggles' time against this computer's", async () => {
  const g = new ClockGoggles();   // 2026-09-20, UTC
  const info = await clockCommand(g, { action: "status" });
  assert.equal(info.epoch, utc(2026, 9, 20, 12, 0, 0));
  assert.ok(info.driftS! < -80 * 86400, "far behind the host");
  assert.match(clockText(info), /difference: goggles \d+ d .* behind/);
  assert.equal(clockJson(info).drift_s, info.driftS);
});

test("set: --epoch with --offset reaches the goggles as one DUSS payload, DJI's files untouched", async () => {
  const g = new ClockGoggles();
  const info = await clockCommand(g, parseClockCommand(flags({ epoch: String(utc(2026, 12, 19, 12, 0, 0)), offset: "-06:00" }), ["set"]));
  assert.equal(g.sent, "ea070c1306000098fe");
  assert.equal(info.skewS, utc(2026, 12, 19, 12, 0, 0) - utc(2026, 9, 20, 12, 0, 0));
  assert.equal(info.source, "manual");
  assert.equal(g.conf, null);
  assert.equal(g.djiWrites, 0);
  assert.equal(g.flock, false);
});

test("set: without a time the payload is this computer's time when the call starts", async () => {
  const g = new ClockGoggles();
  const t0 = Date.now() / 1000;
  const info = await clockCommand(g, parseClockCommand(flags({ offset: "+00:00" }), ["set"]));
  assert.ok(info.epoch >= Math.floor(t0) && info.epoch <= Date.now() / 1000 + 1, `${info.epoch} vs ${t0}`);
});

/** Goggles with the Network mod at `version`: a launch of Sync clock writes `answer(id)` to its own result file. */
class NtpGoggles implements Device {
  readonly label = "fake";
  readonly commands: string[] = [];
  launched: string | null = null;
  constructor(private version: string | null, private answer: (id: string) => string) {}
  /** what the control link's status lists */
  readonly opts = { mods: async () => (this.version ? [{ id: "network", version: this.version }] : []), pollMs: 1 };
  async sh(cmd: string): Promise<ShellResult> {
    this.commands.push(cmd);
    if (cmd.startsWith("date +%s")) return { out: `${utc(2026, 9, 20, 12, 0, 0)}\n-0600\n\n`, code: 0 };
    const launch = /^printf '%s\\n' '([^']*)' > /.exec(cmd);
    if (launch) { this.launched = launch[1]; return { out: "", code: 0 }; }
    if (cmd.startsWith("[ -e ")) return { out: "", code: 1 };
    const read = /^cat '([^']*)'/.exec(cmd);
    if (read && this.launched) {
      const id = /--id=(\S+)/.exec(this.launched)![1];
      if (read[1].endsWith(`/network/clock-${id}`)) return { out: this.answer(id), code: 0 };
    }
    return { out: "", code: 1 };
  }
  async push(): Promise<void> {}
  async pull(): Promise<Uint8Array> { return new Uint8Array(); }
}

test("ntp starts the Network mod's Sync clock with an id of its own and reads that answer", async () => {
  const synced = utc(2026, 12, 19, 18, 0, 0);
  const g = new NtpGoggles("0.5.12", (id) => `id=${id}\nok=1\nepoch=${synced}\noffset_minutes=-360\nserver=pool.ntp.org\nauto=0\nerror=\n`);
  const info = await clockCommand(g, parseClockCommand(flags(), ["ntp"]), undefined, g.opts);
  assert.match(g.launched!, /^network\.1 --id=host-[0-9a-z]+-[0-9a-z]+$/);
  assert.deepEqual([info.action, info.epoch, info.offsetMinutes, info.source], ["ntp", synced, -360, "pool.ntp.org"]);
  assert.match(clockText(info), /^clock synced from pool\.ntp\.org to Sat 2026-12-19 12:00:00 GMT-6 .* by the Network mod/);
  assert.ok(g.commands.some((c) => /^cat '.*\/network\/clock-host-[^']*' 2>\/dev\/null && rm -f /.test(c)), "the answer is removed once read");
  const failed = new NtpGoggles("0.5.12", (id) => `id=${id}\nok=0\nepoch=0\noffset_minutes=-360\nserver=x\nauto=0\nerror=no NTP reply from x within 4 s\n`);
  await assert.rejects(clockCommand(failed, { action: "ntp" }, undefined, failed.opts), /^Error: Sync clock: no NTP reply from x within 4 s$/);
  const silent = new NtpGoggles("0.5.12", () => "");
  await assert.rejects(clockCommand(silent, { action: "ntp" }, undefined, { ...silent.opts, timeoutS: 0.05 }), /no result within 0.05 s/);
});

test("ntp needs the Network mod 0.5.12 or later and starts nothing without it", async () => {
  for (const [version, why] of [[null, /Network mod's Sync clock \(network 0\.5\.12 or later\)/], ["0.5.11", /Network 0\.5\.11 has no Sync clock/]] as const) {
    const g = new NtpGoggles(version, () => "");
    await assert.rejects(clockCommand(g, { action: "ntp" }, undefined, g.opts), why);
    assert.equal(g.launched, null);
  }
  assert.throws(() => parseClockCommand(flags(), ["ntp", "now"]), /unexpected argument after ntp/);
});

test("set --local without --offset uses the goggles' own zone; a bad request never touches them", async () => {
  const g = new ClockGoggles();
  await clockCommand(g, parseClockCommand(flags({ local: "2026-12-19 06:00:00" }), ["set"]));
  // the fake reports +0000: local 06:00 is 06:00 UTC
  assert.equal(g.sent, "ea070c130600000000");
  const h = new ClockGoggles();
  await assert.rejects(clockCommand(h, parseClockCommand(flags({ epoch: String(utc(2100, 1, 1, 0, 0, 0)) }), ["set"])), /year must be/);
  assert.equal(h.sent, null);
  assert.ok(!h.commands.some((c) => c.includes("duss_shell")));
});
