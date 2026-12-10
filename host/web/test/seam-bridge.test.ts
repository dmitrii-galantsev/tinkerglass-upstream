// The web app's USB Watch and Join against the real fan-out bridge: the real startCast and the real
// presence reader on one side, the bridge's C (mods/screencast/test/bridge_test.c) on the other.
// Only the USB endpoint (a unix socket) and the control link's two calls are faked.
import assert from "node:assert/strict";
import { execFileSync, spawn, type ChildProcess } from "node:child_process";
import { once } from "node:events";
import { existsSync, mkdirSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { registerHooks } from "node:module";
import { connect, createServer, type Socket } from "node:net";
import { dirname, join, resolve } from "node:path";
import { setTimeout as pause } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import { compileModule } from "svelte/compiler";
import ts from "typescript";
import { Code, USB_CLASS, USB_PROTOCOL, USB_SUBCLASS, type ControlLink, type UsbInterface } from "#core/link.ts";
import { devPath } from "#core/contract.ts";
import { seam, startCast } from "#mods/screencast/web/cast.ts";
import { Health } from "#mods/screencast/web/health.ts";
import { hello, Reader } from "#mods/screencast/web/wire.ts";
import { linuxC } from "../../testing.ts";
import { tmpDir } from "../../leftovers.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "../../..");
const SCREENCAST = join(ROOT, "mods/screencast");
const TMP = tmpDir("seam-bridge-");
const BIN = join(TMP, "bridge");
const loop = "127.0.0.1";

const presenceUrl = new URL("../src/lib/presence.svelte.ts", import.meta.url);
const hook = registerHooks({
  resolve(specifier, context, next) {
    if (context.parentURL === presenceUrl.href) {
      if (specifier === "./lan.ts") return { url: new URL("../src/lib/lan.ts", import.meta.url).href, shortCircuit: true };
      if (specifier === "#core/goggles.ts") return { url: new URL("../../core/src/goggles.ts", import.meta.url).href, shortCircuit: true };
    }
    return next(specifier, context);
  },
  load(moduleUrl, context, next) {
    if (moduleUrl.startsWith("file:") && /\.c?js$/.test(moduleUrl) && (context.format ?? "commonjs") === "commonjs")
      return { format: "commonjs", source: readFileSync(new URL(moduleUrl)), shortCircuit: true };
    if (moduleUrl !== presenceUrl.href) return next(moduleUrl, context);
    const plain = ts.transpileModule(readFileSync(presenceUrl, "utf8"), {
      compilerOptions: { target: ts.ScriptTarget.ESNext, module: ts.ModuleKind.ESNext },
    }).outputText;
    return { source: compileModule(plain, { generate: "client" }).js.code, format: "module", shortCircuit: true };
  },
});
after(() => hook.deregister());

before(() => {
  const cc = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-pthread", "-I", join(SCREENCAST, "bridge"),
    "-I", join(ROOT, "device/lib/usbvideo"), "-I", join(ROOT, "device/sdk")];
  execFileSync("cc", [...cc, "-o", BIN, join(SCREENCAST, "test/bridge_test.c"), join(SCREENCAST, "bridge/fanout.c"),
    join(SCREENCAST, "bridge/net.c"), join(SCREENCAST, "bridge/net_ask.c"), join(SCREENCAST, "bridge/http.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

let runs = 0;
function goggles(port: number) {
  const dir = join(TMP, `run${runs++}`);
  const network = join(dir, "network.sh");
  mkdirSync(dir, { recursive: true });
  writeFileSync(network, `#!/bin/sh
case "$1" in
 status) printf 'state=up\\ninterface=lo\\naddress=127.0.0.1\\nlink=wifi\\nmode=ap\\npid=22\\nstart=33\\n'; echo configured=ap;;
 *) exit 1;;
esac\n`, { mode: 0o700 });
  const conf = join(dir, "screencast.conf");
  writeFileSync(conf, `port=${port}\ndiscovery=0\ndiscovery_port=1\n`);
  const env = { ...process.env, TG_CONFIG_FILE: conf, TG_NETWORK_BIN: network, TG_RUN_ROOT: dir, TG_RUN_DIR: dir };
  const log = join(dir, "bridge.log");
  const logText = () => (existsSync(log) ? readFileSync(log, "utf8") : "no log");
  const spawnBridge = (by: string, more: Record<string, string>) =>
    spawn(BIN, ["--serve"], { env: { ...env, ...more, TG_LAUNCHED_BY: by }, stdio: "ignore" });
  return {
    dir, logText, ready: join(dir, "ready"),
    status: () => (existsSync(join(dir, "status")) ? readFileSync(join(dir, "status"), "utf8") : ""),
    tap: (more: Record<string, string>) => spawnBridge("menu", more),
    request: (more: Record<string, string>) => spawnBridge("request", more),
    until: async (why: string, ok: () => boolean, ms = 8000) => {
      const end = Date.now() + ms;
      while (!ok() && Date.now() < end) await pause(25);
      assert.ok(ok(), `${why}: ${logText()}`);
    },
  };
}
type Goggles = ReturnType<typeof goggles>;

async function freePort(): Promise<number> {
  const s = createServer().listen(0, loop);
  await once(s, "listening");
  const port = (s.address() as { port: number }).port;
  s.close();
  await once(s, "close");
  return port;
}

async function usbServer(path: string) {
  const conns: Socket[] = [];
  const server = createServer((c) => { conns.push(c); }).listen(path);
  await once(server, "listening");
  return { path, next: async (n: number) => { const end = Date.now() + 8000; while (conns.length <= n && Date.now() < end) await pause(20); return conns[n]; },
    close: () => { for (const c of conns) c.destroy(); server.close(); } };
}

/** The web app's view of the USB video interface: a pipe over the socket the bridge opens, available once it does. */
function usbInterface(server: Awaited<ReturnType<typeof usbServer>>): UsbInterface {
  const queue: Uint8Array[] = [];
  let wake: (() => void) | null = null;
  let closed = false;
  let sock: Socket | undefined;
  const attach = (async () => {
    sock = await server.next(0);
    sock?.on("data", (b: Buffer) => { queue.push(new Uint8Array(b)); wake?.(); });
    sock?.on("close", () => { closed = true; wake?.(); });
    sock?.on("error", () => { closed = true; wake?.(); });
  })();
  return {
    interfaceNumber: 9, packetSize: 512,
    async send(data) { await attach; sock?.write(data); },
    async recv() {
      await attach;
      while (!queue.length) {
        if (closed) throw new Error("the interface closed");
        await new Promise<void>((ok) => { wake = ok; });
      }
      return queue.shift()!;
    },
    async close() { await attach; sock?.destroy(); },
  };
}

const RUN_PATH = devPath("run", "screencast");
const underBridge = (g: Goggles, path: string) => (path.startsWith(`${RUN_PATH}/`) ? join(g.dir, path.slice(RUN_PATH.length + 1)) : path);

/** The control link as far as the card and cast.ts use it, over the bridge's run directory. */
function control(g: Goggles, launch: () => Promise<{ pid: number; code: Code }>): ControlLink {
  return {
    launch,
    async writeFile(path: string, data: Uint8Array) {
      const file = underBridge(g, path);
      const aside = join(dirname(file), `.${file.slice(dirname(file).length + 1)}`);
      writeFileSync(aside, data);
      renameSync(aside, file);
    },
    async readWhole(path: string) {
      const file = underBridge(g, path);
      return existsSync(file) ? new Uint8Array(readFileSync(file)) : null;
    },
  } as unknown as ControlLink;
}

async function networkViewer(port: number, nonce: number) {
  const c = connect(port, loop);
  await once(c, "connect");
  const reader = new Reader(nonce);
  const v = { sock: c, frames: 0 };
  c.on("data", (b: Buffer) => { for (const m of reader.push(new Uint8Array(b))) if (m.type === "frame") v.frames++; });
  c.on("error", () => {});
  c.write(hello(nonce, { format: "h264" }));
  return v;
}

const STATUS = JSON.stringify({
  ok: true, tgd: "0.1.0", installed: true, version: "0.3.0", mods: [{ id: "screencast", version: "0.5.0", kind: "mod" }], other_versions: [],
  boot_start_installed: true, boot_trigger: false, armed: false, disabled: false, attempts: 0, attempts_max: 2,
  build: { current: "10.00.67.17", installed: "10.00.67.17" }, last_boot: null, last_crash: null,
  session: { running: true, info: "mode=start tgd=100 ui=200", health: null }, stock_ui: "stopped", vendor_ro: true, ram: false, tree: null,
});

/** What the card's silent look reads from the bridge's run directory. */
async function peekBridge(g: Goggles) {
  const { peek } = await import(presenceUrl.href);
  const link = {
    async status() { return { tgd: STATUS }; },
    async readWhole(path: string) {
      const file = path.startsWith("/proc/") ? path : underBridge(g, path);
      return existsSync(file) ? new Uint8Array(readFileSync(file)) : null;
    },
    async close() {},
  };
  const device = { configurations: [{ interfaces: [{ alternates: [{ interfaceClass: USB_CLASS, interfaceSubclass: USB_SUBCLASS, interfaceProtocol: USB_PROTOCOL.control0 }] }] }] };
  Object.defineProperty(navigator, "usb", { configurable: true, value: {} });
  return await peek({ devices: async () => [device as unknown as USBDevice], control: async () => link as unknown as ControlLink });
}

async function leave(bridge: ChildProcess, ...closers: (() => void)[]) {
  for (const c of closers) c();
  if (bridge.exitCode === null && bridge.signalCode === null) {
    const exited = once(bridge, "exit");
    bridge.kill();
    await exited;
  }
}

test("Join: the card's USB Watch asks the running network bridge for the interface and the viewer count follows", { timeout: 60000 }, async () => {
  const port = await freePort();
  const g = goggles(port);
  const usb = await usbServer(join(g.dir, "usb.sock"));
  const bridge = g.tap({ TG_TEST_USB_SOCK: usb.path });
  const net: { sock: Socket }[] = [];
  let cast: Awaited<ReturnType<typeof startCast>> | undefined;
  try {
    await g.until("startup", () => existsSync(g.ready));
    const n1 = await networkViewer(port, 1);
    net.push(n1);
    await g.until("a network viewer", () => n1.frames > 0);
    await g.until("Home counts it (the status is written at most once a second)", () => g.status().includes("pill=cast green 1"));

    const before = await peekBridge(g);
    assert.equal(before.kind, "live");
    assert.equal(before.viewers, 1, `the status file's pill count: ${g.status()}`);

    seam.video = async () => usbInterface(usb);
    seam.usb = undefined;
    const health = new Health(false);
    const log: string[] = [];
    cast = await startCast({
      usb: {} as USBDevice, control: control(g, async () => ({ pid: 0, code: Code.ALREADY_RUNNING })), role: 3, client: "tinkerglass web app",
      want: { format: "h264" }, health, onFrame: () => {}, onLog: (l) => log.push(l),
    });
    assert.ok(log.some((l) => /asking the running bridge/.test(l)), log.join("|"));
    await pause(500);
    assert.equal(health.snapshot().state, "live");
    await g.until("USB and LAN", () => g.status().includes("value=USB + LAN"));
    const during = await peekBridge(g);
    assert.equal(during.kind, "live");
    assert.equal(during.viewers, 2, g.status());

    await cast.stop("done");
    cast = undefined;
    await g.until("LAN only again", () => g.status().includes("value=LAN") && !g.status().includes("viewer=USB"));
    assert.equal((await peekBridge(g)).viewers, 1);
    assert.equal(bridge.exitCode, null, "the network bridge stays");
  } finally {
    delete seam.video;
    await cast?.stop("test over");
    await leave(bridge, () => net.forEach((v) => v.sock.destroy()), () => usb.close());
  }
});

test("Watch: with no bridge running the launch starts a USB bridge and the same session plays", { timeout: 60000 }, async () => {
  const port = await freePort();
  const g = goggles(port);
  const usb = await usbServer(join(g.dir, "usb.sock"));
  let bridge: ChildProcess | undefined;
  let cast: Awaited<ReturnType<typeof startCast>> | undefined;
  try {
    seam.video = async () => usbInterface(usb);
    const health = new Health(false);
    cast = await startCast({
      usb: {} as USBDevice, role: 3, client: "tinkerglass web app", want: { format: "h264" }, health, onFrame: () => {},
      control: control(g, async () => {
        bridge = g.request({ TG_TEST_USB_SOCK: usb.path });
        return { pid: bridge.pid!, code: Code.OK };
      }),
    });
    await pause(500);
    assert.equal(health.snapshot().state, "live");
    await g.until("Home counts it (the status is written at most once a second)", () => g.status().includes("pill=cast green 1"));
    const run = await peekBridge(g);
    assert.equal(run.kind, "live");
    assert.equal(run.viewers, 1, g.status());
    await cast.stop("done");
    cast = undefined;
    const exited = once(bridge!, "exit");
    assert.equal((await Promise.race([exited, pause(8000).then(() => assert.fail(`still running: ${g.logText()}`))]))[0], 0);
  } finally {
    delete seam.video;
    await cast?.stop("test over");
    if (bridge) await leave(bridge, () => usb.close());
    else usb.close();
  }
});
