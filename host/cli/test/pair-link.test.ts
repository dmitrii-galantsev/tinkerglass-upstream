// `tg --goggles NAME` while adbd hangs or closes: the named pair's USB link answers instead.
import assert from "node:assert/strict";
import { chmodSync, writeFileSync } from "node:fs";
import { registerHooks } from "node:module";
import { join } from "node:path";
import { after, test } from "node:test";
import { device, devPath } from "../../core/src/contract.ts";
import { ClientMessage, Code, PowerAction, ServerMessage, TgdStatus, type Response } from "../../core/src/gen/tinkerglass-control.ts";
import { frame, FrameReader, PROTOCOL, USB_CLASS, USB_LINK_PROTOCOL, USB_SUBCLASS } from "../../core/src/link.ts";
import { tmpDir } from "../../leftovers.ts";

const ID_FILE = devPath("data", `${device.network.mod}/${device.network.id_file}`);

/** A pair in the tinkerglass USB mode whose core.link answers hello, status, file reads and power. */
class FakePair {
  power: PowerAction | null = null;
  opened = 0;
  private reader = new FrameReader();
  private out: Uint8Array[] = [];
  private wake: (() => void) | null = null;
  private released = false;
  constructor(readonly name: string, readonly version = "1.0.0") {}

  private answer(m: ServerMessage) { this.out.push(frame(ServerMessage.encode(m).finish())); this.wake?.(); }
  private respond(id: number, body: Response["body"]) { this.answer({ body: { $case: "response", value: { id, code: Code.OK, message: "", body } } }); }

  private request(id: number, r: NonNullable<ClientMessage["body"]> & { $case: "request" }) {
    const body = r.value.body;
    if (body?.$case === "status") {
      const tgdStatus = { ...TgdStatus.decode(new Uint8Array()), tgd: this.version, installed: true, version: this.version, dir: `v${this.version}-abc` };
      this.respond(id, { $case: "status", value: { version: "1.0.0", apps: [], tgdStatus, nowMs: 0 } });
      return;
    }
    if (body?.$case === "power") {
      this.power = body.value.action;
      this.respond(id, undefined);
      return;
    }
    if (body?.$case === "readFile") {
      const known = body.value.path === ID_FILE;
      const data = new TextEncoder().encode(known ? `${this.name}\n` : "");
      this.respond(id, { $case: "file", value: { exists: known, size: data.length, offset: 0, data } });
      return;
    }
    this.respond(id, undefined);
  }

  usb() {
    const alt = { interfaceClass: USB_CLASS, interfaceSubclass: USB_SUBCLASS, interfaceProtocol: USB_LINK_PROTOCOL,
      endpoints: [{ direction: "in", type: "bulk", endpointNumber: 1, packetSize: 512 }, { direction: "out", type: "bulk", endpointNumber: 2, packetSize: 512 }] };
    const configuration = { interfaces: [{ interfaceNumber: 9, claimed: false, alternates: [alt] }] };
    return {
      vendorId: device.usb.vid, productId: device.usb.pid, opened: false, configuration, configurations: [configuration],
      open: async () => { this.opened++; },
      close: async () => {},
      selectConfiguration: async () => {},
      claimInterface: async () => { this.released = false; },
      releaseInterface: async () => { this.released = true; this.wake?.(); },
      transferOut: async (_ep: number, data: Uint8Array) => {
        for (const f of this.reader.push(new Uint8Array(data))) {
          const m = ClientMessage.decode(f.payload).body;
          if (m?.$case === "hello") this.answer({ body: { $case: "welcome", value: { protocol: PROTOCOL, version: "1.0.0" } } });
          if (m?.$case === "request") this.request(m.value.id, m);
        }
        return { status: "ok", bytesWritten: data.length };
      },
      transferIn: async () => {
        while (!this.out.length && !this.released) await new Promise<void>((r) => { this.wake = r; });
        const d = this.out.shift();
        if (!d) return { status: "stall" };
        return { status: "ok", data: new DataView(d.buffer, d.byteOffset, d.byteLength) };
      },
    };
  }
}

