import assert from "node:assert/strict";
import { spawn, spawnSync, type ChildProcessWithoutNullStreams } from "node:child_process";
import { EventEmitter } from "node:events";
import { connect, createServer, type AddressInfo, type Socket } from "node:net";
import { PassThrough } from "node:stream";
import { registerHooks } from "node:module";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { device } from "../../core/src/contract.ts";
import { readyLine, socketPipe } from "../src/adb.ts";
import { frame } from "../../core/src/duml.ts";
import { main } from "../src/cli.ts";

test("tg adb --serial opens only the matching DJI USB device, never a fallback", async () => {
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
    const adb = async (serial: string) => {
      const said: string[] = [];
      const code = await main(["adb", `--serial=${serial}`], (text) => { said.push(text); });
      return { code, said: said.at(-1) ?? "" };
    };
    assert.deepEqual(await adb("chosen"), { code: 1, said: "error: opened chosen" });
    const missing = await adb("missing");
    assert.equal(missing.code, 1);
    assert.match(missing.said, /no DJI USB device matches/);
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
  for (const token of ["on", "off", "status", "--serial", "--bundle", "--pr"]) {
    assert.ok(help.text.includes(token), `missing ${token} in:\n${help.text}`);
  }
  assert.equal((await runCli("dev", "permissive", "bogus")).code, 1);
});

test("a failed `adb devices` is an error, not an empty list", { skip: process.platform === "win32" }, () => {
  const url = new URL("../src/adb.ts", import.meta.url).href;
  const p = spawnSync(process.execPath, ["--import", "tsx", "--input-type=module", "-e",
    `const { adbDevices } = await import(${JSON.stringify(url)}); await adbDevices().then(() => console.log("listed"), (e) => console.log(e.message));`],
    { env: { ...process.env, ADB: "false" }, encoding: "utf8", timeout: 20000 });
  assert.match(p.stdout, /^adb devices failed: exit 1/, p.stderr);
});

/** `connectDevice(...args)` with an adb that lists `lines`; each device's boot ID is "boot-" and its port or serial. */
function connectAmong(lines: string[], args: (string | null | undefined)[], env: NodeJS.ProcessEnv = {}): string {
  const dir = mkdtempSync(join(tmpdir(), "tg-adb-"));
  try {
    writeFileSync(join(dir, "adb"), `#!/bin/sh
case "$1" in
version) exit 0 ;;
devices) printf 'List of devices attached\\n%s\\n\\n' "$LINES_"; exit 0 ;;
esac
case "$3 $4" in
"get-state ") echo device; exit 0 ;;
*boot_id*) echo "boot-$2" ;;
*ro.dji*) [ "$2" = phone ] || echo 10.00.67.17 ;;
*getprop*) [ "$2" = phone ] && echo raven || echo e3t_zv902 ;;
esac
echo "__tg_rc=0"
`, { mode: 0o755 });
    const url = new URL("../src/adb.ts", import.meta.url).href;
    const p = spawnSync(process.execPath, ["--import", "tsx", "--input-type=module", "-e",
      `const { connectDevice } = await import(${JSON.stringify(url)});
       const args = JSON.parse(process.env.ARGS_).map((a) => a === "" ? undefined : a);
       await connectDevice(...args).then((d) => console.log("connected", d.serial), (e) => console.log(e.message));`],
      { env: { ...process.env, ANDROID_SERIAL: undefined, ADB: join(dir, "adb"), LINES_: lines.join("\n"), ARGS_: JSON.stringify(args.map((a) => a === undefined ? "" : a)), ...env }, encoding: "utf8", timeout: 20000 });
    return p.stdout.trim() || p.stderr;
  } finally { rmSync(dir, { recursive: true, force: true }); }
}

test("the goggles are picked among ADB devices, never a phone; two pairs need a name, or the boot they are known by", { skip: process.platform === "win32" }, () => {
  const phone = "phone          device usb:5-1.2 product:raven model:Pixel_6_Pro device:raven transport_id:1";
  const one = "G1             device usb:5-1.1 product:e3t_zv902 model:E3T device:e3t_zv902 transport_id:2";
  const n3 = "N3             device usb:5-1.3 product:e3t_zv300 model:E3T device:e3t_zv300 transport_id:3";
  const same = (port: string) => `0123456789ABCDE device usb:${port} product:e3t_zv902 model:E3T device:e3t_zv902 transport_id:4`;
  const among = (lines: string[], ...args: (string | null | undefined)[]) => connectAmong(lines, args);
  assert.equal(among([phone, one]), "connected G1");
  assert.equal(among(["tablet unauthorized usb:5-4 transport_id:9", one]), "connected G1");
  assert.match(among([phone]), /^no goggles among the ADB devices: .*tg adb.*, or name it with --serial=<serial> \(adb has Pixel_6_Pro phone at usb:5-1\.2\)$/);
  assert.equal(among([]), "no ADB device: connect the goggles and run tg adb to enable ADB");
  assert.equal(among(["G1 device"]), "connected G1", "an adb that says nothing about it");
  assert.match(among([phone], undefined, "zv902"), /^no goggles among the ADB devices/, "tg adb, whose goggles are not back yet");
  const unknown = "X1             device usb:5-1.4 product:zv999 model:X device:zv999 transport_id:5";
  assert.match(among([phone, unknown]), /^no goggles among the ADB devices/);
  assert.equal(among([phone, unknown], undefined, "zv902"), "connected X1", "goggles that only the handshake knows");
  assert.equal(among([phone, unknown], "X1"), "connected X1");
  assert.match(among([one, phone, n3]), /^several goggles on ADB \(E3T G1 at usb:5-1\.1; E3T N3 at usb:5-1\.3\): --serial must name one/);
  assert.equal(among([one, phone, n3], "N3"), "connected N3");
  assert.equal(among([one, phone, n3], undefined, undefined, "boot-N3"), "connected N3", "a reconnect finds its pair");
  assert.equal(among([one, n3], undefined, undefined, "boot-other"), "the goggles connected at the start are not on ADB");
  assert.equal(among([phone, n3], undefined, undefined, "boot-G1"), "the goggles connected at the start are not on ADB", "also with one pair left");
  assert.equal(among([phone, n3], undefined, undefined, "boot-N3"), "connected N3");
  assert.equal(among([n3], "N3", undefined, "boot-G1"), "the goggles connected at the start are not on ADB");
  // a reconnect that does not know which goggles it had: only what is alone, or named
  assert.equal(among([phone, n3]), "connected N3", "at the start the phone is no matter");
  assert.match(among([phone, n3], undefined, undefined, null), /^which goggles this command began with is not known, and adb has 2 devices \(Pixel_6_Pro phone at usb:5-1\.2; E3T N3 at usb:5-1\.3\): connect only those goggles, or name them with --serial=<serial>$/);
  assert.equal(among([n3], undefined, undefined, null), "connected N3");
  assert.equal(among([phone, n3], "N3", undefined, null), "connected N3");
  assert.match(among([phone], undefined, undefined, null), /^no goggles among the ADB devices/);
  assert.match(among([same("5-1.1"), same("5-1.3")], "0123456789ABCDE"), /several goggles on ADB .*usb:5-1\.1.*usb:5-1\.3/);
  assert.equal(among([same("5-1.1"), same("5-1.3")], undefined, undefined, "boot-usb:5-1.3"), "connected usb:5-1.3", "two pairs with one serial");
  assert.equal(among([same("5-1.1"), same("5-1.3")], "usb:5-1.3"), "connected usb:5-1.3");
  assert.equal(connectAmong([one, n3], [], { ANDROID_SERIAL: "N3" }), "connected N3");
});
