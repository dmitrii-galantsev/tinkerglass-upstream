// The seams that involve the bridge's HTTP side (WP2), each with the two real sides: the bridge
// (http_driver.c: the real bridge over fake sources, serving the committed clip), the portal's
// host-test driver, and the web app's and viewer's real client code. Only the network is faked:
// the page's `http://<address>[:port]` goes to loopback, and a request carries the https Origin
// the app has.
import assert from "node:assert/strict";
import { execFileSync, spawn, type ChildProcess } from "node:child_process";
import { once } from "node:events";
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { connect, createServer } from "node:net";
import { dirname, join, resolve } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import { device } from "#core/contract.ts";
import { probe, probeCast, BRIDGE_PORT, type LocalRequestInit } from "#web/lan.ts";
import { accessUnit } from "#mods/screencast/web/h264.ts";
import { Health } from "#mods/screencast/web/health.ts";
import { castState, openHttpCast, pingDevice } from "#mods/screencast/web/httpcast.ts";
import { linuxC } from "../../testing.ts";
import { tmpDir } from "../../leftovers.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "../../..");
const SC = join(ROOT, "mods/screencast");
const NET = join(ROOT, "mods/network");
const TMP = tmpDir("seam-http-");
const BRIDGE = join(TMP, "http_driver");
const PORTAL = join(TMP, "portal_driver");
const LOOP = "127.0.0.1";
const ORIGIN = "https://tinkerglass.example";