// adb.ts reads $ADB once: one fake whose behaviour the `mode` file beside it picks.
// hang: adbd that stopped answering; closed: adb still lists the pair and every shell ends "error: closed".
const dir = tmpDir("pair-link-");
const adb = join(dir, "adb");
writeFileSync(adb, `#!/bin/sh
[ "$1" = version ] && exit 0
read -r mode < ${JSON.stringify(join(dir, "mode"))}
[ "$mode" = hang ] && exec sleep 30
for x; do [ "$x" = shell ] && { echo 'error: closed' >&2; exit 1; }; done
echo 'List of devices attached'
echo 'S device usb:1-2 transport_id:7'
`);
chmodSync(adb, 0o755);
process.env.ADB = adb;
delete process.env.TG_GOGGLES;
delete process.env.ANDROID_SERIAL;

const usb = `export class WebUSB { async getDevices() { return globalThis.tgFakeUsb.map((p) => p.usb()); } }`;
const hook = registerHooks({ resolve(specifier, context, next) {
  return specifier === "usb" ? { url: `data:text/javascript,${encodeURIComponent(usb)}`, shortCircuit: true } : next(specifier, context);
} });
after(() => hook.deregister());

async function tg(mode: "hang" | "closed", pairs: FakePair[], ...argv: string[]) {
  writeFileSync(join(dir, "mode"), `${mode}\n`);
  (globalThis as { tgFakeUsb?: FakePair[] }).tgFakeUsb = pairs;
  const { main } = await import("../src/cli.ts");
  const said: string[] = [];
  const code = await main(argv, (text) => { said.push(text); });
  return { code, said: said.join("\n") };
}

test("tg --goggles NAME status answers over that pair's link while adbd hangs", { timeout: 20_000 }, async () => {
  const other = new FakePair("aaaa"), named = new FakePair("beef", "2.0.0");
  const r = await tg("hang", [other, named], "--goggles", "tinkerglass-beef", "status");
  assert.equal(r.code, 0, r.said);
  assert.match(r.said, /2\.0\.0/);
  assert.doesNotMatch(r.said, /1\.0\.0/);
  assert.equal(other.power, null);
});

test("tg --goggles NAME reboot reboots that pair, not the other, while adb says error: closed", { timeout: 20_000 }, async () => {
  const other = new FakePair("aaaa"), named = new FakePair("beef");
  const r = await tg("closed", [other, named], "--goggles", "beef", "reboot");
  assert.equal(r.code, 0, r.said);
  assert.equal(named.power, PowerAction.REBOOT);
  assert.equal(other.power, null);
});

test("a pair that is not on USB is still looked for over ADB, and no other pair is touched", { timeout: 20_000 }, async () => {
  const other = new FakePair("aaaa");
  const r = await tg("closed", [other], "--goggles", "beef", "reboot");
  assert.equal(r.code, 1);
  assert.doesNotMatch(r.said, /rebooting/);
  assert.equal(other.power, null);
});

test("--goggles t:N goes to ADB without opening a USB link", { timeout: 20_000 }, async () => {
  const named = new FakePair("beef");
  const r = await tg("closed", [named], "--goggles", "t:7", "reboot");
  assert.equal(r.code, 1);
  assert.equal(named.opened, 0);
  assert.equal(named.power, null);
});

test("a mod's program that tg run started gets the named pair's link, or its serial, without naming it", { timeout: 20_000 }, async () => {
  const other = new FakePair("aaaa"), named = new FakePair("beef");
  (globalThis as { tgFakeUsb?: FakePair[] }).tgFakeUsb = [other, named];
  const { targetEnv } = await import("../src/adb.ts");
  const { connectCliUsb } = await import("../src/usblink.ts");
  assert.deepEqual(targetEnv({ serial: "S" }), { TG_GOGGLES: "", ANDROID_SERIAL: "S" });
  const env = targetEnv({ goggles: "tinkerglass-beef" });
  assert.deepEqual(env, { TG_GOGGLES: "beef", ANDROID_SERIAL: "" });
  Object.assign(process.env, env);
  try {
    const link = await connectCliUsb("a program");
    assert.ok(link);
    await link.power(false);
    await link.close();
  } finally {
    delete process.env.TG_GOGGLES;
    delete process.env.ANDROID_SERIAL;
  }
  assert.deepEqual([other.power, named.power], [null, PowerAction.REBOOT]);
});
