import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { tmpDir } from "../../leftovers.ts";
import { registerHooks } from "node:module";
import { test } from "node:test";
import { device } from "../../core/src/contract.ts";
import { commands } from "../src/registry.ts";

test("tg adb --serial opens only the matching DJI USB device, never a fallback", async () => {
  process.env.ADB = join(tmpDir("no-adb-"), "missing");
  delete process.env.TG_GOGGLES;
  delete process.env.ANDROID_SERIAL;
  await import("../src/commands.ts");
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
    const adb = async (serial: string) => commands.adb.run({ cmd: "adb", pos: [], json: false,
      flags: new Map([["serial", serial]]) }, () => {});
    await assert.rejects(adb("chosen"), { message: "opened chosen" });
    await assert.rejects(adb("missing"), /no DJI USB device matches/);
    await assert.rejects(async () => commands.adb.run({ cmd: "adb", pos: [], json: false, flags: new Map() }, () => {}), /several DJI USB devices/);
  } finally {
    hook.deregister();
  }
});

test("CLI lists and selects duplicate-serial goggles without connecting to the other pair", { skip: process.platform === "win32" }, () => {
  const root = tmpDir("goggles-"), adb = join(root, "adb"), log = join(root, "log");
  for (const id of [21, 22]) {
    const dir = join(root, String(id));
    mkdirSync(join(dir, "sys/class/net/wlan1/wireless"), { recursive: true });
    writeFileSync(join(dir, "sys/class/net/wlan1/address"), `02:00:00:00:${id === 21 ? "A4:31" : "13:B7"}\n`);
    writeFileSync(join(dir, "index"), `tinkerglass-index 1\nversion 1.0.${id}\n`);
    writeFileSync(join(dir, "install_id"), "1 1234dead\n");
  }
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
case "$4" in
  *'/sys/class/net/'*)
    echo "$1 $2 probe" >> "$ADB_LOG"
    getprop() { echo 10.00.67.17; }
    eval "$(printf '%s' "$4" | sed 's|/sys/class/net|./sys/class/net|g;s|${device.paths.current}/index|./index|g;s|${device.paths.state}/install_id|./install_id|g;s|${device.paths.data}/network/|./|g;s|${device.paths.ui_binary}|./index|g')" ;;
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
  const run = (args: string[], env = {}, expected = 0) => {
    writeFileSync(log, "");
    const r = spawnSync(process.execPath, [join(import.meta.dirname, "../src/main.ts"), ...args], {
      encoding: "utf8", env: { ...process.env, ADB: adb, FIXTURE: root, ADB_LOG: log, ANDROID_SERIAL: "", TG_GOGGLES: "", ...env },
    });
    assert.equal(r.status, expected, `${args}: ${r.stdout} ${r.stderr}`);
    return { out: r.stdout, calls: readFileSync(log, "utf8").trim().split("\n").filter(Boolean) };
  };
  const list = run(["goggles", "--json"]);
  assert.deepEqual(list.calls.sort(), ["-t 21 probe", "-t 22 probe"]);
  assert.deepEqual(JSON.parse(list.out).goggles.map((g: { name: string }) => g.name), ["tinkerglass-a431", "tinkerglass-13b7"]);
  for (const env of [{}, { ANDROID_SERIAL: "shared" }]) {
    const r = run(["status"], env, 1);
    assert.match(r.out, /--goggles/);
    for (const field of ["tinkerglass-a431", "tinkerglass-13b7", "t:21", "t:22", "1.0.21", "1.0.22", "01.00.1600"]) assert.ok(r.out.includes(field), r.out);
    assert.deepEqual(r.calls.sort(), list.calls);
  }
  for (const flags of [["--goggles", "tinkerglass-13b7"], ["--goggles=13B7"], ["--goggles=t:22"], []]) {
    const r = run(["dev", "shell", "true", ...flags], { ANDROID_SERIAL: "shared", TG_GOGGLES: flags.length ? "a431" : "13b7" });
    assert.match(r.out, /selected 22/);
    assert.ok(r.calls.every(c => c === "-t 21 probe" || c.startsWith("-t 22 ")), r.calls.join("\n"));
    assert.deepEqual(r.calls.filter(c => c.endsWith(" probe")).sort(), list.calls);
  }
  assert.ok(run(["dev", "shell", "--goggles=a431"]).calls.includes("-t 21 shell -t"));
  for (const flags of [["--serial=unique"], []]) {
    const r = run(["dev", "shell", "true", ...flags], { ANDROID_SERIAL: "unique", SECOND: "unique" });
    assert.ok(r.calls.every(c => c.startsWith("-s unique ")));
  }
  for (const flags of [["--goggles"], ["--goggles=13b7", "--serial=shared"], ["--goggles=t:23"], ["--goggles=ffff"]])
    assert.ok(run(["status", ...flags], {}, 1).calls.every(c => c.endsWith(" probe")));
  writeFileSync(join(root, "22/sys/class/net/wlan1/address"), "02:00:00:00:a4:31\n");
  assert.ok(run(["status", "--goggles=a431"], {}, 1).calls.every(c => c.endsWith(" probe")));
  writeFileSync(join(root, "22/sys/class/net/wlan1/address"), "invalid\n");
  assert.match(run(["goggles"]).out, /tinkerglass-dead/);
  writeFileSync(join(root, "22/install_id"), "vendor 12345c67\n");
  rmSync(join(root, "22/sys/class/net/wlan1"), { recursive: true });
  const saved = join(root, "22/device_id");
  writeFileSync(saved, "13b7\n");
  assert.match(run(["goggles"]).out, /tinkerglass-13b7/);
  writeFileSync(join(root, "22/install_id"), "vendor 1234abcd\n");
  mkdirSync(join(root, "22/sys/class/net/wlan1/phy80211"), { recursive: true });
  writeFileSync(join(root, "22/sys/class/net/wlan1/address"), "02:00:00:00:a4:31\n");
  assert.match(run(["dev", "shell", "true", "--goggles=13b7"]).out, /selected 22/);
  writeFileSync(saved, "13b7bad\n");
  assert.doesNotMatch(run(["goggles"]).out, /tinkerglass-13b7/);
});
