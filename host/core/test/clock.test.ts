import assert from "node:assert/strict";
import { afterEach, test } from "node:test";
import { clockPayload, formatLocal, formatOffset, hostOffsetMinutes, parseDussOutput, parseOffset, readClock, setClock } from "../src/clock.ts";
import { device } from "../src/contract.ts";
import type { Device, ShellResult } from "../src/device.ts";

const C = device.clock;
const hex = (b: Uint8Array) => [...b].map((x) => x.toString(16).padStart(2, "0")).join("");
const utc = (y: number, mo: number, d: number, h: number, mi: number, s: number) => Date.UTC(y, mo - 1, d, h, mi, s) / 1000;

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
  assert.throws(() => clockPayload(utc(2100, 1, 1, 0, 0, 0), 0), /year 2100/);
  assert.throws(() => clockPayload(-1, 0), /bad time/);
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

test("offset text and formatting", () => {
  assert.equal(parseOffset("-06:00"), -360);
  assert.equal(parseOffset("+05:30"), 330);
  assert.equal(parseOffset("-0:30"), -30);
  assert.throws(() => parseOffset("-1000"), /bad UTC offset/);
  assert.equal(parseOffset("-360"), -360);
  assert.throws(() => parseOffset("+15:00"), /bad UTC offset/);
  assert.throws(() => parseOffset("six"), /bad UTC offset/);
  assert.equal(formatOffset(-360), "-06:00");
  assert.equal(formatOffset(330), "+05:30");
  assert.equal(formatLocal(utc(2026, 12, 16, 19, 38, 39), -360), "2026-12-16 13:38:39");
});

test("duss_shell's answer", () => {
  parseDussOutput("failed count: 0/1\nresp_len 1\nresp_data: 00\n");
  assert.throws(() => parseDussOutput("send failed -1007\nfailed count: 1/1"), /-1007/);
  assert.throws(() => parseDussOutput("failed count: 0/1\nresp_len 1\nresp_data: 01\n"), /result 1/);
  assert.throws(() => parseDussOutput("failed count: 0/1\nresp_len 3\nresp_data: 00 00 00\n"), /3 bytes/);
});

const OK_OUT = "failed count: 0/1\nresp_len 1\nresp_data: 00\n";

/** A goggles whose shell understands the commands setClock sends. */
class ClockGoggles implements Device {
  readonly label = "fake";
  readonly commands: string[] = [];
  epoch = utc(2026, 9, 20, 12, 0, 0);
  /** the config duss_shell reads; null: none */
  conf: string | null = null;
  saved: string | null = null;
  flocks = 0;
  log: string[] = ["01-01 00:00:01.000 I/X: unrelated", "09-20 12:00:00.000 I/TIME_SYNC: TIME_SYNC: sync time to GFSK success"];
  configFails = false;
  sendOut = OK_OUT;
  /** what the call does to the RTC log and clock when it succeeds */
  writesRtc = true;
  sent: string | null = null;

  async sh(cmd: string): Promise<ShellResult> {
    this.commands.push(cmd);
    if (cmd.startsWith("date +%s")) return { out: `${this.epoch}\n+0000\nUTC\n`, code: 0 };
    if (cmd.startsWith("logcat")) return { out: `${this.log.filter((l) => l.includes(C.sync_log)).at(-1) ?? ""}\n`, code: 0 };
    if (cmd.startsWith("if [ -e") && cmd.includes(" cp -p ")) {
      if (this.conf !== null) this.saved = this.conf;
      return { out: "", code: 0 };
    }
    if (cmd.includes(" config ")) {
      if (this.configFails) return { out: "duss_shell: cannot open\n", code: 1 };
      this.conf = "temporary";
      this.flocks++;
      return { out: "", code: 0 };
    }
    if (cmd.includes(" msg_send ")) {
      this.sent = /data=0x([0-9a-f]+)/.exec(cmd)![1];
      this.flocks++;
      if (this.sendOut === OK_OUT && this.writesRtc) {
        this.log.push(`12-19 12:00:00.${this.log.length} I/TIME_SYNC: ${C.sync_log}`);
        this.epoch = utc(2026, 12, 19, 12, 0, 0);
      }
      return { out: this.sendOut, code: 0 };
    }
    if (cmd.startsWith("rm -f")) {
      this.conf = null;
      this.flocks = 0;
      if (this.saved !== null) { this.conf = this.saved; this.saved = null; }
      return { out: "", code: 0 };
    }
    return { out: "", code: 127 };
  }
  async push(): Promise<void> {}
  async pull(): Promise<Uint8Array> { return new Uint8Array(); }
}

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
