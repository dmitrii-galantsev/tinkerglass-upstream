import assert from "node:assert/strict";
import { afterEach, test } from "node:test";
import { clockPayload, describeTime, formatLocal, formatOffset, hostOffsetMinutes, parseDussOutput, parseLocal, parseOffset, parseUtc, readClock, setClock } from "../src/clock.ts";
import clockContract from "../../../contract/clock.json" with { type: "json" };
import { ClockGoggles, utc } from "./clock-goggles.ts";

const C = clockContract.clock;
const hex = (b: Uint8Array) => [...b].map((x) => x.toString(16).padStart(2, "0")).join("");

const tz = process.env.TZ;
afterEach(() => { if (tz === undefined) delete process.env.TZ; else process.env.TZ = tz; });

test("payload: local time, then the offset as int16 LE minutes east", () => {
  // the vector from the recipe: 2026-12-16 13:38:39 at GMT-6
  assert.equal(hex(clockPayload(utc(2026, 12, 16, 19, 38, 39), -360)), "ea070c100d262798fe");
  assert.equal(hex(clockPayload(utc(2026, 12, 19, 12, 0, 0), 0)), "ea070c130c00000000");
  // east of UTC crosses midnight and the year; a half-hour zone
  assert.equal(hex(clockPayload(utc(2026, 12, 31, 20, 0, 5), 330)), "eb070101011e054a01");
  // the extreme offset goes back across a day boundary
  assert.equal(hex(clockPayload(utc(2026, 6, 1, 0, 0, 0), -840)), "ea07051f0a0000b8fc");
  assert.throws(() => clockPayload(utc(2026, 6, 1, 0, 0, 0), 841), /bad UTC offset/);
  assert.throws(() => clockPayload(utc(2026, 6, 1, 0, 0, 0), -841), /bad UTC offset/);
  assert.throws(() => clockPayload(utc(2026, 6, 1, 0, 0, 0), 1.5), /bad UTC offset/);
  assert.throws(() => clockPayload(utc(2100, 1, 1, 0, 0, 0), 0), /year must be/);
  assert.throws(() => clockPayload(-1, 0), /non-negative/);
});

test("the host's offset follows DST", () => {
  process.env.TZ = "America/Chicago";
  assert.equal(hostOffsetMinutes(utc(2026, 1, 15, 12, 0, 0)), -360);
  assert.equal(hostOffsetMinutes(utc(2026, 7, 15, 12, 0, 0)), -300);
  // either side of the spring-forward instant, 2026-03-08 08:00 UTC
  assert.equal(hostOffsetMinutes(utc(2026, 3, 8, 7, 59, 59)), -360);
  assert.equal(hostOffsetMinutes(utc(2026, 3, 8, 8, 0, 0)), -300);
  const summer = utc(2026, 7, 15, 17, 30, 0);
  assert.equal(hex(clockPayload(summer, hostOffsetMinutes(summer))), "ea07070f0c1e00d4fe");
  const winter = utc(2026, 12, 15, 17, 30, 0);
  assert.equal(hex(clockPayload(winter, hostOffsetMinutes(winter))), "ea070c0f0b1e0098fe");
  process.env.TZ = "Asia/Kolkata";
  assert.equal(hostOffsetMinutes(utc(2026, 7, 15, 12, 0, 0)), 330);
});

test("offset text, formatting and the date forms, as the Clock mod reads them", () => {
  assert.equal(parseOffset("-06:00"), -360);
  assert.equal(parseOffset("+05:30"), 330);
  assert.equal(parseOffset("-0600"), -360);
  assert.equal(parseOffset("GMT-6"), -360);
  assert.equal(parseOffset("UTC"), 0);
  assert.equal(parseOffset("-0:30"), -30);
  for (const bad of ["+15:00", "six", "-360", "", "+05:60"]) assert.equal(parseOffset(bad), null, bad);
  assert.equal(formatOffset(-360), "-06:00");
  assert.equal(formatOffset(330), "+05:30");
  const t = utc(2026, 12, 16, 19, 38, 39);
  assert.equal(formatLocal(t, -360), "2026-12-16 13:38:39");
  assert.equal(describeTime(t, -360), "Wed 2026-12-16 13:38:39 GMT-6");
  assert.equal(describeTime(t, 330), "Thu 2026-12-17 01:08:39 GMT+5:30");
  assert.equal(parseUtc("2026-12-16T19:38:39Z"), t);
  assert.equal(parseUtc("2026-12-16 13:38:39-06:00"), t);
  assert.equal(parseUtc("2026-12-16T19:38"), t - 39);
  assert.equal(parseLocal("2026-12-16 13:38:39", -360), t);
  assert.equal(parseLocal("2026-12-16 13:38:39Z", -360), null);
  assert.equal(parseLocal("2026-02-30 10:00", 0), null);
  assert.equal(parseLocal("2026-12-16 25:00", 0), null);
});

