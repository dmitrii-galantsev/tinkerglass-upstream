import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import manifest from "../mod.json" with { type: "json" };

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const BRIDGE = resolve(HERE, "../bridge");
const SDK = resolve(HERE, "../../../device/sdk");
const TMP = mkdtempSync(join(tmpdir(), "wifi-"));
const BIN = join(TMP, "wifi_driver");

before(() => {
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-DTG_WIFI_HOST_TEST", "-I", SDK, "-I", BRIDGE,
    "-o", BIN, ...readdirSync(BRIDGE).filter((f) => /^wifi.*\.c$/.test(f)).map((f) => join(BRIDGE, f)), join(BRIDGE, "tests/wifi_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

interface Env { root: string; run: string; log: string; conf: string }

let seq = 0;
function fakeRoot(opts: { iface?: boolean; conf?: string; procs?: Record<string, string>; pidfiles?: Record<string, string>; boardIni?: boolean } = {}): Env {
  const root = join(TMP, `r${seq++}`);
  const run = join(root, "run");
  mkdirSync(run, { recursive: true });
  if (opts.iface !== false) mkdirSync(join(root, "sys/class/net/wlan0/phy80211"), { recursive: true });
  mkdirSync(join(root, "sys/class/net/rndis0"), { recursive: true });
  mkdirSync(join(root, "vendor/firmware"), { recursive: true });
  mkdirSync(join(root, "dry"), { recursive: true });
  writeFileSync(join(root, "dry/hostapd_cli"), "state=ENABLED\n");
  writeFileSync(join(root, "dry/wpa_cli"), "wpa_state=COMPLETED\n");
  writeFileSync(join(root, "vendor/firmware/wifi_board_ww.ini"), "world\n");
  if (opts.boardIni) {
    mkdirSync(join(root, "data/misc/wifi"), { recursive: true });
    writeFileSync(join(root, "data/misc/wifi/wifi_board_config.ini"), "dji\n");
  }
  for (const [pid, comm] of Object.entries(opts.procs ?? {})) {
    mkdirSync(join(root, "proc", pid), { recursive: true });
    writeFileSync(join(root, "proc", pid, "comm"), comm + "\n");
  }
  for (const [name, pid] of Object.entries(opts.pidfiles ?? {})) writeFileSync(join(run, name), pid + "\n");
  const conf = join(root, "screencast.conf");
  if (opts.conf !== undefined) writeFileSync(conf, opts.conf);
  return { root, run, log: join(root, "commands.log"), conf };
}

function drive(e: Env, ...args: string[]): string[] {
  return driveEnv(e, {}, ...args);
}

function driveEnv(e: Env, env: Record<string, string>, ...args: string[]): string[] {
  const r = spawnSync(BIN, args, {
    env: { PATH: process.env.PATH, TG_WIFI_ROOT: e.root, TG_RUN_DIR: e.run, TG_WIFI_DRY_RUN: e.log, TG_CONFIG_FILE: e.conf, ...env },
    timeout: 20000,
  });
  assert.equal(r.status, 0, r.stderr.toString());
  return r.stdout.toString().trim().split("\n");
}

const statModeOf = (p: string) => statSync(p).mode & 0o777;
const commands = (e: Env) => (existsSync(e.log) ? readFileSync(e.log, "utf8").replaceAll(e.root, "<root>").trim().split("\n") : []);
const file = (e: Env, name: string) => readFileSync(join(e.run, name), "utf8");

test("config: defaults (mod.json's) without a file; valid values; bad ones fall back; first duplicate wins", () => {
  const d = Object.fromEntries(Object.entries(manifest.config).map(([k, f]) => [k, f.default]));
  const defaults = `mode=0 ssid=${d.wifi_ssid} psk=${d.wifi_psk} channel=${d.wifi_channel} port=${d.wifi_port} discovery=${Number(d.wifi_discovery)} dport=${d.wifi_discovery_port}`;
  assert.equal(d.net, "off");
  assert.deepEqual(drive(fakeRoot(), "config"), [defaults]);
  const e = fakeRoot({ conf: "net=join\nwifi_ssid=My Home\nwifi_psk=\nwifi_channel=20\nwifi_port=65536\nwifi_discovery=0\nwifi_discovery_port=9000\nwifi_ssid=other\n" });
  assert.deepEqual(drive(e, "config"), ["mode=2 ssid=My Home psk= channel=13 port=47800 discovery=0 dport=9000"]);
  const f = fakeRoot({ conf: "net=bogus\nwifi_channel=x\nwifi_port=80a\nwifi_discovery_port=0\r\nnet=ap\n" });
  assert.deepEqual(drive(f, "config"), [defaults]);
  assert.deepEqual(drive(fakeRoot({ conf: "net=ap\nwifi_port=7878\r\nwifi_discovery_port=7879\n" }), "config"),
    ["mode=1 ssid=tinkerglass psk=tinkerglass channel=6 port=7878 discovery=1 dport=7879"]);
});

test("AP: hostapd and dnsmasq configs, and the commands in order", () => {
  const e = fakeRoot({ conf: "net=ap\nwifi_ssid=Goggles 5\nwifi_psk=secret123\nwifi_channel=11\n" });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.4.1"]);
  assert.equal(file(e, "hostapd.conf"),
    "interface=wlan0\ndriver=nl80211\nctrl_interface=/data/misc/wifi/sockets\nssid=Goggles 5\nhw_mode=g\nchannel=11\n" +
    "ieee80211n=1\nwmm_enabled=1\nauth_algs=1\nwpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\nwpa_passphrase=secret123\n");
  assert.equal(file(e, "dnsmasq.conf"),
    "interface=wlan0\nbind-interfaces\nport=0\nuser=root\ndhcp-authoritative\nno-resolv\nno-hosts\n" +
    "dhcp-range=192.168.4.50,192.168.4.150,255.255.255.0,12h\ndhcp-option=3\ndhcp-option=6\n" +
    `dhcp-leasefile=${e.run}/dnsmasq.leases\npid-file=${e.run}/dnsmasq.pid\n`);
  assert.equal(statModeOf(join(e.run, "hostapd.conf")), 0o600);
  assert.deepEqual(commands(e), [
    "/system/bin/ip addr flush dev wlan0",
    `/system/bin/hostapd -B <root>/run/hostapd.conf`,
    "/system/bin/hostapd_cli -p <root>/data/misc/wifi/sockets -i wlan0 status",
    "/system/bin/ip addr flush dev wlan0",
    "/system/bin/ip addr add 192.168.4.1/24 dev wlan0",
    "/system/bin/ip link set wlan0 up",
    `/system/bin/dnsmasq -C <root>/run/dnsmasq.conf`,
  ]);
});

test("AP: an empty psk is an open network", () => {
  const e = fakeRoot({ conf: "net=ap\nwifi_psk=\n" });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.4.1"]);
  assert.ok(!file(e, "hostapd.conf").includes("wpa"));
});

test("JOIN: wpa_supplicant config, udhcpc script and commands; open network uses key_mgmt=NONE", () => {
  const e = fakeRoot({ conf: "net=join\nwifi_ssid=Home Net\nwifi_psk=hunter2hunter2\n" });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.1.50"]);
  assert.equal(file(e, "wpa_supplicant.conf"),
    "ctrl_interface=/data/misc/wifi/sockets\nupdate_config=0\np2p_disabled=1\nap_scan=1\nnetwork={\nssid=\"Home Net\"\nscan_ssid=1\nkey_mgmt=WPA-PSK\npsk=\"hunter2hunter2\"\n}\n");
  assert.deepEqual(commands(e).slice(0, 4), [
    "/system/bin/ip addr flush dev wlan0",
    "/system/bin/ip link set wlan0 up",
    "/system/bin/wpa_supplicant -B -Dnl80211 -i wlan0 -c <root>/run/wpa_supplicant.conf",
    "/system/bin/wpa_cli -p <root>/data/misc/wifi/sockets -i wlan0 status",
  ]);
  assert.match(commands(e)[4], /^\/system\/xbin\/busybox udhcpc -n -q -t 4 -T 3 -i wlan0 -s \/\S+$/);
  assert.equal(commands(e).length, 5);
  const o = fakeRoot({ conf: "net=join\nwifi_ssid=Cafe\nwifi_psk=\n" });
  drive(o, "up");
  assert.ok(file(o, "wpa_supplicant.conf").endsWith("scan_ssid=1\nkey_mgmt=NONE\n}\n"));
});

test("a running hostapd or wpa_supplicant is never touched: refused with its pid", () => {
  for (const comm of ["hostapd", "wpa_supplicant"]) {
    const e = fakeRoot({ conf: "net=ap\n", procs: { 321: comm, 322: "dji_network" } });
    const [line] = drive(e, "up");
    assert.match(line, new RegExp(`^rc=-1 ${comm} is already running \\(pid 321\\).*nothing was touched`));
    assert.deepEqual(commands(e), []);
  }
});

test("bad ssid, psk and channel are refused before anything runs", () => {
  const e = fakeRoot();
  const bad: [string[], RegExp][] = [
    [["1", "x".repeat(33), "secret123", "6"], /wifi_ssid must be 1 to 32 bytes/],
    [["1", "", "secret123", "6"], /wifi_ssid must be 1 to 32 bytes/],
    [["1", "a\"b", "secret123", "6"], /wifi_ssid cannot contain/],
    [["2", "a\\b", "secret123", "6"], /wifi_ssid cannot contain/],
    [["1", "a\nb", "secret123", "6"], /wifi_ssid cannot contain/],
    [["1", "net", "short", "6"], /wifi_psk must be empty/],
    [["1", "net", "x".repeat(64), "6"], /wifi_psk must be empty/],
    [["2", "net", "pass\"word1", "6"], /wifi_psk cannot contain/],
    [["1", "net", "secret123", "14"], /wifi_channel must be 1 to 13/],
    [["1", "net", "secret123", "0"], /wifi_channel must be 1 to 13/],
  ];
  for (const [args, re] of bad) assert.match(drive(e, "cfg", ...args)[0], re);
  assert.equal(drive(e, "cfg", "2", "net", "secret123", "99")[0].slice(0, 5), "rc=0 ");
  assert.deepEqual(commands(e).filter((l) => l.includes("hostapd")), []);
});

test("without an interface: the board ini is created once, never over DJI's, then the module is loaded", () => {
  const e = fakeRoot({ iface: false, conf: "net=ap\n" });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.4.1"]);
  assert.equal(readFileSync(join(e.root, "data/misc/wifi/wifi_board_config.ini"), "utf8"), "world\n");
  assert.deepEqual(commands(e).slice(0, 2), [
    "/system/bin/insmod /system/lib/modules/cfg80211.ko",
    "/system/bin/insmod /system/lib/modules/sprdwl_ng.ko",
  ]);
  const d = fakeRoot({ iface: false, boardIni: true, conf: "net=ap\n" });
  drive(d, "up");
  assert.equal(readFileSync(join(d.root, "data/misc/wifi/wifi_board_config.ini"), "utf8"), "dji\n");
  const loaded = fakeRoot({ iface: false, conf: "net=ap\n" });
  mkdirSync(join(loaded.root, "sys/module/sprdwl_ng"), { recursive: true });
  mkdirSync(join(loaded.root, "sys/module/cfg80211"), { recursive: true });
  drive(loaded, "up");
  assert.ok(!commands(loaded).some((l) => l.includes("insmod")));
});

test("stale daemons of ours are stopped by pidfile first; a foreign process of the same name is not", () => {
  const e = fakeRoot({ conf: "net=ap\n", procs: { 555: "hostapd", 556: "dnsmasq", 600: "sh" }, pidfiles: { "hostapd.pid": "555", "dnsmasq.pid": "556", "wpa_supplicant.pid": "600" } });
  assert.deepEqual(drive(e, "up"), ["rc=0 wlan0", "ip=192.168.4.1"]);
  assert.deepEqual(commands(e).slice(0, 2), ["kill hostapd 555", "kill dnsmasq 556"]);
  assert.ok(!commands(e).some((l) => l.includes("kill") && l.includes("600")));
});

test("down is idempotent; it touches the interface only when we brought it up; configs with the psk are removed", () => {
  const idle = fakeRoot({ conf: "net=ap\n" });
  assert.deepEqual(drive(idle, "down"), ["down"]);
  assert.deepEqual(commands(idle), []);
  const e = fakeRoot({ conf: "net=ap\n" });
  drive(e, "updown");
  const cmds = commands(e);
  assert.deepEqual(cmds.slice(-2), ["/system/bin/ip addr flush dev wlan0", "/system/bin/ip link set wlan0 down"]);
  assert.equal(cmds.filter((l) => l.endsWith("link set wlan0 down")).length, 1);
  for (const f of ["hostapd.conf", "dnsmasq.conf", "wpa_supplicant.conf"]) assert.ok(!existsSync(join(e.run, f)));
  const stale = fakeRoot({ procs: { 555: "hostapd" }, pidfiles: { "hostapd.pid": "555" } });
  drive(stale, "down");
  assert.deepEqual(commands(stale), ["kill hostapd 555", "/system/bin/ip addr flush dev wlan0", "/system/bin/ip link set wlan0 down"]);
  assert.ok(!existsSync(join(stale.run, "hostapd.pid")));
});

test("udhcpc's script: bound and renew set the leased address, deconfig clears it, the rest changes nothing", () => {
  const e = fakeRoot();
  const lease = { interface: "wlan0", ip: "192.168.1.50" };
  assert.deepEqual(driveEnv(e, { ...lease, mask: "16" }, "dhcp", "bound"), ["rc=0"]);
  assert.deepEqual(driveEnv(e, { ...lease, mask: "x" }, "dhcp", "renew"), ["rc=0"]);
  assert.deepEqual(driveEnv(e, lease, "dhcp", "deconfig"), ["rc=0"]);
  assert.deepEqual(commands(e), [
    "/system/bin/ip addr flush dev wlan0", "/system/bin/ip addr add 192.168.1.50/16 dev wlan0",
    "/system/bin/ip addr flush dev wlan0", "/system/bin/ip addr add 192.168.1.50/24 dev wlan0",
    "/system/bin/ip addr flush dev wlan0",
  ]);
  const q = fakeRoot();
  for (const ev of ["leasefail", "nak"]) assert.deepEqual(driveEnv(q, lease, "dhcp", ev), ["rc=0"]);
  assert.deepEqual(driveEnv(q, { ip: "1.2.3.4" }, "dhcp", "bound"), ["rc=1"]);
  assert.deepEqual(driveEnv(q, {}, "dhcp", "toggle"), ["rc=-1"]);
  assert.deepEqual(commands(q), []);
});

// the real runner: TG_WIFI_DRY_RUN unset
function runner(e: Env, ...args: string[]) {
  const t0 = Date.now();
  const lines = driveEnv(e, { TG_WIFI_DRY_RUN: "" }, "run", ...args);
  return { lines, ms: Date.now() - t0 };
}

test("a command's exit status and output (stdout and stderr, first line in the message)", () => {
  const e = fakeRoot();
  assert.deepEqual(runner(e, "2000", "0", "0", "1", "/bin/sh", "-c", "echo out; echo err >&2; exit 3").lines,
    ["rc=3", "out=out", "err", "err=the command failed (exit 3): out"]);
  assert.deepEqual(runner(e, "2000", "0", "0", "1", join(e.root, "missing")).lines.slice(0, 1), ["rc=127"]);
});

test("a command past its timeout is killed with its process group", () => {
  const e = fakeRoot();
  const pidfile = join(e.root, "bg.pid");
  const r = runner(e, "300", "0", "0", "0", "/bin/sh", "-c", `sleep 30 & echo $! > ${pidfile}; wait`);
  assert.deepEqual(r.lines, ["rc=-2", "err=the command failed (timed out after 300 ms)"]);
  assert.ok(r.ms < 5000, `took ${r.ms} ms`);
  const bg = Number(readFileSync(pidfile, "utf8"));
  assert.throws(() => process.kill(bg, 0));
});

test("a stop kills a stoppable command only; a command whose output is not wanted leaves wifi.out alone", () => {
  const e = fakeRoot();
  const out = join(e.run, "wifi.out");
  writeFileSync(out, "udhcpc: started\n");
  const stopped = runner(e, "10000", "1", "1", "0", "/bin/sh", "-c", "sleep 30");
  assert.deepEqual(stopped.lines, ["rc=-4", "err=the command failed (interrupted)"]);
  assert.ok(stopped.ms < 5000, `took ${stopped.ms} ms`);
  assert.deepEqual(runner(e, "10000", "0", "1", "0", "/bin/sh", "-c", "echo noise; sleep 0.2; exit 0").lines, ["rc=0"]);
  assert.equal(readFileSync(out, "utf8"), "udhcpc: started\n");
});
