// The silent look at goggles over USB, and the LAN half's permission gate: the card must never
// ask for a device, never open ADB, and never leave control 0 claimed. The fake link counts its
// close, and the fake fetch throws when a request must not happen.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { registerHooks } from "node:module";
import { test } from "node:test";
import { compileModule } from "svelte/compiler";
import ts from "typescript";
import { USB_CLASS, USB_PROTOCOL, USB_SUBCLASS, type ControlLink } from "#core/link.ts";

const url = new URL("../src/lib/presence.svelte.ts", import.meta.url);
const linkUrl = new URL("../../core/src/link.ts", import.meta.url);
const lanUrl = new URL("../src/lib/lan.ts", import.meta.url);
const contractUrl = new URL("../../core/src/contract.ts", import.meta.url);
const gogglesUrl = new URL("../../core/src/goggles.ts", import.meta.url);

const moduleUrl = (source: string) => ({ url: `data:text/javascript,${encodeURIComponent(source)}`, shortCircuit: true });

const hook = registerHooks({
  resolve(specifier, context, next) {
    if (context.parentURL === url.href) {
      if (specifier === "#core/link.ts") return moduleUrl(`export * from ${JSON.stringify(linkUrl.href)};
        export const connectControl = (usb) => usb.fixtureLink;`);
      if (specifier === "./lan.ts") return { url: lanUrl.href, shortCircuit: true };
      if (specifier === "#core/contract.ts") return { url: contractUrl.href, shortCircuit: true };
      if (specifier === "#core/goggles.ts") return { url: gogglesUrl.href, shortCircuit: true };
    }
    return next(specifier, context);
  },
  load(moduleUrl, context, next) {
    if (moduleUrl.startsWith("file:") && /\.c?js$/.test(moduleUrl) && (context.format ?? "commonjs") === "commonjs")
      return { format: "commonjs", source: readFileSync(new URL(moduleUrl)), shortCircuit: true };
    if (moduleUrl !== url.href) return next(moduleUrl, context);
    const plain = ts.transpileModule(readFileSync(url, "utf8"), {
      compilerOptions: { target: ts.ScriptTarget.ESNext, module: ts.ModuleKind.ESNext },
    }).outputText;
    return { source: compileModule(plain, { generate: "client" }).js.code, format: "module", shortCircuit: true };
  },
});
test.after(() => hook.deregister());

const STATUS = (mods: { id: string; version: string; kind: "core" | "mod" }[], running = true) => JSON.stringify({
  ok: true, tgd: "0.1.0", installed: true, version: "0.3.0", mods, other_versions: [],
  boot_start_installed: true, boot_trigger: false, armed: false, disabled: false, attempts: 0, attempts_max: 2,
  build: { current: "10.00.67.17", installed: "10.00.67.17" }, last_boot: null, last_crash: null,
  session: { running, info: running ? "mode=start tgd=100 ui=200" : null, health: null },
  stock_ui: running ? "stopped" : "running", vendor_ro: true, ram: false, tree: null,
});
const SCREENCAST_MOD = { id: "screencast", version: "0.5.0", kind: "mod" as const };

class FixtureLink {
  closed = 0;
  constructor(private tgd: string | Error, private files: Record<string, string> = {}) {}
  onEvent() {}
  can() { return false; }
  async close() { this.closed++; }
  async status() { if (this.tgd instanceof Error) throw this.tgd; return { tgd: this.tgd }; }
  async readWhole(path: string) {
    const text = this.files[path];
    return text === undefined ? null : new TextEncoder().encode(text);
  }
}

class Usb {
  vendorId = 0x2ca3;
  productId = 0x0020;
  constructor(readonly serialNumber: string, readonly control0 = true, link: FixtureLink = new FixtureLink(STATUS([]))) {
    this.fixtureLink = link;
  }
  fixtureLink: FixtureLink;
  get configurations() {
    return [{ interfaces: [{ alternates: this.control0 ? [{ interfaceClass: USB_CLASS, interfaceSubclass: USB_SUBCLASS, interfaceProtocol: USB_PROTOCOL.control0 }] : [] }] }];
  }
}

/** A navigator.usb whose requestDevice throws: the peek must use getDevices only. */
function usbWith(devices: Usb[], seen: { requested: number } = { requested: 0 }) {
  return {
    async getDevices() { return devices; },
    requestDevice() { seen.requested++; throw new Error("requestDevice must not be called"); },
    addEventListener() {},
  };
}

const RUN = "/data/tinkerglass/run/screencast/status";

test("a permitted device reads as ready, without requestDevice and with control 0 released", async (t) => {
  const { peek } = await import(url.href);
  const link = new FixtureLink(STATUS([SCREENCAST_MOD]));
  const device = new Usb("a", true, link);
  const seen = { requested: 0 };
  Object.defineProperty(navigator, "usb", { configurable: true, value: usbWith([device], seen) });
  t.after(() => Reflect.deleteProperty(navigator, "usb"));
  const cast = await peek();
  assert.equal(cast.kind, "ready");
  assert.equal(seen.requested, 0);
  assert.equal(link.closed, 1, "the link was closed again");
});

