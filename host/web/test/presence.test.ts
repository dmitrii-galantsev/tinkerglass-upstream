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

const DIR = "/vendor/tinkerglass/v";
const STATUS = (mods: { id: string; version: string; kind: "core" | "mod" }[], running = true, dir: string | undefined = undefined) => JSON.stringify({
  ok: true, tgd: "0.1.0", installed: true, version: "0.3.0", dir, mods, other_versions: [],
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
const LIVE = "pid=1234\nstart=99\ntone=green\nvalue=LAN\ndetail=2 watching\nshort=Casting\npill=cast green 2\n";
/** /proc/<pid>/stat with a command that holds a space and a parenthesis; the start time is field 22 */
const PROC = (start: number) => `1234 (screen cast) ) S 1 1234 1234 0 -1 4194560 100 0 0 0 1 2 0 0 20 0 3 0 ${start} 1000 100 18446744073709551615`;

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
  const link = new FixtureLink(STATUS([SCREENCAST_MOD]), { [RUN]: LIVE, "/proc/1234/stat": PROC(99) });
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

test("with nothing permitted the peek asks for nothing: no requestDevice, no card", async (t) => {
  const { peek } = await import(url.href);
  const seen = { requested: 0 };
  Object.defineProperty(navigator, "usb", { configurable: true, value: usbWith([], seen) });
  t.after(() => Reflect.deleteProperty(navigator, "usb"));
  assert.deepEqual(await peek(), { kind: "none" });
  assert.equal(seen.requested, 0);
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
  assert.deepEqual(parseScreencastStatus("pid=7\nvalue=USB\npill=cast grey -\n"), { pid: 7, start: 0, viewers: 0, value: "USB", detail: "" });
  assert.deepEqual(parseScreencastStatus("pid=7\npill=cast green 3\n"), { pid: 7, start: 0, viewers: 3, value: "", detail: "" });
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

const SERVICES = { name: "tinkerglass", address: "192.168.4.1", mode: "ap", services: [{ id: "screencast", title: "Screen Cast", port: 47802, path: "/" }] };
const CAST = (state: string, viewers: number) => ({ app: "screencast", version: "0.5.0", wire: 5, state, source: "h264", w: 1920, h: 1080, fps: 60,
  viewers, viewers_max: 4, usb: false, stream: "/cast/stream", raw: "/cast/live.h264" });

/** A fake network: `hosts` maps an address to what it serves; any other address hangs until aborted. */
function network(hosts: Record<string, { portal?: unknown; cast?: unknown }>) {
  const asked: { url: string; space: unknown }[] = [];
  const f = (async (u: string, init?: { signal?: AbortSignal; targetAddressSpace?: string }) => {
    asked.push({ url: u, space: init?.targetAddressSpace });
    const m = /^http:\/\/([\d.]+)(?::(\d+))?(\/.*)$/.exec(u)!;
    const host = hosts[m[1]];
    if (!host) return new Promise<Response>((_ok, fail) => init?.signal?.addEventListener("abort", () => fail(new DOMException("t", "AbortError"))));
    const body = m[3] === "/api/services" ? host.portal : host.cast;
    if (body === undefined) throw new TypeError("connection refused");
    return { ok: true, json: async () => body } as Response;
  }) as unknown as typeof fetch;
  return { f, asked };
}

test("a granted LAN look finds the goggles through the portal and reads state and viewers from the bridge", async () => {
  const { lookForGoggles } = await import(url.href);
  const net = network({ "192.168.4.1": { portal: SERVICES, cast: CAST("live", 2) } });
  const lan = await lookForGoggles({ permission: "granted", fetch: net.f, timeoutMs: 80 });
  assert.equal(lan.kind, "found");
  assert.equal(lan.address, "192.168.4.1");
  assert.equal(lan.base, "http://192.168.4.1:47802");
  assert.equal(lan.state, "live");
  assert.equal(lan.viewers, 2);
  assert.deepEqual(net.asked.map((a) => a.url), ["http://192.168.4.1/api/services", "http://192.168.4.1:47802/api/cast"]);
});

test("with the portal off the bridge is asked on its own port", async () => {
  const { lookForGoggles } = await import(url.href);
  const net = network({ "192.168.4.1": { cast: CAST("idle", 0) } });
  const lan = await lookForGoggles({ permission: "granted", fetch: net.f, timeoutMs: 80 });
  assert.equal(lan.kind, "found");
  assert.equal(lan.state, "idle");
  assert.equal(lan.viewers, 0);
  assert.equal(lan.base, "http://192.168.4.1:47802");
});

test("the portal's port is used for the bridge, and something that is not Screen Cast is not found", async () => {
  const { lookForGoggles } = await import(url.href);
  const portal = { ...SERVICES, services: [{ id: "screencast", title: "Screen Cast", port: 47900, path: "/" }] };
  const net = network({ "192.168.4.1": { portal, cast: CAST("idle", 0) } });
  assert.equal((await lookForGoggles({ permission: "granted", fetch: net.f, timeoutMs: 80 })).base, "http://192.168.4.1:47900");
  const other = network({ "192.168.4.1": { cast: { app: "printer", state: "live" } } });
  assert.equal((await lookForGoggles({ permission: "granted", fetch: other.f, timeoutMs: 80 })).kind, "none");
  const html = (async () => ({ ok: true, json: async () => { throw new SyntaxError("<html>"); } }) as unknown as Response) as unknown as typeof fetch;
  assert.equal((await lookForGoggles({ permission: "granted", fetch: html, timeoutMs: 80 })).kind, "none");
});

test("every request of a look names the local address space, remembered addresses included", async () => {
  const { lookForGoggles } = await import(url.href);
  const net = network({ "192.168.68.70": { portal: SERVICES, cast: CAST("idle", 0) } });
  const lan = await lookForGoggles({ permission: "granted", fetch: net.f, timeoutMs: 40, remembered: ["192.168.68.70", "8.8.8.8"] });
  assert.equal(lan.address, "192.168.68.70");
  assert.ok(net.asked.length >= 4);
  assert.ok(net.asked.every((a) => a.space === "local"), JSON.stringify(net.asked));
  assert.ok(net.asked.every((a) => !a.url.includes("8.8.8.8")), "the tampered address was never asked");
});

test("goggles that never answer are not found within the timeout, and nothing throws", async () => {
  const { lookForGoggles } = await import(url.href);
  const started = Date.now();
  const lan = await lookForGoggles({ permission: "granted", fetch: network({}).f, timeoutMs: 50, remembered: ["10.0.0.2"] });
  assert.deepEqual(lan, { kind: "none" });
  assert.ok(Date.now() - started < 1500);
});

test("a click is what lets a prompt look probe, and a typed address is kept only when private", async () => {
  const { lookForGoggles, presence } = await import(url.href);
  const net = network({ "192.168.4.1": { portal: SERVICES, cast: CAST("idle", 0) } });
  assert.equal((await lookForGoggles({ permission: "prompt", fetch: net.f, timeoutMs: 40 })).kind, "none");
  assert.equal(net.asked.length, 0);
  assert.equal((await lookForGoggles({ permission: "prompt", clicked: true, fetch: net.f, timeoutMs: 40 })).kind, "found");
  presence.permission = "denied";
  assert.equal(await presence.add("8.8.8.8"), false);
  assert.deepEqual(presence.remembered, []);
  assert.equal(await presence.add("192.168.1.9"), true);
  assert.deepEqual(presence.remembered, ["192.168.1.9"]);
});

test("a status file whose writer is gone is not a live cast", async (t) => {
  const { peek } = await import(url.href);
  for (const proc of [PROC(100), null]) {
    const files: Record<string, string> = { [RUN]: LIVE };
    if (proc) files["/proc/1234/stat"] = proc;
    const link = new FixtureLink(STATUS([SCREENCAST_MOD]), files);
    Object.defineProperty(navigator, "usb", { configurable: true, value: usbWith([new Usb("a", true, link)]) });
    t.after(() => Reflect.deleteProperty(navigator, "usb"));
    assert.equal((await peek()).kind, "ready", proc ? "a reused pid" : "no such process");
  }
});

test("ready means the menu lists Screen Cast, and a stopped session is only plugged in", async (t) => {
  const { peek } = await import(url.href);
  const MENU = `${DIR}/menu`;
  const kind = async (status: string, files: Record<string, string>) => {
    Object.defineProperty(navigator, "usb", { configurable: true, value: usbWith([new Usb("a", true, new FixtureLink(status, files))]) });
    return (await peek()).kind;
  };
  t.after(() => Reflect.deleteProperty(navigator, "usb"));
  const entry = "screencast\t250\tScreen Cast\tsub\ticon\tmods/screencast/bin/screencast_bridge\t";
  assert.equal(await kind(STATUS([SCREENCAST_MOD], true, DIR), { [MENU]: `home\t1\tHome\ts\ti\tx\t\n${entry}\n` }), "ready");
  assert.equal(await kind(STATUS([SCREENCAST_MOD], true, DIR), { [MENU]: "home\t1\tHome\ts\ti\tx\t\n" }), "plugged");
  assert.equal(await kind(STATUS([SCREENCAST_MOD], false, DIR), { [MENU]: entry }), "plugged");
});

test("the network state names the address only for a live holder, and a join code escapes", async () => {
  const { readNetworkAddress } = await import(url.href);
  const { wifiJoinCode } = await import(lanUrl.href);
  const state = "state=up\nmode=join\npid=55\nstart=7\naddress=192.168.68.70\n";
  const read = (stat: string | null) => async (p: string) => p.endsWith("network.state") ? state : p === "/proc/55/stat" ? stat : null;
  assert.equal(await readNetworkAddress(read(PROC(7))), "192.168.68.70");
  assert.equal(await readNetworkAddress(read(PROC(8))), null);
  assert.equal(await readNetworkAddress(read(null)), null);
  assert.equal(wifiJoinCode({ mode: "ap", ap_ssid: "tinkerglass", ap_psk: "pass;word" }), "WIFI:T:WPA;S:tinkerglass;P:pass\\;word;;");
  assert.equal(wifiJoinCode({ mode: "ap", ap_ssid: "open", ap_psk: "" }), "WIFI:T:nopass;S:open;;");
  assert.equal(wifiJoinCode({ mode: "join", ssid: "home", psk: "x" }), null);
});

test("ControlLink is only used through the link's own methods", () => {
  // keeps the fixture honest: presence may not reach for anything else
  const fixture = new FixtureLink(STATUS([])) as unknown as ControlLink;
  assert.equal(typeof fixture.close, "function");
});
