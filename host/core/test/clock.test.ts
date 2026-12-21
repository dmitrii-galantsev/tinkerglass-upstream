import assert from "node:assert/strict";
import { afterEach, test } from "node:test";
import { spawnSync } from "node:child_process";
import { chmodSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { clockPayload, clockScript, describeTime, formatLocal, formatOffset, hostOffsetMinutes, parseDussOutput, parseLocal, parseOffset, parseUtc, readClock, setClock } from "../src/clock.ts";
import clockContract from "../../../contract/clock.json" with { type: "json" };
import { ClockGoggles, OK_OUT, utc } from "./clock-goggles.ts";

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

test("offset text, formatting and the date forms", () => {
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

/** DJI's directory and the other roles' lock files as they were; ours gone. */
const untouched = (g: ClockGoggles, conf: string | null = null) => {
  assert.equal(g.djiWrites, 0, "nothing written in DJI's directory");
  assert.equal(g.conf, conf, "DJI's duss_shell.conf as it was");
  assert.deepEqual(g.otherFlocks, ["/tmp/dji_mb_ctrl_0x9000e03.flock"], "other roles' lock files stay");
  assert.equal(g.flock, false, "our role's lock file is gone");
};

test("set: routes through the agent host in a private namespace, sends the payload, confirms the RTC write", async () => {
  const g = new ClockGoggles();
  const r = await setClock(g, target, -360, fast);
  assert.equal(r.payload, "ea070c1306000098fe");
  assert.equal(g.sent, "ea070c1306000098fe");
  const script = g.commands.find((c) => c.includes(" msg_send "))!;
  assert.match(script, new RegExp(`config ${C.config_id} ${C.config_mid} ${C.route_host} ${C.self_service} ${C.self_role} \\|\\|`));
  assert.match(script, new RegExp(`msg_send host_id=${C.target_host} cmd_set=${C.cmd_set} cmd_id=${C.cmd_id} data=0x`));
  const mount = script.indexOf(`mount -t tmpfs -o ${C.tmpfs_options} tmpfs '\\''${C.config_dir}'\\''`);
  assert.ok(mount > 0 && script.indexOf(C.unshare) < mount, "unshared first");
  assert.ok(script.indexOf("mount -t tmpfs") < script.indexOf(" config "), "the tmpfs is there before duss_shell writes its config");
  assert.ok(!/config [^\n]*0x1c01/.test(script), "the temporary config never targets dji_sys itself");
  assert.equal(r.after.epoch, target);
  untouched(g);
});

test("set: no failure writes DJI's directory or another role's lock file", async () => {
  const cases: [string, (g: ClockGoggles) => void, RegExp][] = [
    ["no namespace", (g) => { g.isolateFails = true; }, /cannot give duss_shell a private \/data\/dji, so the clock was not set/],
    ["config refused", (g) => { g.configFails = true; }, /cannot configure duss_shell/],
    ["config too slow", (g) => { g.configS = 9; }, /took more than 8 s/],
    ["unroutable", (g) => { g.sendOut = "-1007\nfailed count: 1/1\n"; }, /-1007/],
    ["non-zero result", (g) => { g.sendOut = "failed count: 0/1\nresp_len 1\nresp_data: 02\n"; }, /result 2/],
    ["no RTC write in logcat", (g) => { g.writesRtc = false; }, /no "TIME_SYNC: sync time to GFSK success"/],
  ];
  for (const [name, arrange, error] of cases) {
    const g = new ClockGoggles();
    arrange(g);
    await assert.rejects(setClock(g, target, -360, fast), error, name);
    untouched(g);
  }
});

test("set: a stopped GFSK agent is named", async () => {
  const g = new ClockGoggles();
  g.sendCode = 160;
  g.sendOut = "connector execute fail, ret=duss host no response\n";
  await assert.rejects(setClock(g, target, -360, fast), /GFSK agent \(0x0e03\) is not running.*Analog.*Power-cycle.*within 60 s.*or leave Analog/);
  untouched(g);
});

test("set: \"now\" sends the second the goggles reach after duss_shell's setup", async () => {
  const g = new ClockGoggles();
  g.configS = 3;
  const r = await setClock(g, () => target + 0.25, -360, fast);
  assert.equal(r.epoch, target + 3);
  assert.equal(r.payload, "ea070c1306000398fe", "the payload carries the second after the config step");
  assert.equal(g.epoch, target + 3);
  const script = g.commands.find((c) => c.includes(" msg_send "))!;
  assert.match(script, /k=\$\(\( \(25 \+/, "the host's fraction of a second goes along");
});

test("set: a fixed time is sent as given, however long the setup takes", async () => {
  const g = new ClockGoggles();
  g.configS = 2;
  const r = await setClock(g, target, -360, fast);
  assert.equal(r.epoch, target);
  assert.equal(g.epoch, target);
});

test("set: a bad time or offset is refused before the goggles are touched", async () => {
  const g = new ClockGoggles();
  await assert.rejects(setClock(g, target, 900, fast), /bad UTC offset/);
  assert.deepEqual(g.commands, []);
});

test("set: DJI's own duss_shell.conf stays as it was", async () => {
  const g = new ClockGoggles();
  g.conf = "stock";
  await setClock(g, target, 0, fast);
  untouched(g, "stock");
});

test("set: our role's lock file stays while another duss_shell holds it, and says so", async () => {
  const g = new ClockGoggles();
  g.flockHeld = true;
  const lines: string[] = [];
  await setClock(g, target, 0, { ...fast, log: (s) => lines.push(s) });
  assert.equal(g.flock, true);
  assert.ok(lines.some((l) => l.includes("another duss_shell holds it")), lines.join("\n"));
});

test("set: a clock that did not move is an error, not a success", async () => {
  const g = new ClockGoggles();
  const sh = g.sh.bind(g);
  g.sh = async (cmd) => { const r = await sh(cmd); if (cmd.includes(" msg_send ")) g.epoch = utc(2026, 9, 20, 12, 0, 0); return r; };
  await assert.rejects(setClock(g, target, 0, fast), /goggles read/);
  untouched(g);
});

// The script itself, run by this computer's sh with stand-ins for busybox, mount and duss_shell.
const shellScript = { skip: process.platform !== "linux" || !existsSync("/proc/uptime") || spawnSync("flock", ["--version"]).status !== 0 };

function stage(configS: number) {
  const dir = mkdtempSync(join(tmpdir(), "tg-clock-"));
  const bin = join(dir, "bin");
  mkdirSync(bin);
  const tool = (name: string, body: string) => { writeFileSync(join(bin, name), `#!/bin/sh\n${body}\n`); chmodSync(join(bin, name), 0o755); };
  tool("unshare", `echo unshare >> "${dir}/calls"; exec "$@"`);
  tool("mount", `echo "mount $*" >> "${dir}/calls"; [ ! -e "${dir}/no-mount" ]`);
  tool("duss_shell", [
    `echo "duss $*" >> "${dir}/calls"`,
    `if [ "$1" = config ]; then sleep ${configS}; [ ! -e "${dir}/no-config" ]; exit $?; fi`,
    `if [ -e "${dir}/hold" ]; then flock "${dir}/flock" sh -c 'echo $$ >> "$0"; exec sleep 3' "${dir}/holder" >/dev/null 2>&1 & echo $! >> "${dir}/holder"; sleep 0.3; else : > "${dir}/flock"; fi`,
    `printf '${OK_OUT.replace(/\n/g, "\\n")}'`,
  ].join("\n"));
  const c = { ...C, unshare: `${bin}/unshare`, duss_shell: `${bin}/duss_shell`, config_dir: join(dir, "dji"), flock: join(dir, "flock") };
  const run = (payloads: string[], fracCs: number) => {
    const r = spawnSync("sh", ["-c", `${clockScript(payloads, fracCs, c)}; echo "rc=$?"`], { env: { ...process.env, PATH: `${bin}:${process.env.PATH}` }, encoding: "utf8" });
    return { out: r.stdout, calls: existsSync(join(dir, "calls")) ? readFileSync(join(dir, "calls"), "utf8") : "" };
  };
  return { dir, c, run, done: () => rmSync(dir, { recursive: true, force: true }) };
}

test("script: sends the payload for the second reached once the config is done", shellScript, () => {
  const s = stage(1);
  try {
    const r = s.run(["p0", "p1", "p2", "p3"].map((p) => p.padEnd(18, "a")), 60);
    assert.match(r.out, /tgclock isolated\ntgclock sent=2\n/, r.out);
    assert.match(r.calls, /data=0xp2a{16}/, r.calls);
    assert.match(r.out, /rc=0$/m);
  } finally { s.done(); }
});

test("script: without the private mount nothing runs", shellScript, () => {
  const s = stage(0);
  try {
    writeFileSync(join(s.dir, "no-mount"), "");
    const r = s.run(["a".repeat(18)], 0);
    assert.doesNotMatch(r.calls, /duss/, r.calls);
    assert.match(r.out, /rc=90$/m);
  } finally { s.done(); }
});

test("script: a failed config sends nothing", shellScript, () => {
  const s = stage(0);
  try {
    writeFileSync(join(s.dir, "no-config"), "");
    const r = s.run(["a".repeat(18)], 0);
    assert.doesNotMatch(r.calls, /msg_send/, r.calls);
    assert.match(r.out, /rc=91$/m);
  } finally { s.done(); }
});

test("script: a config slower than the payloads reach sends nothing", shellScript, () => {
  const s = stage(1);
  try {
    const r = s.run(["a".repeat(18)], 80);
    assert.doesNotMatch(r.calls, /msg_send/, r.calls);
    assert.match(r.out, /rc=92$/m);
  } finally { s.done(); }
});

test("script: our lock file goes only when it was not there and nobody holds it", shellScript, () => {
  const s = stage(0);
  try {
    s.run(["a".repeat(18)], 0);
    assert.equal(existsSync(s.c.flock), false, "made by this call, free: removed");
    writeFileSync(s.c.flock, "pid: 1");
    s.run(["a".repeat(18)], 0);
    assert.equal(existsSync(s.c.flock), true, "there before: left");
    rmSync(s.c.flock);
    writeFileSync(join(s.dir, "hold"), "");
    const r = s.run(["a".repeat(18)], 0);
    assert.equal(existsSync(s.c.flock), true, "held by another process: left");
    assert.match(r.out, /left: another duss_shell holds it/);
  } finally {
    // flock and its sleep (both pids are in the file): the test runner fails a file that leaves processes running
    const holder = join(s.dir, "holder");
    if (existsSync(holder)) {
      for (const pid of readFileSync(holder, "utf8").split("\n").filter(Boolean).map(Number)) {
        try { process.kill(pid); } catch { /* already gone */ }
      }
    }
    s.done();
  }
});

test("read: the goggles' time, offset and timezone", async () => {
  const g = new ClockGoggles();
  assert.deepEqual(await readClock(g), { epoch: utc(2026, 9, 20, 12, 0, 0), offsetMinutes: 0, timezone: "UTC" });
});
