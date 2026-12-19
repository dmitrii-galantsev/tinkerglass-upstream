import assert from "node:assert/strict";
import { test } from "node:test";
import { ClockGoggles, utc } from "../../core/test/clock-goggles.ts";
import { clockCommand, clockJson, clockText, parseClockCommand } from "../src/clock.ts";

const flags = (o: Record<string, string | true> = {}) => new Map(Object.entries(o));
const fixed = utc(2026, 12, 16, 19, 38, 39);   // 2026-12-16 13:38:39 at GMT-6

test("tg clock parses status and set like the Clock mod's command", () => {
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
  assert.throws(() => parseClockCommand(flags(), ["ntp"]), /needs the Clock mod/);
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

test("set: --epoch with --offset reaches the goggles as one DUSS payload and cleans up", async () => {
  const g = new ClockGoggles();
  const info = await clockCommand(g, parseClockCommand(flags({ epoch: String(utc(2026, 12, 19, 12, 0, 0)), offset: "-06:00" }), ["set"]));
  assert.equal(g.sent, "ea070c1306000098fe");
  assert.equal(info.skewS, utc(2026, 12, 19, 12, 0, 0) - utc(2026, 9, 20, 12, 0, 0));
  assert.equal(info.source, "manual");
  assert.equal(g.conf, null);
  assert.equal(g.flocks, 0);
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
