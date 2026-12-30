import assert from "node:assert/strict";
import { spawn, spawnSync, type ChildProcessWithoutNullStreams } from "node:child_process";
import { EventEmitter } from "node:events";
import { connect, createServer, type AddressInfo, type Socket } from "node:net";
import { PassThrough } from "node:stream";
import { createHash } from "node:crypto";
import { mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpDir } from "../../leftovers.ts";
import { registerHooks } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { pathToFileURL } from "node:url";
import { BUNDLE_SCHEMA, writeBundle } from "../../core/src/bundle.ts";
import { device } from "../../core/src/contract.ts";
import { readyLine, socketPipe } from "../src/adb.ts";
import { frame } from "../../core/src/duml.ts";
import { main } from "../src/cli.ts";

test("tg adb --serial opens only the matching DJI USB device, never a fallback", async () => {
  process.env.ADB = join(tmpDir("no-adb-"), "missing");
  delete process.env.TG_GOGGLES;
  delete process.env.ANDROID_SERIAL;
  const fake = `export class WebUSB {
    async getDevices() {
      return [[${device.usb.vid}, "other"], [${device.usb.vid}, "chosen"], [0, "missing"]].map(([vendorId, serialNumber]) => ({
        vendorId, serialNumber, productName: "Goggles", async open() { throw Error("opened " + serialNumber); }
      }));
    }
  }`;
  const hook = registerHooks({ resolve(specifier, context, next) {
    return specifier === "usb" ? { url: `data:text/javascript,${encodeURIComponent(fake)}`, shortCircuit: true }
      : next(specifier, context);
  } });
  try {
    const adb = async (...args: string[]) => {
      const said: string[] = [];
      const code = await main(["adb", ...args], (text) => { said.push(text); });
      return { code, said: said.at(-1) ?? "" };
    };
    assert.deepEqual(await adb("--serial=chosen"), { code: 1, said: "error: opened chosen" });
    const missing = await adb("--serial=missing");
    assert.equal(missing.code, 1);
    assert.match(missing.said, /no DJI USB device matches/);
    assert.match((await adb()).said, /several DJI devices match .*serial other.*serial chosen.*--serial must name exactly one/);
  } finally {
    hook.deregister();
  }
});

test("a server program that cannot start fails the readiness wait, not the process", async () => {
  const p = spawn(join(tmpdir(), "tg-no-such-program"), [], { stdio: ["pipe", "pipe", "pipe"] });
  await assert.rejects(readyLine(p, "listening", 5000, "the server"), /^Error: the server could not start: spawn .* ENOENT$/);
});

