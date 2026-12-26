// Sync clock (src/net_clock.c): the manifest, the date payload, and `network clock` against a local SNTP server
// and a fake duss_shell.
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { createSocket } from "node:dgram";
import { once } from "node:events";
import { chmodSync, existsSync, mkdirSync, readdirSync, readFileSync, statSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { leftovers, tmpDir } from "../../../host/leftovers.ts";
import manifest from "../mod.json" with { type: "json" };
import contract from "../contract.json" with { type: "json" };

const { before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const SRC = resolve(HERE, "../src");
const TMP = tmpDir("netclock-");
const CLI = join(TMP, "network");
const DRIVER = join(TMP, "clock_driver");
// The isolation needs mounts: unprivileged, a user namespace of the test's own gives them.
const USERNS = spawnSync("unshare", ["-Ur", "true"], { stdio: "ignore" }).status === 0;
const STOPPED = "Analog is on: DJI's 2.4 GHz service, which carries the call, is stopped";

before(() => {
  const flags = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-DTG_WIFI_HOST_TEST", "-I", resolve(HERE, "../../../device/sdk"),
    "-I", resolve(HERE, "../gen"), "-I", SRC];
  const units = readdirSync(SRC).filter((f) => f.endsWith(".c")).map((f) => join(SRC, f));
  execFileSync("cc", [...flags, "-o", CLI, ...units]);
  execFileSync("cc", [...flags, "-o", DRIVER, ...units.filter((f) => !f.endsWith("net_main.c")), join(HERE, "clock_driver.c")]);
});

test("the manifest: a Sync clock action, its two settings and what it declares", () => {
  const entry = manifest.menu.find((e) => e.label === "Sync clock");
  assert.deepEqual([entry?.run, entry?.args, entry?.kind], ["network", ["clock"], "action"]);
  assert.equal(manifest.menu.indexOf(entry!), 1, "network.1: tg clock ntp starts this entry");
  assert.deepEqual([manifest.config.ntp_server.default, manifest.config.clock_sync.default], [contract.ntp.server_default, false]);
  assert.deepEqual([contract.network.clock_server_key, contract.network.clock_sync_key], ["ntp_server", "clock_sync"]);
  assert.ok(Object.values(manifest.config).filter((f) => f.type === "string").length <= 6, "a mod page lists at most 6 strings");
  assert.match(manifest.capabilities.join("\n"), /duss_shell.*tmpfs in a mount namespace.*init\.svc\.dji_gfsk_agent/s);
  assert.equal(contract.ntp.floor_s, Date.UTC(2026, 11, 20) / 1000);
});

test("the date payload and duss_shell's answers", () => {
  assert.equal(execFileSync(DRIVER).toString(), `payload=ea070c100d262798fe
payload_positive=ea070c110026272c01
bad_year=-1 bad_offset=-1 before_1970=-1
duss=ok
duss=the date service returned result 1
duss=the date service call did not complete
duss=the date service gave no readable answer
`);
});

interface Reply {
  mode?: number; version?: number; leap?: number; stratum?: number; refid?: string; echo?: boolean; atMs?: number;
  zeroTransmit?: boolean; length?: number; fromOtherPort?: boolean; silent?: boolean;
}

function stamp(b: Buffer, at: number, ms: number) {
  b.writeUInt32BE((Math.floor(ms / 1000) + 2208988800) % 2 ** 32, at);
  b.writeUInt32BE(Math.floor(((ms % 1000) / 1000) * 2 ** 32), at + 4);
}

/** A local SNTP server that answers each request as `reply` says (by default: right, stratum 2, now). */
async function ntpServer(reply: Reply = {}) {
  const sock = createSocket("udp4"), other = createSocket("udp4");
  await new Promise<void>((r) => sock.bind(0, "127.0.0.1", r));
  await new Promise<void>((r) => other.bind(0, "127.0.0.1", r));
  let asked = 0;
  sock.on("message", (req, from) => {
    asked++;
    if (reply.silent) return;
    const b = Buffer.alloc(48);
    b[0] = ((reply.leap ?? 0) << 6) | ((reply.version ?? 4) << 3) | (reply.mode ?? 4);
    b[1] = reply.stratum ?? 2;
    if (reply.refid) b.write(reply.refid, 12, "ascii");
    if (reply.echo !== false) req.copy(b, 24, 40, 48);
    const now = reply.atMs ?? Date.now();
    stamp(b, 32, now);
    if (!reply.zeroTransmit) stamp(b, 40, now);
    (reply.fromOtherPort ? other : sock).send(b.subarray(0, reply.length ?? 48), from.port, from.address);
  });
  return { port: sock.address().port, asked: () => asked, close: () => { sock.close(); other.close(); } };
}

const DUSS_SHELL = `#!/bin/sh
echo "$*" >> "$TG_TEST_LOG"
if [ "$1" = config ]; then
  echo "0x0 0x0 0xe03 test diag" > "$TG_NET_CLOCK_DUSS_DIR/duss_shell.conf"
  : > "$TG_NET_CLOCK_FLOCK"
  [ "$TG_TEST_MODE" = holdlock ] && setsid flock "$TG_NET_CLOCK_FLOCK" sleep 1 > /dev/null 2>&1 &
  exit 0
fi
case "$TG_TEST_MODE" in
  noanswer) echo "connector execute fail, ret=duss host no response"; exit 160;;
  result1) code=01;;
  hang) sleep 30; code=00;;
  *) code=00;;
esac
# on the goggles duss_shell prints about 2.7 KB of DUSS library lines before its answer
i=0; while [ $i -lt 40 ]; do echo "2026-12-20 10:56:05.933  3666  3666 DUSS44 :dlsym duss_hal_attach_dji_venc error: undefined symbol"; i=$((i+1)); done
printf 'resp_msg: peer_host 0x1c01, resp_len 1, resp_data:\\n%s \\nfailed count: 0/1 v3_flag:0 \\n' "$code"
`;

let seq = 0;
/** A run folder, a stand-in for DJI's config directory and /tmp, and the fake duss_shell. */
function fixture(conf = "", env: NodeJS.ProcessEnv = {}) {
  const root = join(TMP, `c${seq++}`);
  for (const d of ["run", "dji", "tmp"]) mkdirSync(join(root, d), { recursive: true });
  writeFileSync(join(root, "duss_shell"), DUSS_SHELL, { mode: 0o755 });
  writeFileSync(join(root, "network.conf"), conf);
  const log = join(root, "argv.log");
  writeFileSync(log, "");
  const base: NodeJS.ProcessEnv = {
    PATH: process.env.PATH, TG_TEST_RUN: process.env.TG_TEST_RUN, TZ: "UTC", TG_RUN_DIR: join(root, "run"),
    TG_CONFIG_FILE: join(root, "network.conf"), TG_NET_CLOCK_SHELL: join(root, "duss_shell"), TG_NET_CLOCK_DUSS_DIR: join(root, "dji"),
    TG_NET_CLOCK_MOUNT: "/", TG_NET_CLOCK_FLOCK: join(root, "tmp", "dji_mb_ctrl_0x9001e07.flock"),
    TG_NET_CLOCK_ISOLATE: USERNS ? "userns" : "skip", TG_NET_CLOCK_AGENT: "running", TG_TEST_LOG: log, ...env,
  };
  return {
    root, env: base,
    dji: join(root, "dji"),
    tmp: join(root, "tmp"),
    calls: () => readFileSync(log, "utf8").trim().split("\n").filter(Boolean),
    read: (name: string) => readFileSync(join(root, "run", name), "utf8"),
    has: (name: string) => existsSync(join(root, "run", name)),
    /** `network clock` with these arguments: its exit status, stdout as fields, stderr */
    async run(args: string[] = [], extra: NodeJS.ProcessEnv = {}) {
      const child = spawn(CLI, ["clock", ...args], { env: { ...base, ...extra }, stdio: ["ignore", "pipe", "pipe"] });
      let out = "", err = "";
      child.stdout.on("data", (d) => (out += d));
      child.stderr.on("data", (d) => (err += d));
      const [code] = await once(child, "exit");
      const fields = Object.fromEntries(out.trim().split("\n").filter(Boolean).map((l) => [l.slice(0, l.indexOf("=")), l.slice(l.indexOf("=") + 1)]));
      return { code: code as number, fields, err };
    },
  };
}

const conf = (port: number) => ({ conf: `ntp_server=127.0.0.1\n`, env: { TG_NET_CLOCK_NTP_PORT: String(port) } });

test("a sync sets the time through a config DJI's directory never sees, removes its lock file, and says so", { skip: !USERNS && "needs unprivileged user namespaces (unshare -Ur)" }, async () => {
  const server = await ntpServer();
  const c = conf(server.port);
  const f = fixture(c.conf, c.env);
  writeFileSync(join(f.dji, "duss_shell.conf"), "DJI's own\n", { mode: 0o600 });
  writeFileSync(join(f.tmp, "dji_mb_ctrl_other.flock"), "");
  const r = await f.run(["--id=a1"]);
  server.close();
  assert.equal(r.code, 0, r.err + JSON.stringify(r.fields));
  assert.deepEqual([r.fields.id, r.fields.ok, r.fields.offset_minutes, r.fields.server, r.fields.error], ["a1", "1", "0", "127.0.0.1", ""]);
  const [config, send] = f.calls();
  assert.equal(config, "config 0 0 0x0e03 test diag");
  assert.match(send, /^0x0 msg_send host_id=0x1c01 cmd_set=0x0 cmd_id=0x4a data=0x[0-9a-f]{14}0000$/);
  assert.deepEqual(readdirSync(f.dji), ["duss_shell.conf"]);
  assert.equal(readFileSync(join(f.dji, "duss_shell.conf"), "utf8"), "DJI's own\n", "DJI's file is never written");
  assert.equal(statSync(join(f.dji, "duss_shell.conf")).mode & 0o777, 0o600);
  assert.deepEqual(readdirSync(f.tmp), ["dji_mb_ctrl_other.flock"], "the lock file this call made goes, by its exact name");
  assert.match(f.read("clock"), /^id=a1\nok=1\nepoch=\d+\noffset_minutes=0\nserver=127\.0\.0\.1\nauto=0\nerror=\n$/);
  assert.match(f.read("status"), /^tone=grey\nvalue=Off\ndetail=Clock synced \d{4}-\d\d-\d\d \d\d:\d\d GMT\+0\nshort=Off\n/);
  assert.match(f.read("network.log"), /clock: synced to \d{4}-\d\d-\d\d \d\d:\d\d:\d\d GMT\+0 from 127\.0\.0\.1\n$/);
  assert.equal(server.asked(), 1);
  assert.deepEqual(leftovers(f.root), []);
});

test("a lock file another duss_shell still holds stays, and one that was there before is not ours", { skip: !USERNS && "needs unprivileged user namespaces (unshare -Ur)" }, async () => {
  const server = await ntpServer();
  const c = conf(server.port);
  const held = fixture(c.conf, { ...c.env, TG_TEST_MODE: "holdlock" });
  assert.equal((await held.run()).code, 0);
  assert.deepEqual(readdirSync(held.tmp), ["dji_mb_ctrl_0x9001e07.flock"]);
  assert.match(held.read("network.log"), /dji_mb_ctrl_0x9001e07\.flock left in place: another duss_shell holds it/);
  const old = fixture(c.conf, c.env);
  writeFileSync(join(old.tmp, "dji_mb_ctrl_0x9001e07.flock"), "pid: 1, acquired at then\n");
  assert.equal((await old.run()).code, 0);
  server.close();
  assert.ok(existsSync(join(old.tmp, "dji_mb_ctrl_0x9001e07.flock")), "a lock file that was there before the call stays");
  await delay(1200);
  assert.deepEqual(leftovers(held.root), []);
});

/** `network clock` against a server that answers with `reply`: refused with `why`, duss_shell never run. */
async function refused(reply: Reply, why: RegExp) {
  const server = await ntpServer(reply);
  const c = conf(server.port);
  const f = fixture(c.conf, c.env);
  const r = await f.run();
  server.close();
  assert.equal(r.code, 1, JSON.stringify(r.fields));
  assert.equal(r.fields.ok, "0");
  assert.match(r.fields.error, why);
  assert.deepEqual(f.calls(), [], "a refused time never reaches duss_shell");
  assert.ok(f.read("status").startsWith(`tone=grey\nvalue=Off\ndetail=Clock not set: ${r.fields.error}\n`), f.read("status"));
  assert.match(f.read("network.log"), /clock: cannot sync from 127\.0\.0\.1: /);
  return server.asked();
}

test("SNTP: a reply that does not echo the request's random transmit time is refused", () =>
  refused({ echo: false }, /^the NTP reply does not answer this request$/));

test("SNTP: kiss-o'-death (stratum 0) and an unsynchronised server (stratum 16, leap 3) are refused", async () => {
  await refused({ stratum: 0, refid: "RATE" }, /^the NTP server refused \(stratum 0, RATE\)$/);
  await refused({ stratum: 16 }, /^the NTP server is not synchronised \(stratum 16\)$/);
  await refused({ leap: 3 }, /^the NTP server is not synchronised \(leap indicator 3\)$/);
});

test("SNTP: not a server reply, an odd version, no transmit time, a short packet", async () => {
  await refused({ mode: 3 }, /^not an NTP server reply \(mode 3\)$/);
  await refused({ version: 2 }, /^the NTP reply has version 2$/);
  await refused({ version: 5 }, /^the NTP reply has version 5$/);
  await refused({ zeroTransmit: true }, /^the NTP reply has no transmit time$/);
  await refused({ length: 47 }, /^the NTP reply is too short \(47 bytes\)$/);
});

test("SNTP: a time before 2026-12-20 or more than 20 years after it is refused; 2040, after the NTP era wraps, is not", async () => {
  await refused({ atMs: Date.UTC(2099, 0, 1) }, /^the NTP time 2099-01-01 00:00:00 UTC is after 2046-12-20 00:00:00 UTC$/);
  await refused({ atMs: Date.UTC(2020, 5, 1) }, /^the NTP time 2020-06-01 00:00:00 UTC is before 2026-12-20 00:00:00 UTC$/);
  const server = await ntpServer({ atMs: Date.UTC(2040, 0, 1) });
  const c = conf(server.port);
  const f = fixture(c.conf, c.env);
  const r = await f.run();
  server.close();
  assert.equal(f.calls().length, 2, "2040 passes the check and goes to duss_shell");
  assert.match(r.fields.error, /^the goggles took the time, but their clock shows /, "this host's clock is not 2040");
});

test("SNTP: no answer, or one from another port, is a timeout; an empty setting is refused", async () => {
  const asked = await refused({ fromOtherPort: true }, /^no NTP reply from 127\.0\.0\.1 within 4 s$/);
  assert.equal(asked, 1);
  const empty = fixture("ntp_server=\n");
  assert.equal((await empty.run()).fields.error, "the NTP server setting is empty");
});

test("with the 2.4 GHz agent stopped (Analog on): said so before any query; a date service that does not answer otherwise", async () => {
  const server = await ntpServer();
  const c = conf(server.port);
  const off = fixture(c.conf, { ...c.env, TG_NET_CLOCK_AGENT: "stopped" });
  const r = await off.run();
  assert.equal(r.fields.error, STOPPED);
  assert.equal(server.asked(), 0);
  assert.deepEqual(off.calls(), []);
  const silent = fixture(c.conf, { ...c.env, TG_TEST_MODE: "noanswer" });
  assert.equal((await silent.run()).fields.error, "the goggles' date service did not answer; the clock was not set");
  server.close();
});

test("--auto syncs only with Sync clock on connect on, and not while the 2.4 GHz agent is stopped", async () => {
  const server = await ntpServer();
  const c = conf(server.port);
  for (const setting of ["", "clock_sync=0\n"]) {
    const f = fixture(c.conf + setting, c.env);
    assert.equal((await f.run(["--auto"])).code, 0);
    assert.deepEqual([f.has("clock"), f.has("status"), f.calls()], [false, false, []], setting);
  }
  const analog = fixture(`${c.conf}clock_sync=1\n`, { ...c.env, TG_NET_CLOCK_AGENT: "stopped" });
  assert.equal((await analog.run(["--auto"])).code, 0);
  assert.deepEqual([analog.has("clock"), analog.calls()], [false, []]);
  assert.match(analog.read("network.log"), /clock: not synced on connect: Analog is on/);
  assert.equal(server.asked(), 0);
  const on = fixture(`${c.conf}clock_sync=1\n`, { ...c.env, TG_NET_CLOCK_ISOLATE: USERNS ? "userns" : "skip" });
  const r = await on.run(["--auto"]);
  server.close();
  assert.equal(r.code, 0, r.err);
  assert.match(on.read("clock"), /\nok=1\n.*\nauto=1\n/s);
});

test("one sync at a time; a stop while duss_shell runs ends it and says the clock may have been set", { skip: !USERNS && "needs unprivileged user namespaces (unshare -Ur)" }, async () => {
  const server = await ntpServer();
  const c = conf(server.port);
  const f = fixture(c.conf, { ...c.env, TG_TEST_MODE: "hang" });
  const first = spawn(CLI, ["clock"], { env: f.env, stdio: ["ignore", "pipe", "pipe"] });
  let out = "";
  first.stdout.on("data", (d) => (out += d));
  const exited = once(first, "exit");
  for (let i = 0; i < 150 && !f.calls().some((l) => l.includes("msg_send")); i++) await delay(20);
  const second = await f.run();
  assert.equal(second.code, 1);
  assert.match(second.err, /a clock sync is already running/);
  const killed = Date.now();
  first.kill("SIGTERM");
  const [code] = await exited;
  server.close();
  assert.equal(code, 1);
  // where nothing reaps the killed group's orphans, the runner waits its whole GROUP_GONE_MS (1 s) for them
  assert.ok(Date.now() - killed < 2000, `ended ${Date.now() - killed} ms after SIGTERM; tgd sends SIGKILL after 3 s`);
  assert.match(out, /\nerror=duss_shell msg_send failed \(interrupted\); the clock may have been set\n/);
  assert.deepEqual(readdirSync(f.dji), []);
  assert.deepEqual(readdirSync(f.tmp), []);
  assert.deepEqual(leftovers(f.root), []);
});

test("a run with --id keeps its own answer that later runs do not overwrite, at most clock_keyed of them; a bad id is usage", async () => {
  const f = fixture("ntp_server=127.0.0.1\n", { TG_NET_CLOCK_AGENT: "stopped" });
  assert.equal((await f.run(["--id=a1"])).code, 1);
  const first = f.read("clock-a1");
  assert.match(first, /^id=a1\nok=0\n/);
  await f.run([]);
  assert.match(f.read("clock"), /^id=\n/);
  assert.equal(f.read("clock-a1"), first, "a later run without an id leaves a1's answer");
  for (let i = 2; i <= contract.network.clock_keyed + 2; i++) await f.run([`--id=a${i}`]);
  const keyed = readdirSync(join(f.root, "run")).filter((n) => n.startsWith("clock-"));
  assert.equal(keyed.length, contract.network.clock_keyed);
  assert.ok(keyed.includes(`clock-a${contract.network.clock_keyed + 2}`));
  for (const bad of ["--id=../x", "--id=", "--id=a b"]) assert.equal((await f.run([bad])).code, 2, bad);
});

test("while the link is down the last sync is the reading; status only reads", () => {
  const f = fixture();
  writeFileSync(join(f.root, "run", "clock"), "id=\nok=1\nepoch=1797785236\noffset_minutes=-360\nserver=x\nauto=0\nerror=\n");
  chmodSync(join(f.root, "run", "clock"), 0o644);
  const r = spawnSync(CLI, ["status"], { env: f.env });
  assert.equal(r.status, 0);
  assert.equal(existsSync(join(f.root, "run", "status")), false, "status only reads");
  const down = spawnSync(CLI, ["down"], { env: { ...f.env, TG_WIFI_DRY_RUN: join(f.root, "dry.log"), TG_WIFI_ROOT: f.root } });
  assert.equal(down.status, 0, down.stderr.toString());
  assert.equal(f.read("status"), "tone=grey\nvalue=Off\ndetail=Clock synced 2026-12-20 10:47 GMT-6\nshort=Off\nglyph=signal\npill=signal grey -\npill=person grey -\n");
});