test("duss_shell's answer", () => {
  parseDussOutput("failed count: 0/1\nresp_len 1\nresp_data: 00\n");
  assert.throws(() => parseDussOutput("send failed -1007\nfailed count: 1/1"), /-1007/);
  assert.throws(() => parseDussOutput("failed count: 0/1\nresp_len 1\nresp_data: 01\n"), /result 1/);
  assert.throws(() => parseDussOutput("failed count: 0/1\nresp_len 3\nresp_data: 00 00 00\n"), /3 bytes/);
});

const target = utc(2026, 12, 19, 12, 0, 0);
const fast = { confirmPollMs: 1, confirmS: 0.05 };

const cleaned = (g: ClockGoggles) => {
  assert.equal(g.conf, null, "duss_shell.conf is gone");
  assert.equal(g.flocks, 0, "flock files are gone");
};

test("set: routes through the agent host, sends the payload, confirms the RTC write and cleans up", async () => {
  const g = new ClockGoggles();
  const r = await setClock(g, target, -360, fast);
  assert.equal(r.payload, "ea070c1306000098fe");
  assert.equal(g.sent, "ea070c1306000098fe");
  const config = g.commands.find((c) => c.includes(" config "))!;
  assert.match(config, new RegExp(`config ${C.config_id} ${C.config_mid} ${C.route_host} ${C.self_service} ${C.self_role}$`));
  const send = g.commands.find((c) => c.includes(" msg_send "))!;
  assert.match(send, new RegExp(`msg_send host_id=${C.target_host} cmd_set=${C.cmd_set} cmd_id=${C.cmd_id} data=0x`));
  assert.ok(!config.includes(C.target_host), "the temporary config never targets dji_sys itself");
  assert.equal(r.after.epoch, target);
  cleaned(g);
});

test("set: every failure still removes the temporary config and the flock files", async () => {
  const cases: [string, (g: ClockGoggles) => void, RegExp][] = [
    ["config refused", (g) => { g.configFails = true; }, /cannot configure duss_shell/],
    ["unroutable", (g) => { g.sendOut = "-1007\nfailed count: 1/1\n"; }, /-1007/],
    ["non-zero result", (g) => { g.sendOut = "failed count: 0/1\nresp_len 1\nresp_data: 02\n"; }, /result 2/],
    ["no RTC write in logcat", (g) => { g.writesRtc = false; }, /no "TIME_SYNC: sync time to GFSK success"/],
  ];
  for (const [name, arrange, error] of cases) {
    const g = new ClockGoggles();
    arrange(g);
    await assert.rejects(setClock(g, target, -360, fast), error, name);
    cleaned(g);
  }
});

test("set: a stopped GFSK agent is named, and cleanup still runs", async () => {
  const g = new ClockGoggles();
  g.sendCode = 160;
  g.sendOut = "connector execute fail, ret=duss host no response\n";
  await assert.rejects(setClock(g, target, -360, fast), /GFSK agent \(0x0e03\) is not running.*Analog.*Power-cycle.*within 60 s.*or leave Analog/);
  cleaned(g);
});

test("set: \"now\" is read after duss_shell's setup, right before the call is sent", async () => {
  const g = new ClockGoggles();
  const calls: string[] = [];
  const r = await setClock(g, () => {
    const configured = g.commands.some((c) => c.includes(" config "));
    calls.push(configured ? "after-config" : "before-config");
    return configured ? target + 3 : target;
  }, -360, fast);
  assert.equal(calls.at(-1), "after-config");
  assert.equal(r.epoch, target + 3);
  assert.equal(r.payload, "ea070c1306000398fe", "the payload carries the second read after the config step");
  assert.equal(g.epoch, target + 3);
});

test("set: a bad time or offset is refused before the goggles are touched", async () => {
  const g = new ClockGoggles();
  await assert.rejects(setClock(g, target, 900, fast), /bad UTC offset/);
  assert.deepEqual(g.commands, []);
});

test("set: a duss_shell.conf the goggles already had comes back", async () => {
  const g = new ClockGoggles();
  g.conf = "stock";
  await setClock(g, target, 0, fast);
  assert.equal(g.conf, "stock");
  assert.equal(g.saved, null);
});

test("set: a clock that did not move is an error, not a success", async () => {
  const g = new ClockGoggles();
  const sh = g.sh.bind(g);
  g.sh = async (cmd) => { const r = await sh(cmd); if (cmd.includes(" msg_send ")) g.epoch = utc(2026, 9, 20, 12, 0, 0); return r; };
  await assert.rejects(setClock(g, target, 0, fast), /goggles read/);
  cleaned(g);
});

test("read: the goggles' time, offset and timezone", async () => {
  const g = new ClockGoggles();
  assert.deepEqual(await readClock(g), { epoch: utc(2026, 9, 20, 12, 0, 0), offsetMinutes: 0, timezone: "UTC" });
});