before(() => {
  const b = join(SC, "bridge");
  const cc = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", join(ROOT, "device/sdk")];
  execFileSync("cc", [...cc, "-pthread", "-I", b, "-I", join(ROOT, "device/lib/usbvideo"), "-o", BRIDGE, join(SC, "test/http_driver.c"),
    join(b, "fanout.c"), join(b, "net.c"), join(b, "net_ask.c"), join(b, "http.c")]);
  execFileSync("cc", [...cc, "-I", join(NET, "portal"), "-DTG_PORTAL_HOST_TEST", "-o", PORTAL,
    ...["policy.c", "dns.c", "portal.c"].map((f) => join(NET, "portal", f)), join(NET, "test/portal_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

async function freePorts(n: number): Promise<number[]> {
  const servers = await Promise.all(Array.from({ length: n }, async () => { const s = createServer().listen(0, LOOP); await once(s, "listening"); return s; }));
  const ports = servers.map((s) => (s.address() as { port: number }).port);
  await Promise.all(servers.map(async (s) => { const closed = once(s, "close"); s.close(); await closed; }));
  return ports;
}

interface Bridge { dir: string; http: number; proc: ChildProcess; portal: () => string; stop: () => Promise<void> }

let runs = 0;
async function startBridge(): Promise<Bridge> {
  const dir = join(TMP, `bridge${runs++}`);
  mkdirSync(dir, { recursive: true });
  const [stream, http] = await freePorts(2);
  const conf = join(dir, "screencast.conf");
  writeFileSync(`${conf}.tmp`, `port=${stream}\ndiscovery=0\nhttp_port=${http}\n`);
  renameSync(`${conf}.tmp`, conf);
  const network = join(dir, "network.sh");
  writeFileSync(network, `#!/bin/sh
case "$1" in
 status) printf 'state=up\\ninterface=lo\\naddress=127.0.0.1\\nlink=wifi\\nmode=ap\\npid=22\\nstart=33\\n'; echo configured=ap;;
 *) exit 1;;
esac\n`, { mode: 0o700 });
  const env = { ...process.env, TG_CONFIG_FILE: conf, TG_NETWORK_BIN: network, TG_RUN_ROOT: dir, TG_RUN_DIR: dir, TG_LAUNCHED_BY: "menu",
    TG_TEST_HTTP: "1", TG_TEST_CLIP: join(SC, "test/fixtures/clip.h264"), TG_VIEWER_FILE: join(SC, "assets/viewer.html"), TG_TEST_PERIOD_US: "20000" };
  const proc = spawn(BRIDGE, ["--serve"], { env, stdio: "ignore" });
  const exited = once(proc, "exit");
  for (let i = 0; i < 200 && !existsSync(join(dir, "ready")); i++) await sleep(25);
  assert.ok(existsSync(join(dir, "ready")), "the bridge started");
  return {
    dir, http, proc,
    portal: () => (existsSync(join(dir, "portal")) ? readFileSync(join(dir, "portal"), "utf8") : ""),
    stop: async () => { if (proc.exitCode === null && proc.signalCode === null) proc.kill("SIGTERM"); await exited; },
  };
}

interface Portal { child: ChildProcess; http: number; run: string; err: () => string }

/** The portal reads `<run>/screencast/portal`: the bridge's own file is copied there, byte for byte. */
async function startPortal(bridge: Bridge): Promise<Portal> {
  const run = mkdtempSync(join(TMP, "portal-"));
  mkdirSync(join(run, "screencast"));
  copyFileSync(join(bridge.dir, device.files.portal_entry), join(run, "screencast", device.files.portal_entry));
  const [http, dns] = await freePorts(2);
  const child = spawn(PORTAL, ["serve", LOOP, String(http), String(dns), run, "/", "1"], { stdio: ["ignore", "ignore", "pipe"] });
  let err = "";
  child.stderr!.on("data", (d) => (err += d));
  for (let i = 0; i < 100 && !err.includes("portal: ready"); i++) await sleep(50);
  assert.match(err, /portal: ready/, err);
  return { child, http, run, err: () => err };
}

async function stopPortal(p: Portal) {
  const exited = new Promise<number | null>((ok) => p.child.once("exit", (c) => ok(c)));
  p.child.kill("SIGTERM");
  await exited;
}

function rawGet(port: number, path: string, headers = ""): Promise<string> {
  return new Promise((ok, bad) => {
    let out = "";
    const c = connect({ port, host: LOOP }, () => c.write(`GET ${path} HTTP/1.1\r\nHost: ${LOOP}\r\n${headers}Connection: close\r\n\r\n`));
    c.on("data", (d) => (out += d));
    c.on("close", () => ok(out));
    c.on("error", bad);
    setTimeout(() => { c.destroy(); ok(out); }, 3000).unref();
  });
}
const headerOf = (reply: string, name: string) => reply.match(new RegExp(`^${name}: (.*)$`, "mi"))?.[1] ?? "";
const bodyOf = (reply: string) => reply.slice(reply.indexOf("\r\n\r\n") + 4);

interface Sent { url: string; method: string; headers: Record<string, string>; allow: string | null; status: number }

/** The page's fetch from the https app: port 80 is the portal's, the bridge's port is the bridge's; each request
 *  is recorded with what a browser would look at (method, header names) and what came back. */
function pageFetch(map: Record<number, number>, sent: Sent[]): typeof fetch {
  return (async (input: string | URL | Request, init?: LocalRequestInit) => {
    const u = new URL(String(input));
    const port = u.port === "" ? 80 : Number(u.port);
    const to = map[port];
    assert.ok(to, `no fake route for ${String(input)}`);
    const headers = { ...(init?.headers as Record<string, string> | undefined), Origin: ORIGIN };
    const r = await fetch(`http://${LOOP}:${to}${u.pathname}${u.search}`, { ...init, headers });
    sent.push({ url: String(input), method: init?.method ?? "GET", headers: (init?.headers as Record<string, string> | undefined) ?? {},
      allow: r.headers.get("access-control-allow-origin"), status: r.status });
    return r;
  }) as typeof fetch;
}

test("the bridge's own portal file is what the portal's reader lists, and where its GET / redirects", async () => {
  const bridge = await startBridge();
  let portal: Portal | undefined;
  try {
    assert.match(bridge.portal(), /^pid=\d+\nstart=\d+\ntitle=Screen Cast\nport=\d+\npath=\//, bridge.portal());
    portal = await startPortal(bridge);
    const api = JSON.parse(bodyOf(await rawGet(portal.http, "/api/services")));
    assert.deepEqual(api.services, [{ id: "screencast", title: "Screen Cast", port: bridge.http, path: "/" }], portal.err());
    const home = await rawGet(portal.http, "/");
    assert.match(home, /^HTTP\/1\.1 302/);
    assert.equal(headerOf(home, "Location"), `http://${LOOP}:${bridge.http}/`);
  } finally {
    if (portal) await stopPortal(portal);
    await bridge.stop();
  }
});

test("a stopped bridge leaves no registration for the portal to list", async () => {
  const bridge = await startBridge();
  await bridge.stop();
  assert.equal(bridge.portal(), "", "the bridge removed its file on exit");
});

test("/api/cast from the real bridge: the card and the viewer read it idle and live", async () => {
  const bridge = await startBridge();
  try {
    const sent: Sent[] = [];
    const f = pageFetch({ [BRIDGE_PORT]: bridge.http }, sent);
    const idle = await probeCast("192.168.4.1", { fetch: f, timeoutMs: 3000 });
    assert.ok(idle, "the card finds the idle bridge on its own port (portal off)");
    assert.equal(idle.state, "idle");
    assert.equal(idle.viewers, 0);
    assert.ok(idle.viewersMax >= 1);
    const viewerSide = await castState(`http://192.168.4.1:${BRIDGE_PORT}`, { fetch: f, init: { targetAddressSpace: "local" } as LocalRequestInit });
    assert.equal(viewerSide.app, "screencast");
    assert.equal(viewerSide.state, "idle");
    assert.equal(viewerSide.stream, "/cast/stream");
    assert.equal(viewerSide.raw, "/cast/live.h264");

    const cast = await openHttpCast({ base: `http://192.168.4.1:${BRIDGE_PORT}`, fetch: f, init: { targetAddressSpace: "local" } });
    try {
      await sleep(300);
      const live = await probeCast("192.168.4.1", { fetch: f, timeoutMs: 3000 });
      assert.ok(live);
      assert.equal(live.state, "live");
      assert.equal(live.viewers, 1, "an HTTP viewer counts");
      const state = await castState(`http://192.168.4.1:${BRIDGE_PORT}`, { fetch: f });
      assert.equal(state.source, "h264");
      assert.ok(state.w > 0 && state.h > 0 && state.fps > 0, JSON.stringify(state));
    } finally { await cast.stop("test over"); }
  } finally { await bridge.stop(); }
});

test("what httpcast.ts sends needs no preflight, and the bridge answers each with the origin's CORS header", async () => {
  const bridge = await startBridge();
  try {
    const sent: Sent[] = [];
    const base = `http://192.168.4.1:${BRIDGE_PORT}`;
    const f = pageFetch({ [BRIDGE_PORT]: bridge.http }, sent);
    const init = { targetAddressSpace: "local" } as LocalRequestInit;
    await castState(base, { fetch: f, init });
    const ping = await pingDevice(base, { fetch: f, init });
    assert.ok(ping.deviceUs > 0 && ping.rttMs >= 0);
    const cast = await openHttpCast({ base, fetch: f, init });
    await sleep(200);
    await cast.stop("test over");
    assert.deepEqual(sent.map((s) => new URL(s.url).pathname), ["/api/cast", "/api/ping", "/cast/stream"]);
    for (const s of sent) {
      assert.equal(s.method, "GET", s.url);
      assert.deepEqual(Object.keys(s.headers), [], `${s.url}: a header outside the safelist makes the browser send OPTIONS first`);
      assert.equal(s.status, 200, s.url);
      assert.equal(s.allow, ORIGIN, `${s.url}: the answer names the https origin`);
    }
    // the reason the rule matters: the bridge refuses the preflight
    const options = await new Promise<string>((ok) => {
      let out = "";
      const c = connect({ port: bridge.http, host: LOOP }, () => c.write(`OPTIONS /api/ping HTTP/1.1\r\nHost: ${LOOP}\r\nOrigin: ${ORIGIN}\r\nAccess-Control-Request-Method: GET\r\nAccess-Control-Request-Headers: cache-control\r\nConnection: close\r\n\r\n`));
      c.on("data", (d) => (out += d));
      c.on("close", () => ok(out));
    });
    assert.match(options, /^HTTP\/1\.1 405/);
  } finally { await bridge.stop(); }
});

test("the card's Wi-Fi path: portal lists the bridge, the card asks it on the registered port, the stream's first records parse", async () => {
  const bridge = await startBridge();
  let portal: Portal | undefined;
  try {
    portal = await startPortal(bridge);
    const sent: Sent[] = [];
    const f = pageFetch({ 80: portal.http, [bridge.http]: bridge.http }, sent);
    const lan = await probe("192.168.4.1", { fetch: f, timeoutMs: 3000 });
    assert.ok(lan, portal.err());
    assert.equal(lan.cast?.port, bridge.http);
    const found = await probeCast("192.168.4.1", { fetch: f, timeoutMs: 3000 });
    assert.ok(found);
    assert.equal(found.base, `http://192.168.4.1:${bridge.http}`);
    assert.equal(found.state, "idle");

    const health = new Health(false);
    let frames = 0, keys = 0;
    const cast = await openHttpCast({
      base: found.base, fetch: f, init: { targetAddressSpace: "local" },
      onFrame: (data, ptsUs) => { frames++; const au = accessUnit(data); if (au.key) keys++; health.rx(data.length); health.frame(data.length, au.key, ptsUs); },
      onStat: (s) => health.stat(s),
    });
    try {
      health.start(cast.info);
      const state = await castState(found.base, { fetch: f });
      assert.deepEqual([cast.info.w, cast.info.h], [state.w, state.h], "INFO and /api/cast agree on the picture size");
      assert.ok(cast.info.w > 0 && cast.info.h > 0);
      await sleep(1000);
      assert.ok(frames > 5 && keys >= 1, `${frames} frames, ${keys} key`);
      assert.ok(sent.every((s) => s.allow === ORIGIN), JSON.stringify(sent.map((s) => [s.url, s.allow])));
    } finally { await cast.stop("test over"); }
  } finally {
    if (portal) await stopPortal(portal);
    await bridge.stop();
  }
});