test("frames still on their way when the server's shell ends are read before the pipe fails", async () => {
  const server = createServer();
  await new Promise<void>((ok) => server.listen(0, "127.0.0.1", ok));
  const accepted = new Promise<Socket>((ok) => server.once("connection", ok));
  const sock = connect((server.address() as AddressInfo).port, "127.0.0.1");
  await new Promise<void>((ok) => sock.once("connect", ok));
  const far = await accepted;
  const shell = Object.assign(new EventEmitter(), {
    stdout: new PassThrough(), stderr: new PassThrough(), stdin: new PassThrough(), exitCode: 1, signalCode: null,
  }) as unknown as ChildProcessWithoutNullStreams;
  try {
    const pipe = socketPipe(sock, shell, "the goggles' server");
    shell.emit("close", 1, null);
    await new Promise((ok) => setTimeout(ok, 50));
    far.end(Buffer.from("last frames"));
    assert.equal(new TextDecoder().decode(await pipe.recv()), "last frames");
    await assert.rejects(pipe.recv(), /the goggles' server ended \(exit 1\)/);
  } finally { far.destroy(); sock.destroy(); server.close(); }
});

test("tg adb refuses an unrecognized device and names the flag; --yes does not stand in for it", async () => {
  const reply = [...frame([0xbc, 0x2a, 0x14, 0x27, 0xc0, 0x00, 0x4f, ...new TextEncoder().encode('<dji><device id="wm170" formal="01.00.1600"/></dji>')])];
  const fake = `globalThis.tgSent = [];
  export class WebUSB {
    async getDevices() {
      let replies = [new Uint8Array(${JSON.stringify(reply)})];
      return [{
        vendorId: ${device.usb.vid}, serialNumber: "unknown-1", productName: "Goggles", configuration: { interfaces: [] },
        async open() {}, async close() {}, async claimInterface() {}, async releaseInterface() {},
        async transferIn() { if (!replies.length) throw Error("no data"); return { data: new DataView(replies.pop().buffer) }; },
        async transferOut(ep, data) { globalThis.tgSent.push(data[9]); },
      }];
    }
  }`;
  const hook = registerHooks({ resolve(specifier, context, next) {
    return specifier === "usb" ? { url: `data:text/javascript,${encodeURIComponent(fake)}`, shortCircuit: true }
      : next(specifier, context);
  } });
  try {
    // a fixed serial, so an ANDROID_SERIAL in the environment does not pick another device
    const adb = async (...flags: string[]) => {
      const said: string[] = [];
      const code = await main(["adb", "--serial=unknown-1", ...flags], (text) => { said.push(text); });
      return { code, said: said.at(-1) ?? "" };
    };
    const refused = await adb("--yes");
    assert.equal(refused.code, 1);
    assert.match(refused.said, /id "wm170".*--accept-unknown-device/);
    const sent = (globalThis as unknown as { tgSent: number[] }).tgSent;
    assert.ok(sent.length > 0 && sent.every((cmdSet) => cmdSet === 0), "only the handshake was sent");
    const valued = await adb("--accept-unknown-device=false");
    assert.equal(valued.code, 1);
    assert.match(valued.said, /--accept-unknown-device takes no value/);
  } finally {
    hook.deregister();
  }
});

test("permissive lives under tg dev permissive with on/off/status and bundle options", async () => {
  const runCli = async (...args: string[]) => {
    const said: string[] = [];
    const code = await main(args, (text) => { said.push(text); });
    return { code, text: said.join("\n") };
  };
  assert.equal((await runCli("permissive")).code, 2);
  const help = await runCli("dev", "permissive", "--help");
  assert.equal(help.code, 0);
  for (const token of ["on", "off", "status", "--serial", "--goggles", "--bundle", "--pr"]) {
    assert.ok(help.text.includes(token), `missing ${token} in:\n${help.text}`);
  }
  assert.equal((await runCli("dev", "permissive", "bogus")).code, 1);
});

/** Two pairs with one serial behind a fake adb that runs the probe and the check of a cached transport over
 *  per-transport directories; every call is logged. */
function twoPairs() {
  const root = tmpDir("goggles-"), adb = join(root, "adb"), log = join(root, "log");
  for (const id of [21, 22]) {
    const dir = join(root, String(id));
    mkdirSync(join(dir, "sys/class/net/wlan1/wireless"), { recursive: true });
    writeFileSync(join(dir, "sys/class/net/wlan1/address"), `02:00:00:00:${id === 21 ? "3C:4D" : "1A:2B"}\n`);
    writeFileSync(join(dir, "index"), `tinkerglass-index 1\nversion 1.0.${id}\n`);
    writeFileSync(join(dir, "install_id"), "1 1234dead\n");
    writeFileSync(join(dir, "boot_id"), `boot-${id}\n`);
    writeFileSync(join(dir, "enforce"), "0\n");
  }
  const paths = `s|\\([^.]\\)/sys/class/net|\\1./sys/class/net|g;s|${device.paths.current}/index|./index|g;s|${device.paths.state}/install_id|./install_id|g;` +
    `s|${device.paths.data}/network/|./|g;s|${device.paths.ui_binary}|./index|g;s|/proc/sys/kernel/random/boot_id|./boot_id|g;s|/sys/fs/selinux/enforce|./enforce|g`;
  writeFileSync(adb, `#!/bin/sh
case "$1" in
  version) exit 0 ;;
  devices) [ "$2" = -l ] || exit 1
    echo 'List of devices attached'
    echo 'shared device usb:1-2 model:Goggles transport_id:21'
    echo "\${SECOND:-shared} device usb:1-3 model:Goggles transport_id:22"
    echo 'other offline transport_id:23'
    exit 0 ;;
esac
if [ "$1" = -t ]; then cd "$FIXTURE/$2" || exit 1; fi
if [ "$1 $2" = "-s unique" ]; then cd "$FIXTURE/22" || exit 1; fi
case "$4" in
  *__tg_stale_transport*)
    echo "$1 $2 guard" >> "$ADB_LOG"
    (eval "$(printf '%s' "$4" | sed '/__tg_stale_transport/q' | sed '${paths}')") | grep -q __tg_stale && { echo __tg_stale_transport; exit 0; }
    set -- "$1" "$2" "$3" "$(printf '%s' "$4" | sed '1,/__tg_stale_transport/d')" ;;
esac
case "$4" in
  *getprop*'/sys/class/net/'*)
    echo "$1 $2 probe" >> "$ADB_LOG"
    getprop() { echo 10.00.67.17; }
    eval "$(printf '%s' "$4" | sed '${paths}')" ;;
  *) echo "$1 $2 $3 $4" | head -n 1 >> "$ADB_LOG"
     case "$4" in
       getprop*) echo 10.00.67.17 ;;
       getenforce*) echo Permissive ;;
       -t) exit 0 ;;
       *) echo "selected $2" ;;
     esac
     echo __tg_rc=0 ;;
esac
`, { mode: 0o755 });
  let caches = 0;
  // no USB devices: real goggles on this machine's USB would otherwise answer before the fake adb
  const noUsb = join(root, "no-usb.mjs");
  writeFileSync(noUsb, `import { registerHooks } from "node:module";
registerHooks({ resolve: (s, c, next) => s === "usb"
  ? { url: "data:text/javascript,export class WebUSB { async getDevices() { return []; } }", shortCircuit: true } : next(s, c) });
`);
  const NODE_OPTIONS = `${process.env.NODE_OPTIONS ?? ""} --import=${pathToFileURL(noUsb).href}`;
  // a cache of its own per run unless given: each run identifies the pairs anew
  const run = (args: string[], env: Record<string, string> = {}, expected = 0) => {
    writeFileSync(log, "");
    const r = spawnSync(process.execPath, [join(import.meta.dirname, "../src/main.ts"), ...args], {
      encoding: "utf8", env: { ...process.env, NODE_OPTIONS, ADB: adb, FIXTURE: root, ADB_LOG: log, ANDROID_SERIAL: "", TG_GOGGLES: "",
        XDG_CACHE_HOME: join(root, `cache-${caches++}`), ...env },
    });
    assert.equal(r.status, expected, `${args}: ${r.stdout} ${r.stderr}`);
    return { out: r.stdout, calls: readFileSync(log, "utf8").trim().split("\n").filter(Boolean) };
  };
  // a platform bundle that carries a stand-in server: --bundle spares the run building or downloading this tree's
  const data = new TextEncoder().encode("server");
  const sha256 = createHash("sha256").update(data).digest("hex");
  const entries = [device.files.tgd, device.files.link].map((path) => ({ path, mode: "0755" as const, label: "exec" as const, size: data.length, sha256 }));
  const platform = join(root, "platform.zip");
  writeFileSync(platform, writeBundle({ schema: BUNDLE_SCHEMA, name: "tinkerglass", version: "0.1.1", sdk: device.sdk,
    runtime: { files: entries }, mods: [] }, new Map(entries.map((e) => [e.path, data]))));
  /** `tg dev shell true` over ADB: the link server it starts there is this fake adb's plain answer, which names
   *  the transport it ran on and ends; so the run fails, after the selection under test. */
  const shell = (args: string[], env: Record<string, string> = {}) => {
    writeFileSync(log, "");
    const r = spawnSync(process.execPath, [join(import.meta.dirname, "../src/main.ts"), "dev", "shell", `--bundle=${platform}`, ...args, "true"], {
      encoding: "utf8", env: { ...process.env, NODE_OPTIONS, ADB: adb, FIXTURE: root, ADB_LOG: log, ANDROID_SERIAL: "", TG_GOGGLES: "",
        XDG_CACHE_HOME: join(root, `cache-${caches++}`), ...env },
    });
    const out = r.stdout + r.stderr;
    assert.match(out, /the goggles' server ended before it was ready/, `${args}: ${out}`);
    return { out, calls: readFileSync(log, "utf8").trim().split("\n").filter(Boolean) };
  };
  return { root, run, shell };
}

test("CLI lists and selects duplicate-serial goggles without connecting to the other pair", { skip: process.platform === "win32" }, () => {
  const { root, run, shell } = twoPairs();
  const list = run(["goggles", "--json"]);
  assert.deepEqual(list.calls.sort(), ["-t 21 probe", "-t 22 probe"]);
  assert.deepEqual(JSON.parse(list.out).goggles.map((g: { name: string }) => g.name), ["tinkerglass-3c4d", "tinkerglass-1a2b"]);
  for (const env of [{}, { ANDROID_SERIAL: "shared" }]) {
    const r = run(["status"], env, 1);
    assert.match(r.out, /--goggles/);
    for (const field of ["tinkerglass-3c4d", "tinkerglass-1a2b", "t:21", "t:22", "1.0.21", "1.0.22", "01.00.1600"]) assert.ok(r.out.includes(field), r.out);
    assert.deepEqual(r.calls.sort(), list.calls);
  }
  for (const flags of [["--goggles", "tinkerglass-1a2b"], ["--goggles=1A2B"], ["--goggles=t:22"], []]) {
    const r = shell(flags, { ANDROID_SERIAL: "shared", TG_GOGGLES: flags.length ? "3c4d" : "1a2b" });
    assert.match(r.out, /selected 22/);
    assert.ok(r.calls.every(c => c === "-t 21 probe" || c.startsWith("-t 22 ")), r.calls.join("\n"));
    assert.deepEqual(r.calls.filter(c => c.endsWith(" probe")).sort(), list.calls);
  }
  assert.ok(shell(["--goggles=3c4d"]).calls.includes("-t 21 shell -T"));
  const missing = run(["mod", "installed", "--goggles=ffff", "--adb"], {}, 1);
  assert.deepEqual(missing.calls.sort(), list.calls, "mod installed probes the named pair before opening a link");
  for (const flags of [["--serial=unique"], []]) {
    const r = shell(flags, { ANDROID_SERIAL: "unique", SECOND: "unique" });
    assert.ok(r.calls.every(c => c.startsWith("-s unique ") || c.startsWith("-t 22 ")), r.calls.join("\n"));
  }
  for (const flags of [["--goggles"], ["--goggles=1a2b", "--serial=shared"], ["--goggles=t:23"], ["--goggles=ffff"]])
    assert.ok(run(["status", ...flags], {}, 1).calls.every(c => c.endsWith(" probe")));
  writeFileSync(join(root, "22/sys/class/net/wlan1/address"), "02:00:00:00:3c:4d\n");
  assert.ok(run(["status", "--goggles=3c4d"], {}, 1).calls.every(c => c.endsWith(" probe")));
  writeFileSync(join(root, "22/sys/class/net/wlan1/address"), "invalid\n");
  assert.match(run(["goggles"]).out, /tinkerglass-dead/);
  writeFileSync(join(root, "22/install_id"), "vendor 12345c67\n");
  rmSync(join(root, "22/sys/class/net/wlan1"), { recursive: true });
  const saved = join(root, "22/device_id");
  writeFileSync(saved, "1a2b\n");
  assert.match(run(["goggles"]).out, /tinkerglass-1a2b/);
  writeFileSync(join(root, "22/install_id"), "vendor 1234abcd\n");
  mkdirSync(join(root, "22/sys/class/net/wlan1/phy80211"), { recursive: true });
  writeFileSync(join(root, "22/sys/class/net/wlan1/address"), "02:00:00:00:3c:4d\n");
  assert.match(shell(["--goggles=1a2b"]).out, /selected 22/);
  writeFileSync(saved, "1a2bbad\n");
  assert.doesNotMatch(run(["goggles"]).out, /tinkerglass-1a2b/);
});

test("a transport identified once is used without a probe, and probed again once its facts changed", { skip: process.platform === "win32" }, () => {
  const { root, run, shell: shellIn } = twoPairs();
  const cache = { XDG_CACHE_HOME: join(root, "cache") };
  assert.deepEqual(run(["goggles"], cache).calls.sort(), ["-t 21 probe", "-t 22 probe"]);
  // the probes, the guard of a cached transport, and the start of the link server (the staging of its binary
  // between them is not what this test is about)
  const steps = (calls: string[]) => calls.filter((c) => / (probe|guard)$/.test(c) || c.endsWith(" shell -T"));
  const shell = (name: string, env: Record<string, string> = cache) => {
    const r = shellIn([`--goggles=${name}`], env);
    return { ...r, steps: steps(r.calls) };
  };
  for (const [name, t] of [["1a2b", "22"], ["3c4d", "21"], ["t:22", "22"]]) {
    const r = shell(name);
    assert.match(r.out, new RegExp(`selected ${t}`));
    assert.deepEqual(r.steps, [`-t ${t} guard`, `-t ${t} shell -T`]);
  }
  // a reboot (or another pair on the transport): the first command does not run, the pairs are probed again
  writeFileSync(join(root, "22/boot_id"), "boot-22b\n");
  let r = shell("1a2b");
  assert.match(r.out, /selected 22/);
  assert.deepEqual(r.steps.sort(), ["-t 21 probe", "-t 22 guard", "-t 22 probe", "-t 22 shell -T"]);
  assert.deepEqual(shell("1a2b").steps, ["-t 22 guard", "-t 22 shell -T"]);
  // enforcing again: probed, its firmware read by connected() (the server makes it permissive), not remembered
  writeFileSync(join(root, "22/enforce"), "1\n");
  r = shell("1a2b");
  assert.ok(r.calls.includes("-t 22 probe") && r.calls.some((c) => c.startsWith("-t 22 shell getprop")), r.calls.join("\n"));
  assert.ok(shell("1a2b").calls.includes("-t 22 probe"));
  // a name that moved to the other pair is not taken from the cache
  writeFileSync(join(root, "22/enforce"), "0\n");
  shell("1a2b");
  writeFileSync(join(root, "21/device_id"), "1a2b\n");
  writeFileSync(join(root, "22/device_id"), "3c4d\n");
  r = shell("1a2b");
  assert.match(r.out, /selected 21/);
  assert.ok(r.calls.every((c) => c === "-t 22 guard" || c.endsWith(" probe") || c.startsWith("-t 21 ")), r.calls.join("\n"));
  // one device without a name: the cached transport, by its serial
  const single = { ...cache, ANDROID_SERIAL: "unique", SECOND: "unique" };
  assert.ok(shellIn([], single).calls.includes("-t 22 probe"));
  assert.deepEqual(steps(shellIn([], single).calls), ["-s unique guard", "-s unique shell -T"]);
});