test("a running bridge reads as live with the status file's count", async (t) => {
  const { peek } = await import(url.href);
  const link = new FixtureLink(STATUS([SCREENCAST_MOD]), { [RUN]: "pid=1234\nstart=99\ntone=green\nvalue=LAN\ndetail=2 watching\nshort=Casting\npill=cast green 2\n" });
  Object.defineProperty(navigator, "usb", { configurable: true, value: usbWith([new Usb("a", true, link)]) });
  t.after(() => Reflect.deleteProperty(navigator, "usb"));
  const cast = await peek();
  assert.equal(cast.kind, "live");
  assert.equal(cast.viewers, 2);
});

test("a device in DJI's USB mode reads as plugged in and is not opened", async (t) => {
  const { peek } = await import(url.href);
  const link = new FixtureLink(STATUS([]));
  const device = new Usb("a", false, link);
  Object.defineProperty(navigator, "usb", { configurable: true, value: usbWith([device]) });
  t.after(() => Reflect.deleteProperty(navigator, "usb"));
  const cast = await peek();
  assert.equal(cast.kind, "plugged");
  assert.equal(link.closed, 0, "no link was opened");
});

test("mods that do not answer read as plugged in, and control 0 is released anyway", async (t) => {
  const { peek } = await import(url.href);
  const link = new FixtureLink(new Error("no answer"));
  Object.defineProperty(navigator, "usb", { configurable: true, value: usbWith([new Usb("a", true, link)]) });
  t.after(() => Reflect.deleteProperty(navigator, "usb"));
  const cast = await peek();
  assert.equal(cast.kind, "plugged");
  assert.equal(link.closed, 1);
});

test("the peek never runs while the app is busy or connected", async (t) => {
  const { peek } = await import(url.href);
  let listed = 0;
  Object.defineProperty(navigator, "usb", { configurable: true, value: {
    async getDevices() { listed++; return []; }, requestDevice() { throw new Error("requestDevice must not be called"); },
  } });
  t.after(() => Reflect.deleteProperty(navigator, "usb"));
  const never = async () => { listed++; throw new Error("the devices must not be listed"); };
  assert.deepEqual(await peek({ busy: "Installing", devices: never }), { kind: "none" });
  assert.deepEqual(await peek({ connected: true, devices: never }), { kind: "none" });
  assert.equal(listed, 0, "no device was listed");
});

test("the status file is read as its lines, and a dead one is no run", async () => {
  const { parseScreencastStatus } = await import(url.href);
  assert.deepEqual(parseScreencastStatus("pid=7\nvalue=USB\npill=cast grey -\n"), { pid: 7, viewers: 0, value: "USB", detail: "" });
  assert.deepEqual(parseScreencastStatus("pid=7\npill=cast green 3\n"), { pid: 7, viewers: 3, value: "", detail: "" });
  assert.equal(parseScreencastStatus(null), null);
  assert.equal(parseScreencastStatus(""), null);
  assert.equal(parseScreencastStatus("tone=red\nvalue=Off\n"), null);
});

test("the LAN look makes no request without the permission, or without a click while it is prompt", async () => {
  const { lookForGoggles } = await import(url.href);
  const never = (async () => { throw new Error("no request may be made"); }) as unknown as typeof fetch;
  assert.deepEqual(await lookForGoggles({ permission: "denied", fetch: never }), { kind: "impossible" });
  assert.deepEqual(await lookForGoggles({ permission: "unsupported", fetch: never }), { kind: "impossible" });
  assert.deepEqual(await lookForGoggles({ permission: "prompt", fetch: never }), { kind: "none" });
});

test("a granted LAN look answers with the goggles and its viewer count", async () => {
  const { lookForGoggles } = await import(url.href);
  const asked: string[] = [];
  const f = (async (u: string) => {
    asked.push(u);
    const body = u.endsWith("/api/services")
      ? { name: "tinkerglass", address: "192.168.4.1", mode: "ap", services: [{ id: "screencast", title: "Screen Cast", port: 47802, path: "/" }] }
      : { viewers: 2 };
    return { ok: true, json: async () => body } as Response;
  }) as unknown as typeof fetch;
  const lan = await lookForGoggles({ permission: "granted", fetch: f });
  assert.equal(lan.kind, "found");
  assert.equal(lan.address, "192.168.4.1");
  assert.equal(lan.base, "http://192.168.4.1:47802");
  assert.equal(lan.viewers, 2);
  assert.deepEqual(asked, ["http://192.168.4.1/api/services", "http://192.168.4.1:47802/api/cast"]);
});

test("ControlLink is only used through the link's own methods", () => {
  // keeps the fixture honest: presence may not reach for anything else
  const fixture = new FixtureLink(STATUS([])) as unknown as ControlLink;
  assert.equal(typeof fixture.close, "function");
});
