// The captive portal (mods/network/portal): the policy table, DNS on loopback, HTTP answers, the
// registration reader and /release. Built for the host with -DTG_PORTAL_HOST_TEST.
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync, type ChildProcess } from "node:child_process";
import { createServer, connect } from "node:net";
import { createSocket } from "node:dgram";
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, renameSync, rmSync, statSync, symlinkSync, writeFileSync } from "node:fs";
import { setTimeout as sleep } from "node:timers/promises";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";
import contract from "../contract.json" with { type: "json" };

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const MOD = resolve(HERE, "..");
const SDK = resolve(HERE, "../../../device/sdk");
const TMP = tmpDir("portal-");
const BIN = join(TMP, "portal_driver");
const ADDRESS = "127.0.0.1";

const KIND: Record<string, number> = {
  apple: 0, redirect: 1, gui: 2, services: 3, preflight: 4, release: 5, notfound: 6, method: 7,
  controlpage: 8, controlapi: 9,
};

const REAL = join(TMP, "network_portal");
const SOURCES = ["policy.c", "dns.c", "mdns.c", "portal.c", "control.c", "gui.c", "fox.c"].map((f) => join(MOD, "portal", f));
let sanitized = false;

before(() => {
  const flags = ["-g", "-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", SDK, "-I", join(MOD, "gen"), "-I", join(MOD, "portal")];
  // the address and undefined-behaviour sanitizers where this compiler has them: the fuzz loops are only as good as what watches them
  const san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"];
  const probe = join(TMP, "san.c");
  writeFileSync(probe, "int main(void) { return 0; }\n");
  try {
    if (process.env.TG_ASAN !== "1") throw new Error("sanitizers are opt-in (TG_ASAN=1): the container's ASan crashes at start-up on some kernels");
    execFileSync("cc", [...san, "-o", join(TMP, "san"), probe], { stdio: "ignore" });
    execFileSync(join(TMP, "san"));
    sanitized = true;
  } catch { sanitized = false; }
  const extra = sanitized ? san : [];
  execFileSync("cc", [...flags, ...extra, "-DTG_PORTAL_HOST_TEST", "-o", BIN, ...SOURCES, join(HERE, "portal_driver.c")]);
  execFileSync("cc", [...flags, ...extra, "-o", REAL, ...SOURCES]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

/** A decision from the driver's policy table: one line in, one word out. */
function decide(method: string, host: string, agent: string, path: string, released: boolean, regs: number): number {
  const line = [method, host, agent, path, released ? "1" : "0", String(regs)].join("\t");
  const r = execFileSync(BIN, ["policy"], { input: `${line}\n`, encoding: "utf8" }).trim();
  assert.match(r, /^kind=\d+ reg=\d+$/);
  return Number(r.match(/^kind=(\d+)/)![1]);
}

test("policy: every OS probe Host is redirected while the page is up, and Apple's is answered Success only after release", () => {
  const names: string[] = contract.wifi.portal_names;
  assert.equal(names.length, 14);
  for (const name of names) {
    assert.equal(decide("GET", name, "", "/generate_204", false, 0), KIND.redirect, name);
    assert.equal(decide("GET", name.toUpperCase(), "", "/", false, 0), KIND.redirect, `${name} in caps`);
    assert.equal(decide("GET", name, "", "/", true, 0), name === "captive.apple.com" ? KIND.apple : KIND.redirect, name);
  }
  // never 204, and the agent alone is enough for Apple's success page
  assert.equal(decide("GET", "captive.apple.com", "", "/hotspot-detect.html", true, 0), KIND.apple);
  assert.equal(decide("GET", "192.168.4.9", "CaptiveNetworkSupport-1", "/", true, 0), KIND.apple);
  assert.equal(decide("GET", "192.168.4.9", "", "/", true, 0), KIND.redirect);
  assert.notEqual(decide("GET", "connectivitycheck.gstatic.com", "", "/generate_204", false, 0), KIND.release);
});

test("policy: the link's own address opens the GUI, and carries /api/services, /release and the control pages", () => {
  const host = "192.168.4.1";
  assert.equal(decide("GET", host, "", "/", false, 0), KIND.gui);
  assert.equal(decide("GET", `${host}:80`, "", "/", false, 0), KIND.gui);
  assert.equal(decide("GET", host, "", "/", false, 1), KIND.gui);
  assert.equal(decide("GET", host, "", "/", false, 2), KIND.gui);
  assert.equal(decide("OPTIONS", host, "", "/api/services", false, 0), KIND.preflight);
  assert.equal(decide("OPTIONS", host, "", "/api/services?x=1", false, 0), KIND.preflight);
  assert.equal(decide("OPTIONS", host, "", "/", false, 0), KIND.method);
  assert.equal(decide("OPTIONS", "evil.example", "", "/api/services", false, 0), KIND.method);
  assert.equal(decide("GET", host, "", "/api/services", false, 0), KIND.services);
  assert.equal(decide("GET", host, "", "/api/services?x=1", false, 0), KIND.services);
  assert.equal(decide("GET", host, "", "/release", false, 0), KIND.release);
  assert.equal(decide("GET", host, "", "/control", false, 0), KIND.controlpage);
  assert.equal(decide("GET", host, "", "/control/", false, 0), KIND.controlpage);
  assert.equal(decide("GET", host, "", "/control?x=1", false, 0), KIND.controlpage);
  assert.equal(decide("GET", host, "", "/gui", false, 0), KIND.controlpage);
  assert.equal(decide("GET", host, "", "/gui/", false, 0), KIND.controlpage);
  assert.equal(decide("GET", host, "", "/gui?x=1", false, 0), KIND.controlpage);
  for (const asset of ["/gui/manifest.webmanifest", "/control/manifest.webmanifest",
    "/gui/icon-192.png", "/gui/icon-512.png", "/gui/maskable-512.png",
    "/control/icon-192.png", "/control/icon-512.png", "/control/maskable-512.png"])
    assert.equal(decide("GET", host, "", asset, false, 0), KIND.controlpage, asset);
  assert.equal(decide("GET", host, "", "/gui/nope", false, 0), KIND.notfound);
  for (const name of ["tinkerglass.local", "Tinkerglass.Local:80", "tinkerglass-ab12.local", "Tinkerglass-AB12.Local:80"])
    for (const [path, kind] of [["/", KIND.gui], ["/gui", KIND.controlpage], ["/api/services", KIND.services], ["/release", KIND.release], ["/control/api/state", KIND.controlapi]] as [string, number][])
      assert.equal(decide("GET", name, "", path, false, 0), kind, `${name} ${path}`);
  assert.equal(decide("POST", host, "", "/gui/manifest.webmanifest", false, 0), KIND.method);
  assert.equal(decide("GET", host, "", "/control/api/state", false, 0), KIND.controlapi);
  assert.equal(decide("POST", host, "", "/control/api/login", false, 0), KIND.controlapi);
  assert.equal(decide("POST", host, "", "/control/api/action", false, 0), KIND.controlapi);
  assert.equal(decide("POST", host, "", "/control", false, 0), KIND.method);
  assert.equal(decide("POST", host, "", "/gui", false, 0), KIND.method);
  assert.equal(decide("GET", host, "", "/control/api/config", false, 0), KIND.controlapi);
  assert.equal(decide("POST", host, "", "/control/api/config", false, 0), KIND.controlapi);
  assert.equal(decide("POST", "evil.example", "", "/control/api/login", false, 0), KIND.method);
  assert.equal(decide("GET", host, "", "/control/nope", false, 0), KIND.notfound);
  assert.equal(decide("GET", host, "", "/other", false, 0), KIND.notfound);
  for (const method of ["POST", "PUT", "HEAD", "DELETE"]) assert.equal(decide(method, host, "", "/", false, 0), KIND.method, method);
});

// ---- a running portal on loopback -----------------------------------------------------------

interface Server { child: ChildProcess; http: number; dns: number; run: string; err: () => string; dir: string; config: string; menu: string; input: string; settings: string; systemLog: string; gui: string; data: string }

function freePort(kind: "tcp" | "udp"): Promise<number> {
  if (kind === "tcp") return new Promise((ok) => {
    const s = createServer();
    s.listen(0, ADDRESS, () => { const p = (s.address() as { port: number }).port; s.close(() => ok(p)); });
  });
  return new Promise((ok) => {
    const s = createSocket("udp4");
    s.bind(0, ADDRESS, () => { const p = s.address().port; s.close(() => ok(p)); });
  });
}

const DEFAULT_SETTINGS = [
  "tinkerglass-settings\t1",
  "mod\tnetwork\tNetwork",
  "bool\tnetwork\tportal\t1\tWelcome page",
  "live\tnetwork\tportal",
  "pin\tnetwork\tcontrol_pin\t0000\tControl PIN",
  "live\tnetwork\tcontrol_pin",
  "mod\tdemo\tDemo Mod",
  "bool\tdemo\tenabled\t1\tEnabled",
  "live\tdemo\tenabled",
  "enum\tdemo\tmode\tfast\tMode\tfast|slow",
  "live\tdemo\tmode",
  "int\tdemo\tlevel\t3\tLevel\t1|10|1|%",
  "live\tdemo\tlevel",
  "when\tdemo\tlevel\tmode\tslow",
  "string\tdemo\tname\thello\tName",
  "live\tdemo\tname",
  "string\tdemo\tsecret\t\tToken",
  "secret\tdemo\tsecret",
  "string\tdemo\tneedle\t\tNo reload",
  "",
].join("\n");

async function startServer(opts: { id?: string; pin?: string; menu?: string; input?: boolean; settings?: string; systemLog?: string } = {}): Promise<Server> {
  const dir = mkdtempSync(join(TMP, "srv-"));
  const run = join(dir, "run");
  mkdirSync(join(run, "menu"), { recursive: true });
  const config = join(dir, "network.conf");
  writeFileSync(config, `mode=hotspot\ncontrol_pin=${opts.pin ?? "0000"}\n`);
  const menu = join(dir, "menu");
  writeFileSync(menu, opts.menu ?? "demo.0\t200\tDemo App\tA demo\t\tmods/demo/bin/demo\t\t\t\n");
  const input = join(dir, "input");
  mkdirSync(input, { recursive: true });
  writeFileSync(join(input, "event0"), "");
  writeFileSync(join(input, "event3"), "");
  const settings = join(dir, "settings");
  writeFileSync(settings, opts.settings ?? DEFAULT_SETTINGS);
  const systemLog = join(dir, "system.log");
  writeFileSync(systemLog, opts.systemLog ?? "");
  const gui = join(MOD, "assets/gui.html");
  const data = join(dir, "data");
  mkdirSync(join(data, "foxhunt"), { recursive: true });
  const http = await freePort("tcp");
  const dnsPort = await freePort("udp");
  const child = spawn(BIN, ["serve", ADDRESS, String(http), String(dnsPort), run, "/", "1", config, menu, input, settings, systemLog, gui, data],
    { env: { ...process.env, ...(opts.id ? { TG_PORTAL_ID: opts.id } : {}) }, stdio: ["ignore", "ignore", "pipe"] });
  let err = "";
  child.stderr!.on("data", (d) => (err += d));
  for (let i = 0; i < 100 && !err.includes("portal: ready"); i++) await sleep(50);
  assert.match(err, /portal: ready/, err);
  return { child, http, dns: dnsPort, run, err: () => err, dir, config, menu, input, settings, systemLog, gui, data };
}

/** SIGTERM is a clean stop: exit 0, and nothing the sanitizers print on the way */
async function stopServer(s: Server) {
  const exited = new Promise<number | null>((ok) => s.child.once("exit", (code) => ok(code)));
  s.child.kill("SIGTERM");
  assert.equal(await exited, 0, s.err());
  assert.doesNotMatch(s.err(), /Sanitizer|runtime error/);
}

interface FakeFoxRow { kind?: string; flags?: string; label: string; value?: string; detail?: string; tag?: string; options?: string[] }
interface FakeFoxState {
  req: string; seq: number; pid: number; app: string; open: number; keys: number; dropped: number;
  screen: string; title: string; note: string; note_failed: number; sel: number;
  rows: FakeFoxRow[]; fields: Record<string, string>; modal: string | null;
  onKey?: (key: string, st: FakeFoxState) => void;
}
/** A fake Fox Hunt app: writes run/ui.state for the portal's request token and acknowledges keys from evdev. */
function fakeFox(s: Server, init: Partial<FakeFoxState> = {}) {
  const statePath = join(s.run, "ui.state");
  const reqPath = join(s.run, "ui.state.req");
  const state: FakeFoxState = {
    req: "", seq: 0, pid: process.pid, app: "foxhunt", open: 1, keys: 0, dropped: 0,
    screen: "hunt", title: "Fix", note: "", note_failed: 0, sel: -1, rows: [], fields: { state: "Fix", channel: "5806", bw: "10", level_db: "-54", ant: "-50 -60 -70 -80", conf: "82", az: "4", el: "-2", range: "~30 m", dist_m: "30" }, modal: null,
    ...init,
  };
  const taps: string[] = [];
  const off = [0, 0];
  let stopped = false;
  let ackKeys = true;
  let ackDelayMs = 0;
  let dropNext = 0;
  const deviceKey = (dev: 0 | 1, code: number): string => dev === 0 ? (code === 158 ? "BACK" : "OK") : code === 108 ? "UP" : code === 103 ? "DOWN" : code === 106 ? "LEFT" : "RIGHT";
  const reqToken = () => { try { return readFileSync(reqPath, "utf8").trim(); } catch { return state.req; } };
  const render = () => {
    const lines = ["tgui\t1", `seq\t${++state.seq}`, `req\t${state.req}`, `pid\t${state.pid}`, `app\t${state.app}`, `open\t${state.open}`, `keys\t${state.keys}`, `dropped\t${state.dropped}`,
      "view\tapp", `screen\t${state.screen}`, `title\t${state.title}`, `note\t${state.note}\t${state.note_failed}`, `sel\t${state.sel}`];
    state.rows.forEach((r, i) => {
      lines.push(`item\t${i}\t${r.kind ?? "action"}\t${r.flags ?? "s"}\t${r.label}\t${r.value ?? ""}\t${r.detail ?? ""}\t${r.tag ?? ""}`);
      (r.options ?? []).forEach((o, k) => lines.push(`opt\t${i}\t${k}\t${o}`));
    });
    for (const [k, v] of Object.entries(state.fields)) lines.push(`field\t${k}\t${v}`);
    if (state.modal) lines.push(`modal\t${state.modal}`);
    const tmp = `${statePath}.fake`;
    mkdirSync(s.run, { recursive: true });
    writeFileSync(tmp, lines.join("\n") + "\n");
    renameSync(tmp, statePath);
  };
  const onTap = (key: string) => {
    taps.push(key);
    if (ackKeys === false) return;
    if (dropNext > 0) { dropNext--; state.dropped++; render(); return; }
    const apply = () => {
      state.keys++;
      state.onKey?.(key, state);
      render();
    };
    if (ackDelayMs > 0) setTimeout(apply, ackDelayMs); else apply();
  };
  const scan = () => {
    const req = reqToken();
    if (req && req !== state.req) { state.req = req; render(); }
    [join(s.input, "event0"), join(s.input, "event3")].forEach((file, d) => {
      let buf: Buffer;
      try { buf = readFileSync(file); } catch { return; }
      while (buf.length - off[d] >= 96) {
        const code = buf.readUInt16LE(off[d] + 18);
        off[d] += 96;
        onTap(deviceKey(d as 0 | 1, code));
      }
    });
  };
  render();
  const timer = setInterval(scan, 10);
  return {
    state, taps, render,
    stop() { stopped = true; if (stopped) clearInterval(timer); },
    setAck(v: boolean) { ackKeys = v; },
    setDelay(ms: number) { ackDelayMs = ms; },
    dropNext(n = 1) { dropNext = n; },
    resetTaps() { taps.length = 0; off[0] = readFileSync(join(s.input, "event0")).length; off[1] = readFileSync(join(s.input, "event3")).length; },
    wait(ms: number) { return sleep(ms); },
  };
}

function calText(crc = true, header: Record<string, string | number> = {}): string {
  const fields: Record<string, string | number> = { v: 3, fw: "test", made: 1764937000, freq: 5806, pol: "x", order: 5, looks: 120, mode: 1, grade: 2, cover: 92, xerr: 850, resid: 380, split: 140, discr: 250, fb: 520, ...header };
  let body = "";
  for (const [k, v] of Object.entries(fields)) body += `${k}=${v}\n`;
  if (!crc) return body;
  const crc32 = (b: Buffer) => { let c = 0xffffffff; for (const x of b) { c ^= x; for (let k = 0; k < 8; k++) c = (c & 1) ? (c >>> 1) ^ 0xedb88320 : c >>> 1; } return (c ^ 0xffffffff) >>> 0; };
  const hex = crc32(Buffer.from(body, "utf8")).toString(16).padStart(8, "0");
  return `${body}crc=${hex}\n`;
}

const startTime = (pid: number) => Number(readFileSync(`/proc/${pid}/stat`, "utf8").replace(/^.*\) /, "").split(" ")[19]);

/** A registration file as a mod writes it: the test process is the live writer. */
function register(run: string, id: string, title: string, port: number, path: string, pid = process.pid, start = startTime(process.pid)) {
  const dir = join(run, id);
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, contract.network.portal_entry), `pid=${pid}\nstart=${start}\ntitle=${title}\nport=${port}\npath=${path}\n`);
}

/** One raw HTTP request on its own connection; returns the whole reply. */
function request(port: number, text: string, from?: string, expectRefusal = false): Promise<string> {
  return new Promise((ok, bad) => {
    let out = "";
    const c = connect({ port, host: ADDRESS, localAddress: from }, () => c.write(text));
    c.on("data", (d) => (out += d));
    c.on("close", () => ok(out));
    c.on("error", (error: NodeJS.ErrnoException) => {
      if (expectRefusal && error.code === "ECONNRESET") ok(out);
      else bad(error);
    });
    setTimeout(() => { c.destroy(); ok(out); }, 3000).unref();
  });
}

/** Like request, but keeps binary response bodies intact. */
function requestBuffer(port: number, text: string): Promise<Buffer> {
  return new Promise((ok, bad) => {
    const parts: Buffer[] = [];
    const c = connect({ port, host: ADDRESS }, () => c.write(text));
    c.on("data", (d) => parts.push(typeof d === "string" ? Buffer.from(d) : d));
    c.on("close", () => ok(Buffer.concat(parts)));
    c.on("error", bad);
    setTimeout(() => { c.destroy(); ok(Buffer.concat(parts)); }, 3000).unref();
  });
}

const get = (port: number, path: string, host = ADDRESS, headers = "", from?: string) =>
  request(port, `GET ${path} HTTP/1.1\r\nHost: ${host}\r\n${headers}Connection: close\r\n\r\n`, from);
const post = (port: number, path: string, body: string, host = ADDRESS, headers = "", from?: string) =>
  request(port, `POST ${path} HTTP/1.1\r\nHost: ${host}\r\nContent-Length: ${Buffer.byteLength(body)}\r\n${headers}Connection: close\r\n\r\n${body}`, from);
const CTL = "X-Tinkerglass-Control: 1\r\n";
const statusOf = (reply: string) => Number(reply.split(" ")[1]);
const headerOf = (reply: string, name: string) => reply.match(new RegExp(`^${name}: (.*)$`, "mi"))?.[1] ?? "";
const bodyOf = (reply: string) => reply.slice(reply.indexOf("\r\n\r\n") + 4);
const jsonOf = (reply: string) => JSON.parse(bodyOf(reply)) as Record<string, unknown>;
const cookieOf = (reply: string) => headerOf(reply, "Set-Cookie").split(";")[0];

function query(name: string, type: number, id = 0x4242): Buffer {
  const labels = name.split(".").filter(Boolean).map((l) => Buffer.concat([Buffer.from([l.length]), Buffer.from(l)]));
  const head = Buffer.alloc(12);
  head.writeUInt16BE(id, 0);
  head.writeUInt16BE(0x0100, 2);        // RD
  head.writeUInt16BE(1, 4);             // one question
  const tail = Buffer.alloc(4);
  tail.writeUInt16BE(type, 0);
  tail.writeUInt16BE(1, 2);
  return Buffer.concat([head, ...labels, Buffer.from([0]), tail]);
}

function dns(port: number, packet: Buffer): Promise<Buffer | null> {
  return new Promise((ok) => {
    const s = createSocket("udp4");
    let done = false;
    const fin = (v: Buffer | null) => { if (!done) { done = true; s.close(); ok(v); } };
    s.on("message", (m) => fin(m));
    s.send(packet, port, ADDRESS, () => {});
    setTimeout(() => fin(null), 500).unref();
  });
}

let srv: Server;
before(async () => { srv = await startServer(); });
after(async () => { await stopServer(srv); });

test("DNS: a listed name answers the address with TTL 0, mixed case too", async () => {
  for (const name of ["captive.apple.com", "CaPtIvE.ApPlE.CoM.", "detectportal.firefox.com"]) {
    const r = await dns(srv.dns, query(name, 1));
    assert.ok(r, `${name}: no reply`);
    assert.equal(r.readUInt16BE(0), 0x4242);
    assert.equal(r.readUInt16BE(6), 1, `${name}: one answer`);
    assert.equal(r.readUInt16BE(2) & 0x000f, 0, "NOERROR");
    const ttl = r.readUInt32BE(r.length - 10);
    assert.equal(ttl, 0);
    assert.deepEqual([...r.subarray(r.length - 4)], [127, 0, 0, 1], name);
  }
});

test("DNS: AAAA of a listed name is an empty answer, anything else is REFUSED at once", async () => {
  const v6 = await dns(srv.dns, query("captive.apple.com", 28));
  assert.ok(v6);
  assert.deepEqual([v6.readUInt16BE(2) & 0x000f, v6.readUInt16BE(6)], [0, 0], "AAAA: NOERROR and no answer");
  for (const name of ["example.com", "www.google.com", "captive.apple.com.evil.example"]) {
    const r = await dns(srv.dns, query(name, 1));
    assert.ok(r, name);
    assert.equal(r.readUInt16BE(2) & 0x000f, 5, `${name}: REFUSED`);
    assert.equal(r.readUInt16BE(6), 0);
  }
});

test("DNS: truncated, oversized and looping packets get no reply and do not stop the server; 10,000 random packets too", async () => {
  const noReply = async (p: Buffer, why: string) => assert.equal(await dns(srv.dns, p), null, why);
  await noReply(query("captive.apple.com", 1).subarray(0, 14), "truncated name");
  await noReply(Buffer.alloc(12), "header only");
  const loop = Buffer.from(query("a.example", 1));
  loop.writeUInt16BE(0xc00c, 12);       // the name is a pointer to itself
  await noReply(loop, "compression loop");
  await noReply(Buffer.concat([query("captive.apple.com", 1), Buffer.alloc(600)]), "oversized");

  const udp = createSocket("udp4");
  await new Promise<void>((ok) => udp.bind(0, ADDRESS, () => ok()));
  for (let i = 0; i < 10000; i++) {
    const n = 1 + (i * 37) % 40;
    const b = Buffer.alloc(n);
    for (let j = 0; j < n; j++) b[j] = (i * 131 + j * 7) & 0xff;
    udp.send(b, srv.dns, ADDRESS, () => {});
  }
  await new Promise((ok) => setTimeout(ok, 200));
  await new Promise<void>((ok) => udp.close(() => ok()));
  await sleep(1100);                    // the 32 answers/s limit: the loop filled this second
  const r = await dns(srv.dns, query("captive.apple.com", 1));
  assert.ok(r && r.readUInt16BE(6) === 1, "the server still answers after the fuzz loop");
});

test("HTTP: the root redirects to the GUI; /api/services says nothing is registered yet", async () => {
  rmSync(srv.run, { recursive: true, force: true });
  mkdirSync(srv.run, { recursive: true });
  const r = await get(srv.http, "/", ADDRESS);
  assert.equal(statusOf(r), 302);
  assert.equal(headerOf(r, "Location"), `http://${ADDRESS}/gui`);
  assert.match(headerOf(r, "Cache-Control"), /no-store/);
  const api = await get(srv.http, "/api/services", ADDRESS, "Origin: https://x.example\r\n");
  assert.equal(statusOf(api), 200);
  assert.equal(headerOf(api, "Access-Control-Allow-Origin"), "https://x.example");
  assert.equal(headerOf(api, "Access-Control-Allow-Private-Network"), "true");
  assert.deepEqual(JSON.parse(bodyOf(api)), { name: "tinkerglass", id: "", hostname: "tinkerglass.local", address: ADDRESS, mode: "ap",
    services: [{ id: "control", title: "Goggle GUI", port: 80, path: "/gui" }] });
});

test("HTTP: a device id gives the goggles a unique hostname and /api/services id", async () => {
  const s = await startServer({ id: "ab12" });
  try {
    const api = jsonOf(await get(s.http, "/api/services", ADDRESS));
    assert.equal(api.id, "ab12");
    assert.equal(api.hostname, "tinkerglass-ab12.local");
    assert.equal(statusOf(await get(s.http, "/gui", "tinkerglass-ab12.local")), 200);
    assert.equal(statusOf(await get(s.http, "/gui", "tinkerglass-cd34.local")), 200, "any goggles hostname reaches the portal's GUI on its own address");
    const login = await post(s.http, "/control/api/login", "pin=0000", "tinkerglass-ab12.local", CTL + "Origin: http://tinkerglass-ab12.local\r\n");
    assert.equal(statusOf(login), 200, "the unique mDNS name is an accepted Origin");
    const state = await get(s.http, "/control/api/state", "tinkerglass-ab12.local", `Cookie: ${cookieOf(login)}\r\n`);
    assert.equal(jsonOf(state).hostname, "tinkerglass-ab12.local");
  } finally { await stopServer(s); }
});

test("HTTP: the root always opens the GUI; a dead writer, a bad port and a bad path are ignored in /api/services", async () => {
  rmSync(srv.run, { recursive: true, force: true });
  mkdirSync(srv.run, { recursive: true });
  register(srv.run, "screencast", "Screen Cast", 47802, "/");
  let r = await get(srv.http, "/", ADDRESS);
  assert.equal(statusOf(r), 302);
  assert.equal(headerOf(r, "Location"), `http://${ADDRESS}/gui`);
  // a writer that is gone
  register(srv.run, "pcdisplay", "PC Display", 47803, "/", 999999, 1234567);
  // values out of range
  register(srv.run, "bad-port", "Bad", 70000, "/");
  register(srv.run, "bad-path", "Bad", 47804, "nope");
  register(srv.run, "bad-title", 'Bad "quoted"', 47805, "/");
  register(srv.run, "bad-path-char", "Bad", 47806, '/"><script>');
  r = await get(srv.http, "/", ADDRESS);
  assert.equal(headerOf(r, "Location"), `http://${ADDRESS}/gui`);
  const api = JSON.parse(bodyOf(await get(srv.http, "/api/services", ADDRESS)));
  assert.deepEqual(api.services, [
    { id: "screencast", title: "Screen Cast", port: 47802, path: "/" },
    { id: "control", title: "Goggle GUI", port: 80, path: "/gui" },
  ]);
});

test("HTTP: every registration appears in /api/services; a foreign Host redirects and a non-GET is refused", async () => {
  rmSync(srv.run, { recursive: true, force: true });
  mkdirSync(srv.run, { recursive: true });
  register(srv.run, "screencast", "Screen Cast", 47802, "/");
  register(srv.run, "pcdisplay", "PC Display", 47803, "/panel");
  const r = await get(srv.http, "/", ADDRESS);
  assert.equal(statusOf(r), 302);
  assert.equal(headerOf(r, "Location"), `http://${ADDRESS}/gui`);
  const api = JSON.parse(bodyOf(await get(srv.http, "/api/services", ADDRESS)));
  assert.deepEqual(api.services.map((x: { id: string }) => x.id), ["pcdisplay", "screencast", "control"]);

  const probe = await get(srv.http, "/", "connectivitycheck.gstatic.com");
  assert.equal(statusOf(probe), 302);
  assert.equal(headerOf(probe, "Location"), `http://${ADDRESS}/`);
  const post = await request(srv.http, `POST / HTTP/1.1\r\nHost: ${ADDRESS}\r\nConnection: close\r\n\r\n`);
  assert.equal(statusOf(post), 405);
  assert.equal(statusOf(await get(srv.http, "/nope")), 404);
});

test("HTTP: a CORS preflight for /api/services allows private network access, and only for an allowed origin", async () => {
  const preflight = (origin: string) => request(srv.http,
    `OPTIONS /api/services HTTP/1.1\r\nHost: ${ADDRESS}\r\nOrigin: ${origin}\r\n` +
    "Access-Control-Request-Method: GET\r\nAccess-Control-Request-Private-Network: true\r\nConnection: close\r\n\r\n");
  const ok = await preflight("https://popi.tech");
  assert.equal(statusOf(ok), 200);
  assert.equal(headerOf(ok, "Access-Control-Allow-Origin"), "https://popi.tech");
  assert.equal(headerOf(ok, "Access-Control-Allow-Private-Network"), "true");
  assert.match(headerOf(ok, "Access-Control-Allow-Methods"), /GET/);
  assert.match(headerOf(ok, "Access-Control-Allow-Methods"), /OPTIONS/);
  const bad = await preflight("http://evil.example");
  assert.equal(statusOf(bad), 200);
  assert.equal(headerOf(bad, "Access-Control-Allow-Origin"), "");
  assert.equal(headerOf(bad, "Access-Control-Allow-Private-Network"), "");
});

test("HTTP: nothing ever answers 204 to an Android probe; /release answers Apple's probe for that client only", async () => {
  rmSync(srv.run, { recursive: true, force: true });
  mkdirSync(srv.run, { recursive: true });
  const android = await get(srv.http, "/generate_204", "connectivitycheck.gstatic.com");
  assert.notEqual(statusOf(android), 204);
  assert.equal(statusOf(android), 302);
  assert.equal(statusOf(await get(srv.http, "/hotspot-detect.html", "captive.apple.com")), 302);
  const rel = await get(srv.http, "/release", ADDRESS);
  assert.equal(statusOf(rel), 204);
  const apple = await get(srv.http, "/hotspot-detect.html", "captive.apple.com");
  assert.equal(statusOf(apple), 200);
  assert.match(bodyOf(apple), /Success/);
  const released = await get(srv.http, "/generate_204", "connectivitycheck.gstatic.com");
  assert.equal(statusOf(released), 302, "only Apple's probe is answered after a release");
});

// ---- the plan's answer table, row by row ------------------------------------------------------

test("policy: the answer table of section 3, one row per line", () => {
  const A = "192.168.4.1";
  const rows: [string, string, string, boolean, number, number][] = [
    // row 1: an Apple probe name (or the agent) and a released client gets Success
    ["captive.apple.com", "", "/hotspot-detect.html", true, 0, KIND.apple],
    ["Captive.Apple.Com.", "", "/", true, 3, KIND.apple],
    ["example.com", "CaptiveNetworkSupport-355.60.2 wispr", "/", true, 0, KIND.apple],
    ["captive.apple.com", "", "/hotspot-detect.html", false, 0, KIND.redirect],
    ["example.com", "CaptiveNetworkSupport-355 wispr", "/", false, 0, KIND.redirect],
    // row 2: any other Host that is not the link's address, every probe and every stray request
    ["connectivitycheck.gstatic.com", "", "/generate_204", false, 0, KIND.redirect],
    ["www.msftconnecttest.com", "", "/connecttest.txt", true, 1, KIND.redirect],
    ["detectportal.firefox.com", "", "/canonical.html", false, 2, KIND.redirect],
    ["evil.example", "", "/", false, 1, KIND.redirect],
    ["evil.example", "", "/release", false, 1, KIND.redirect],
    ["evil.example", "", "/api/services", false, 1, KIND.redirect],
    [`${A}.evil.example`, "", "/", false, 1, KIND.redirect],
    [`${A}@evil.example`, "", "/", false, 1, KIND.redirect],
    [`${A}/x`, "", "/", false, 1, KIND.redirect],
    [`${A}:x`, "", "/", false, 1, KIND.redirect],
    [`${A} `, "", "/", false, 1, KIND.redirect],
    [`[::1]`, "", "/", false, 1, KIND.redirect],
    // the link's own root always opens the GUI, whatever is registered
    [A, "", "/", false, 1, KIND.gui],
    [`${A}:80`, "", "/?x=1", false, 1, KIND.gui],
    [A, "", "/", false, 0, KIND.gui],
    [A, "", "/", false, 2, KIND.gui],
    [A, "", "/", false, 8, KIND.gui],
    // rows 6 and 7
    [A, "", "/api/services", false, 5, KIND.services],
    [A, "", "/release", false, 0, KIND.release],
    [A, "", "/release", true, 0, KIND.release],
    // the rest of the address's paths
    [A, "", "/generate_204", false, 0, KIND.notfound],
    [A, "", "/hotspot-detect.html", true, 0, KIND.notfound],
    [A, "", "/release/", false, 0, KIND.notfound],
  ];
  for (const [host, agent, path, released, regs, want] of rows)
    assert.equal(decide("GET", host, agent, path, released, regs), want, JSON.stringify([host, agent, path, released, regs]));
  for (const method of ["POST", "HEAD", "OPTIONS", "get", ""])
    for (const host of [A, "captive.apple.com", "evil.example"]) assert.equal(decide(method, host, "", "/", true, 1), KIND.method, `${method} ${host}`);
});

test("policy: nothing but /release on the address answers 204, whatever the host, path, agent, release or registrations", () => {
  const names: string[] = contract.wifi.portal_names;
  const lines: string[] = [];
  for (const host of [...names, "192.168.4.1", "evil.example"])
    for (const path of ["/", "/generate_204", "/gen_204", "/library/test/success.html", "/ncsi.txt", "/api/services"])
      for (const agent of ["", "Dalvik/2.1.0", "CaptiveNetworkSupport-1"])
        for (const released of ["0", "1"])
          for (const regs of ["0", "1", "3"]) lines.push(["GET", host, agent, path, released, regs].join("\t"));
  const out = execFileSync(BIN, ["policy"], { input: lines.join("\n") + "\n", encoding: "utf8" }).trim().split("\n");
  assert.equal(out.length, lines.length);
  assert.ok(out.length > 1000);
  assert.ok(out.every((l) => !l.startsWith(`kind=${KIND.release} `)), "a request that is not /release was answered with the release row");
  const portal = readFileSync(join(MOD, "portal/portal.c"), "utf8");
  assert.equal(portal.match(/"204 /g)!.length, 1, "the one 204 status in the program is /release's");
  assert.match(portal, /case PORTAL_ANSWER_RELEASE:[^]*?204 No Content/);
});

// ---- mDNS ---------------------------------------------------------------------------------------

function mdnsQuery(name: string, qtype = 1, qclass = 1): Buffer {
  const labels = name.split(".").filter(Boolean);
  const parts: number[] = [0x12, 0x34, 0x00, 0x00, 0, 1, 0, 0, 0, 0, 0, 0];
  for (const l of labels) parts.push(l.length, ...Buffer.from(l, "ascii"));
  parts.push(0, qtype >> 8, qtype & 255, qclass >> 8, qclass & 255);
  return Buffer.from(parts);
}

function encodeDnsName(name: string): Buffer {
  const parts: number[] = [];
  for (const l of name.split(".").filter(Boolean)) parts.push(l.length, ...Buffer.from(l, "ascii"));
  parts.push(0);
  return Buffer.from(parts);
}

function checkMdnsReply(r: { status: number | null; stderr: Buffer; stdout: Buffer }, host = "tinkerglass.local", ttl = 120, cls = 0x8001, legacy = false) {
  assert.equal(r.status, 0, r.stderr?.toString());
  const out = r.stdout;
  assert.ok(out.length > 12);
  assert.equal(out[0] << 8 | out[1], legacy ? 0x1234 : 0, legacy ? "query ID echoed" : "ID 0 in a multicast reply");
  assert.equal(out[2] & 0xf0, 0x80);
  assert.equal(out[4] << 8 | out[5], legacy ? 1 : 0, legacy ? "one question echoed" : "no question section");
  assert.equal(out[6] << 8 | out[7], 1, "one answer");
  assert.equal(out[8] << 8 | out[9] | out[10] << 8 | out[11], 0);
  const enc = encodeDnsName(host);
  const prefix = legacy ? Buffer.concat([enc, Buffer.from([0, 1, 0, 1, 0xc0, 0x0c])]) : enc;
  assert.equal(out.length, 12 + prefix.length + 14, "reply length");
  assert.ok(out.subarray(12, 12 + prefix.length).equals(prefix), JSON.stringify(out));
  assert.ok(out.subarray(out.length - 4).equals(Buffer.from([192, 168, 4, 1])), JSON.stringify(out));
  assert.equal(out.readUInt16BE(out.length - 14), 1, "type A");
  assert.equal(out.readUInt32BE(out.length - 10), ttl, "TTL");
  assert.equal(out.readUInt16BE(out.length - 12), cls, cls === 1 ? "IN, no cache flush" : "IN with cache flush");
  assert.equal(out.readUInt16BE(out.length - 6), 4, "IPv4 length");
}

test("mDNS: the link hostname gets an A record; case, ANY and QU work; other names, AAAA and junk get nothing", () => {
  const ip = "192.168.4.1";
  const ask = (buf: Buffer, legacy = false) => spawnSync(BIN, legacy ? ["mdns", ip, "legacy"] : ["mdns", ip], { input: buf });
  checkMdnsReply(ask(mdnsQuery("tinkerglass.local")));
  checkMdnsReply(ask(mdnsQuery("TINkerglass.LOCAL")));
  const named = spawnSync(BIN, ["mdnsname", ip, "0", "tinkerglass-ab12.local"], { input: mdnsQuery("tinkerglass-ab12.local") });
  checkMdnsReply(named, "tinkerglass-ab12.local");
  assert.equal(spawnSync(BIN, ["mdnsname", ip, "0", "tinkerglass-ab12.local"], { input: mdnsQuery("tinkerglass-cd34.local") }).status, 1);
  checkMdnsReply(ask(mdnsQuery("tinkerglass.local", 255)));
  const uni = ask(mdnsQuery("tinkerglass.local", 1, 0x8001));
  checkMdnsReply(uni);
  assert.match(uni.stderr.toString(), /unicast/);
  const leg = ask(mdnsQuery("tinkerglass.local"), true);
  checkMdnsReply(leg, "tinkerglass.local", 10, 1, true);
  assert.match(leg.stderr.toString(), /unicast/);
  for (const bad of [mdnsQuery("tinkerglass.local", 28), mdnsQuery("other.local"),
    Buffer.from("not a dns packet"), Buffer.from([0, 0, 0x80, 0, 0, 1, 0, 0, 0, 0, 0, 0])])
    assert.equal(ask(bad).status, 1);
  const fuzz = spawnSync(BIN, ["mdnsfuzz", "3000", "88172645463325252"], { encoding: "utf8" });
  assert.equal(fuzz.status, 0, fuzz.stderr);
  assert.match(fuzz.stdout, /replies=\d+ drops=\d+/);
});

test("mDNS: compressed names answer, as Avahi's A+AAAA query; pointers into the header, forward or looping get nothing", () => {
  const ip = "192.168.4.1";
  const ask = (buf: Buffer, legacy = false) => spawnSync(BIN, legacy ? ["mdns", ip, "legacy"] : ["mdns", ip], { input: buf });
  const header = [0x12, 0x34, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0];
  const header1 = [0x12, 0x34, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0];
  const name = Buffer.from([11, ...Buffer.from("tinkerglass"), 5, ...Buffer.from("local"), 0]);
  // one A question for the name, then AAAA with the name as a pointer to offset 12 (Avahi's shape)
  const avahi = Buffer.from([...header, ...name, 0, 1, 0, 1, 0xc0, 0x0c, 0, 28, 0, 1]);
  checkMdnsReply(ask(avahi));
  // AAAA uncompressed first, then the matching A question through a pointer
  const aaaaFirst = Buffer.from([...header, ...name, 0, 28, 0, 1, 0xc0, 0x0c, 0, 1, 0, 1]);
  checkMdnsReply(ask(aaaaFirst));
  // pointer to a pointer: tinkerglass.local at Q1 (AAAA), extra.<ptr> at Q2 (AAAA), Q3 points to Q2's pointer bytes (A)
  const ptrptr = Buffer.from([
    ...header.slice(0, 5), 3, 0, 0, 0, 0, 0, 0,
    ...name, 0, 28, 0, 1,
    5, ...Buffer.from("extra"), 0xc0, 0x0c, 0, 28, 0, 1,
    0xc0, 0x29, 0, 1, 0, 1,
  ]);
  checkMdnsReply(ask(ptrptr));
  // suffix compression: "foo.tinkerglass.local" points after "foo" to the name at offset 12
  const suffix = Buffer.from([...header, ...name, 0, 1, 0, 1, 3, ...Buffer.from("foo"), 0xc0, 0x0c, 0, 1, 0, 1]);
  const named = spawnSync(BIN, ["mdnsname", ip, "0", "foo.tinkerglass.local"], { input: suffix });
  checkMdnsReply(named, "foo.tinkerglass.local");
  // a pointer into the header that would match hostname "a" if `to < 12` were not checked
  const intoHeader = Buffer.from([0x12, 0x34, 0, 0, 0, 1, 0, 0, 0, 1, 0x61, 0, 0xc0, 0x09, 0, 1, 0, 1]);
  assert.equal(spawnSync(BIN, ["mdnsname", ip, "0", "a"], { input: intoHeader }).status, 1);
  for (const bad of [
    Buffer.from([...header1, 0xc0, 0x0c, 0, 1, 0, 1]),                                // pointer to itself
    Buffer.from([...header1, 0xc0, 0x12, 0, 1, 0, 1, ...name]),                       // forward pointer to a valid name at offset 18
    Buffer.from([...header1, 1, 0x61, 0xc0, 0x0c, 0, 1, 0, 1]),                       // a label then a pointer back to it: a loop
  ]) assert.equal(ask(bad).status, 1);
});

// ---- DNS: more ----------------------------------------------------------------------------------

test("DNS: a response, a label with a dot or a NUL, a pointer into the header and several questions are dropped", async () => {
  const noReply = async (p: Buffer, why: string) => assert.equal(await dns(srv.dns, p), null, why);
  const response = Buffer.from(query("captive.apple.com", 1));
  response[2] |= 0x80;
  await noReply(response, "a packet that is itself a response");
  const dotted = Buffer.concat([query("x", 1).subarray(0, 12), Buffer.from([17]), Buffer.from("captive.apple.com"), Buffer.from([0, 0, 1, 0, 1])]);
  await noReply(dotted, "one label that holds dots");
  const nul = Buffer.concat([query("x", 1).subarray(0, 12), Buffer.from([8]), Buffer.from("a\0b.test"), Buffer.from([0, 0, 1, 0, 1])]);
  await noReply(nul, "a NUL inside a label");
  const intoHeader = Buffer.from(query("a.example", 1));
  intoHeader.writeUInt16BE(0xc000, 12);
  await noReply(intoHeader, "a pointer into the header");
  const two = Buffer.from(query("captive.apple.com", 1));
  two.writeUInt16BE(2, 4);
  await noReply(two, "two questions");
  const status = Buffer.from(query("captive.apple.com", 1));
  status[2] = 0x10;
  await noReply(status, "opcode STATUS");
  const huge = Buffer.concat([query("x", 1).subarray(0, 12), ...Array.from({ length: 5 }, () => Buffer.concat([Buffer.from([63]), Buffer.alloc(63, 0x61)])), Buffer.from([0, 0, 1, 0, 1])]);
  await noReply(huge, "a name over 255 bytes");
  const ok = await dns(srv.dns, query("captive.apple.com", 1));
  assert.ok(ok, "the same server still answers a valid query");
});

test("DNS: at most portal_dns_per_s answers in a second, whatever the number of queries", async () => {
  await sleep(1100);
  const udp = createSocket("udp4");
  let got = 0;
  udp.on("message", () => got++);
  await new Promise<void>((ok) => udp.bind(0, ADDRESS, () => ok()));
  for (let i = 0; i < 200; i++) udp.send(query("captive.apple.com", 1, i), srv.dns, ADDRESS, () => {});
  await sleep(600);
  await new Promise<void>((ok) => udp.close(() => ok()));
  const limit = contract.network.portal_dns_per_s;
  assert.ok(got >= 1, "some are answered");
  assert.ok(got <= 2 * limit, `${got} answers to 200 queries, limit ${limit} a second`);
  await sleep(1100);
});

test("DNS: a seeded fuzz of valid, mutated and random packets, every reply well formed, under the sanitizers when the compiler has them", () => {
  for (const seed of [1, 7, 20261209]) {
    const r = spawnSync(BIN, ["dnsfuzz", "300000", String(seed)], { encoding: "utf8", timeout: 120000 });
    assert.equal(r.status, 0, `seed ${seed}: ${r.stderr}${r.stdout}`);
    assert.match(r.stdout, /^replies=\d+ drops=\d+$/m);
  }
  assert.ok(sanitized || process.env.TG_ASAN !== "1", "TG_ASAN=1 asks for the sanitizers");
});

test("DNS over UDP: 10,000 mutated queries, then the server still answers and exits cleanly", async () => {
  await sleep(1100);
  const udp = createSocket("udp4");
  await new Promise<void>((ok) => udp.bind(0, ADDRESS, () => ok()));
  let x = 2463534242;
  const next = () => { x ^= x << 13; x >>>= 0; x ^= x >>> 17; x ^= x << 5; x >>>= 0; return x; };
  const base = query("captive.apple.com", 1);
  for (let i = 0; i < 10000; i++) {
    const b = Buffer.from(base.subarray(0, next() % (base.length + 1)));
    for (let k = next() % 4; k && b.length; k--) b[next() % b.length] = next() & 0xff;
    udp.send(b, srv.dns, ADDRESS, () => {});
  }
  await sleep(300);
  await new Promise<void>((ok) => udp.close(() => ok()));
  await sleep(1100);
  const r = await dns(srv.dns, query("captive.apple.com", 1));
  assert.ok(r && r.readUInt16BE(6) === 1);
});

// ---- HTTP: limits, parsing, CORS --------------------------------------------------------------

/** A connection that is held open: what it receives, and when the server closed it. */
function held(port: number, first: string, from?: string) {
  const c = connect({ port, host: ADDRESS, localAddress: from });
  let data = "";
  const t0 = Date.now();
  const closed = new Promise<number>((ok) => {
    c.on("data", (d) => (data += d));
    c.on("close", () => ok(Date.now() - t0));
    c.on("error", () => {});
    setTimeout(() => { c.destroy(); ok(99999); }, 6000).unref();
  });
  c.on("connect", () => c.write(first));
  return { c, closed, data: () => data };
}

test("HTTP: a head that stalls is closed with no answer at 2 s, also when it drips a byte at a time", async () => {
  const slow = held(srv.http, "GET / HTTP/1.1\r\nHost: x");
  const drip = held(srv.http, "GET / HTTP/1.1\r\n");
  const timer = setInterval(() => { if (!drip.c.destroyed) drip.c.write("X-A: b\r\n"); }, 300);
  const [a, b] = await Promise.all([slow.closed, drip.closed]);
  clearInterval(timer);
  for (const ms of [a, b]) assert.ok(ms >= 1800 && ms < 3500, `closed after ${ms} ms`);
  assert.equal(slow.data(), "");
  assert.equal(drip.data(), "");
});

test("HTTP: a head over 2048 bytes is closed with no answer, however it is split", async () => {
  const big = held(srv.http, `GET / HTTP/1.1\r\nHost: ${ADDRESS}\r\nX-Pad: ${"a".repeat(3000)}\r\n\r\n`);
  assert.ok(await big.closed < 1500);
  assert.equal(big.data(), "");
  const nl = held(srv.http, "a".repeat(5000));
  assert.ok(await nl.closed < 1500);
  assert.equal(nl.data(), "");
  const fits = await request(srv.http, `GET /nope HTTP/1.1\r\nHost: ${ADDRESS}\r\nX-Pad: ${"a".repeat(1800)}\r\n\r\n`);
  assert.equal(statusOf(fits), 404, "a head under the limit is answered");
});

test("HTTP: stalled connections do not hold the others up; the ninth is refused until slots return; 200 junk connections leave it serving", async () => {
  const stalled = Array.from({ length: 6 }, () => held(srv.http, "GET / HT"));
  await sleep(100);
  const t0 = Date.now();
  assert.equal(statusOf(await get(srv.http, "/nope")), 404);
  assert.ok(Date.now() - t0 < 800, `answered in ${Date.now() - t0} ms beside six stalled connections`);
  const more = [held(srv.http, "GET / HT"), held(srv.http, "GET / HT")];
  await sleep(100);
  try {
    const ninth = await request(srv.http, `GET /nope HTTP/1.1\r\nHost: ${ADDRESS}\r\n\r\n`, undefined, true);
    assert.equal(ninth, "", "the table is full: no answer");
  } finally {
    await Promise.all([...stalled, ...more].map((h) => h.closed));
  }
  assert.equal(statusOf(await get(srv.http, "/nope")), 404, "slots are back");
  for (let i = 0; i < 200; i++) {
    const c = connect({ port: srv.http, host: ADDRESS });
    c.on("error", () => {});
    c.on("connect", () => { c.write(Buffer.from([i & 0xff, 0x00, 0xff, 0x0a])); c.destroy(); });
  }
  await sleep(400);
  assert.equal(statusOf(await get(srv.http, "/nope")), 404, "still serving after 200 junk connections");
});

test("HTTP: header names are case-blind, a second Host or a malformed head is a 400, and only the head counts", async () => {
  assert.equal(statusOf(await request(srv.http, "GET /generate_204 HTTP/1.1\r\nhost: connectivitycheck.gstatic.com\r\n\r\n")), 302);
  assert.equal(statusOf(await request(srv.http, `GET / HTTP/1.1\r\nHOST:\t${ADDRESS} \r\n\r\n`)), statusOf(await get(srv.http, "/")), "HOST: with a tab and trailing blank");
  assert.equal(statusOf(await request(srv.http, `GET / HTTP/1.1\r\nHost: evil.example\r\nHost: ${ADDRESS}\r\n\r\n`)), 400, "two Host headers");
  assert.equal(statusOf(await request(srv.http, `GET / HTTP/1.1\r\nHost: evil.example\r\n\r\nHost: ${ADDRESS}\r\n\r\n`)), 302, "a Host after the blank line is not a header");
  assert.equal(statusOf(await request(srv.http, `GET /\r\n\r\n`)), 400, "no version");
  assert.equal(statusOf(await request(srv.http, `GET\r\nHost: ${ADDRESS}\r\n\r\n`)), 400, "no target");
  assert.equal(statusOf(await request(srv.http, `GET /${"a".repeat(600)} HTTP/1.1\r\nHost: ${ADDRESS}\r\n\r\n`)), 400, "a target over 511 bytes");
  assert.equal(statusOf(await request(srv.http, `GET / HTTP/1.1\r\nHost: ${"h".repeat(300)}\r\n\r\n`)), 400, "a Host over 255 bytes");
  assert.equal(statusOf(await request(srv.http, `GET / HTTP/1.1\r\nHost: ${ADDRESS}\r\nBroken\r\n\r\n`)), statusOf(await get(srv.http, "/")), "a header line without a colon is ignored");
  assert.equal(statusOf(await request(srv.http, `GET / HTTP/1.1\nHost: evil.example\n\n`)), 302, "bare LF line ends");
  assert.equal(statusOf(await request(srv.http, `GET / HTTP/1.1\r\nHost: ${ADDRESS}\r\nX: a\0b\r\n\r\n`)), 400, "a NUL in the head");
  // the Host decides, and a Host that merely starts like the address is another host
  const evil = await get(srv.http, "/", `${ADDRESS}.evil.example`);
  assert.equal(statusOf(evil), 302);
  assert.equal(headerOf(evil, "Location"), `http://${ADDRESS}/`, "the redirect names our address, never the client's Host");
  assert.equal(headerOf(await get(srv.http, "/", "evil.example\r\nSet-Cookie: x=1"), "Set-Cookie"), "", "no header can be injected through Host");
});

test("HTTP: CORS on every answer the rule applies to: https and the machine's own page echo, nothing else does", async () => {
  rmSync(srv.run, { recursive: true, force: true });
  mkdirSync(srv.run, { recursive: true });
  const answers: [string, (origin: string) => Promise<string>][] = [
    ["root 302", (o) => get(srv.http, "/", ADDRESS, `Origin: ${o}\r\n`)],
    ["/api/services 200", (o) => get(srv.http, "/api/services", ADDRESS, `Origin: ${o}\r\n`)],
    ["404", (o) => get(srv.http, "/nope", ADDRESS, `Origin: ${o}\r\n`)],
    ["302 for a probe", (o) => get(srv.http, "/generate_204", "connectivitycheck.gstatic.com", `Origin: ${o}\r\n`)],
    ["204 release", (o) => get(srv.http, "/release", ADDRESS, `Origin: ${o}\r\n`)],
    ["405", (o) => request(srv.http, `POST / HTTP/1.1\r\nHost: ${ADDRESS}\r\nOrigin: ${o}\r\n\r\n`)],
  ];
  for (const [name, reply] of [
    ["control page", await get(srv.http, "/control", ADDRESS, "Origin: https://x.example\r\n")],
    ["control api", await get(srv.http, "/control/api/state", ADDRESS, "Origin: https://x.example\r\n")],
  ] as const) {
    assert.equal(headerOf(reply, "Access-Control-Allow-Origin"), "", name);
  }
  const wanted = ["https://x.example", "https://phone.local:8443", "http://localhost:5173", "http://localhost", "http://127.0.0.1:3000"];
  const refused = ["http://evil.example", "http://localhost.evil.example", "http://127.0.0.1.evil.example", "http://localhost:80a", "http://localhost:123456",
    "null", "https://", "https://bad host", "https://a\"b", "ftp://x", "http://192.168.4.1:47802"];
  for (const [name, ask] of answers) {
    for (const o of wanted) {
      const r = await ask(o);
      assert.equal(headerOf(r, "Access-Control-Allow-Origin"), o, `${name}: ${o}`);
      assert.equal(headerOf(r, "Access-Control-Allow-Private-Network"), "true", `${name}: ${o}`);
    }
    for (const o of refused) {
      const r = await ask(o);
      assert.equal(headerOf(r, "Access-Control-Allow-Origin"), "", `${name}: ${o}`);
      assert.equal(headerOf(r, "Access-Control-Allow-Private-Network"), "", `${name}: ${o}`);
    }
    assert.equal(headerOf(await ask("https://x.example"), "Vary"), "Origin", name);
  }
});

// ---- /release, registrations, binding ---------------------------------------------------------

test("/release marks only the calling client's address, and only Apple's probe is answered Success for it", async () => {
  const s = await startServer();
  try {
    const apple = (from: string) => get(s.http, "/hotspot-detect.html", "captive.apple.com", "", from);
    assert.equal(statusOf(await apple("127.0.0.2")), 302);
    assert.equal(statusOf(await get(s.http, "/release", ADDRESS, "", "127.0.0.2")), 204);
    assert.equal(statusOf(await apple("127.0.0.2")), 200, "the client that released");
    assert.equal(statusOf(await apple("127.0.0.3")), 302, "another client is not released");
    assert.equal(statusOf(await apple(ADDRESS)), 302, "nor is the one the server itself shares a host with");
    assert.equal(statusOf(await get(s.http, "/generate_204", "connectivitycheck.gstatic.com", "", "127.0.0.2")), 302, "an Android probe stays a redirect");
    assert.equal(statusOf(await get(s.http, "/", "connectivitycheck.gstatic.com", "", "127.0.0.2")), 302);
    assert.equal(statusOf(await get(s.http, "/release", "evil.example", "", "127.0.0.4")), 302, "a foreign Host cannot release");
    assert.equal(statusOf(await apple("127.0.0.4")), 302);
  } finally { await stopServer(s); }
});

test("/release: 32 addresses are kept in RAM, the oldest makes room for a new one, and nothing is written", async () => {
  const s = await startServer();
  try {
    const max: number = contract.network.portal_released_max;
    assert.equal(max, 32);
    const addr = (i: number) => `127.0.1.${i + 1}`;
    for (let i = 0; i < max + 1; i++) assert.equal(statusOf(await get(s.http, "/release", ADDRESS, "", addr(i))), 204);
    const apple = (i: number) => get(s.http, "/hotspot-detect.html", "captive.apple.com", "", addr(i)).then(statusOf);
    assert.equal(await apple(0), 302, "the first address was pushed out by the 33rd");
    assert.equal(await apple(1), 200, "the second is still released");
    assert.equal(await apple(max), 200, "the 33rd is released");
    assert.equal(statusOf(await get(s.http, "/release", ADDRESS, "", addr(0))), 204);
    assert.equal(await apple(0), 200, "a released-again client gets in once more");
    assert.equal(await apple(1), 302, "and pushes out the next oldest");
  } finally { await stopServer(s); }
});

test("/release: one client calling it again and again does not push another client out", async () => {
  const s = await startServer();
  try {
    const apple = (from: string) => get(s.http, "/hotspot-detect.html", "captive.apple.com", "", from).then(statusOf);
    await get(s.http, "/release", ADDRESS, "", "127.0.0.2");
    for (let i = 0; i < 40; i++) await get(s.http, "/release", ADDRESS, "", "127.0.0.3");
    assert.equal(await apple("127.0.0.3"), 200);
    assert.equal(await apple("127.0.0.2"), 200, "the first client is still released");
  } finally { await stopServer(s); }
});

test("HTTP: a request without a Host (HTTP/1.0) is read as for the link's own address", async () => {
  const r = await request(srv.http, "GET / HTTP/1.0\r\n\r\n");
  assert.equal(statusOf(r), statusOf(await get(srv.http, "/")));
  assert.equal(statusOf(await request(srv.http, "GET /release HTTP/1.0\r\n\r\n")), 204);
});

test("registrations: none, one, several in id order; a link, a FIFO, a dead or zombie writer, odd ids and values are ignored", async () => {
  const s = await startServer();
  try {
    const services = async () => JSON.parse(bodyOf(await get(s.http, "/api/services"))).services as { id: string }[];
    assert.deepEqual(await services(), [{ id: "control", title: "Goggle GUI", port: 80, path: "/gui" }]);
    register(s.run, "zeta", "Zeta", 47810, "/z");
    register(s.run, "alpha", "Alpha", 47811, "/a?x=1");
    assert.deepEqual((await services()).map((x) => x.id), ["alpha", "zeta", "control"]);
    const good = readFileSync(join(s.run, "alpha/portal"));
    mkdirSync(join(s.run, "linked"));
    symlinkSync(join(s.run, "alpha/portal"), join(s.run, "linked/portal"));
    mkdirSync(join(s.run, "fifo"));
    execFileSync("mkfifo", [join(s.run, "fifo/portal")]);
    mkdirSync(join(s.run, 'bad"id'));
    writeFileSync(join(s.run, 'bad"id/portal'), good);
    mkdirSync(join(s.run, "a".repeat(40)));
    writeFileSync(join(s.run, "a".repeat(40), "portal"), good);
    mkdirSync(join(s.run, ".hidden"));
    writeFileSync(join(s.run, ".hidden/portal"), good);
    register(s.run, "nolead", "No lead", 47812, "x/y");
    register(s.run, "space", "Space", 47813, "/a b");
    register(s.run, "quote", "Quote", 47814, "/a'b");
    register(s.run, "port0", "Port zero", 0, "/");
    register(s.run, "highbit", "Caf\u00e9", 47815, "/");
    register(s.run, "pid1", "Init", 47816, "/", 1, 1);
    register(s.run, "longtitle", "T".repeat(60), 47817, "/");
    const zombie = spawn("/bin/sh", ["-c", "exit 0"]);
    await new Promise((ok) => zombie.on("spawn", ok));
    register(s.run, "ghost", "Ghost", 47818, "/", zombie.pid!, 1);
    writeFileSync(join(s.run, "alpha/other"), "x");
    const t0 = Date.now();
    assert.deepEqual((await services()).map((x) => x.id), ["alpha", "zeta", "control"]);
    assert.ok(Date.now() - t0 < 1000, "a FIFO in the run root does not block the portal");
    const page = await get(s.http, "/");
    assert.equal(statusOf(page), 302);
    assert.equal(headerOf(page, "Location"), `http://${ADDRESS}/gui`);
  } finally { await stopServer(s); }
});

test("registrations: more than eight are cut at eight and the answer is still valid JSON", async () => {
  const s = await startServer();
  try {
    for (let i = 0; i < 12; i++) register(s.run, `mod${String(i).padStart(2, "0")}`, `Service ${i}`, 47900 + i, "/");
    const api = JSON.parse(bodyOf(await get(s.http, "/api/services")));
    assert.equal(api.services.length, 9, "eight registrations plus the built-in control page");
    assert.equal(api.services.at(-1).id, "control");
    assert.equal(statusOf(await get(s.http, "/")), 302);
  } finally { await stopServer(s); }
});

// ---- goggle control page (/control) ----------------------------------------------------------

const MENU = [
  "core.settings.0\t100\ttinkerglass\tThe installed mods\t\tcore/bin/tinkerglass_settings\t\tapp",
  "demo.0\t200\tDemo App\tA demo\t\tmods/demo/bin/demo\t\tapp",
  "hidden.0\t210\tHidden\t\t\tmods/hidden/bin/h\t\thidden",
  "toggle.0\t220\tToggle\t\t\tmods/toggle/bin/t\t\ttoggle\ttoggle/state",
  "action.0\t230\tDo Thing\tRuns once\t\tmods/action/bin/a\t\taction",
  "quoted.0\t240\tThe \"App\"\t\t\tmods/q/bin/q\t\tapp",
  "screencast.0\t250\tScreen Cast\tStream\t\tmods/screencast/bin/screencast_bridge\t\ttoggle\tscreencast/status",
  "foxhunt.0\t205\tFox Hunt\tFind a transmitter\t\tmods/foxhunt/bin/foxhunt\t\tapp",
].join("\n") + "\n";

test("control: the GUI page is served at /gui and /control on the link's address, no CORS, with a locked-down CSP and no PIN in it", async () => {
  const s = await startServer({ menu: MENU });
  try {
    for (const path of ["/gui", "/gui/", "/control", "/control?"]) {
      const r = await get(s.http, path, ADDRESS, "Origin: https://x.example\r\n");
      assert.equal(statusOf(r), 200, path);
      assert.match(headerOf(r, "Content-Type"), /text\/html/, path);
      assert.equal(headerOf(r, "Access-Control-Allow-Origin"), "", path);
      assert.equal(headerOf(r, "X-Frame-Options"), "DENY", path);
      assert.match(headerOf(r, "Content-Security-Policy"), /frame-ancestors 'none'/, path);
      assert.match(headerOf(r, "Content-Security-Policy"), new RegExp(`frame-src http://${ADDRESS}:47802`), path);
      assert.match(bodyOf(r), /Tinkerglass/, path);
      assert.match(bodyOf(r), /role="tablist"/, path);
      assert.match(bodyOf(r), /inputmode="numeric"/, path);
      assert.doesNotMatch(bodyOf(r), /0000|control_pin/, path);
      assert.doesNotMatch(bodyOf(r), /[\u2014\u2013]/, path);
      assert.equal(bodyOf(r), readFileSync(s.gui, "utf8"));
    }
    assert.equal(statusOf(await get(s.http, "/gui", "evil.example")), 302);
    assert.equal(statusOf(await request(s.http, `POST /gui HTTP/1.1\r\nHost: ${ADDRESS}\r\n\r\n`)), 405);
    assert.equal(statusOf(await get(s.http, "/gui/nope")), 404);
    assert.equal(statusOf(await get(s.http, "/control/nope")), 404);
    for (const path of ["/gui/manifest.webmanifest", "/control/manifest.webmanifest"]) {
      const man = await get(s.http, path, ADDRESS, "Origin: https://x.example\r\n");
      assert.equal(statusOf(man), 200, path);
      assert.match(headerOf(man, "Content-Type"), /application\/manifest\+json/, path);
      assert.equal(headerOf(man, "X-Frame-Options"), "DENY", path);
      assert.equal(headerOf(man, "Access-Control-Allow-Origin"), "", path);
      const meta = JSON.parse(bodyOf(man));
      assert.equal(meta.name, "Tinkerglass");
      assert.equal(meta.start_url, "/gui");
      assert.equal(meta.scope, "/");
      assert.equal(meta.display, "standalone");
      assert.deepEqual(meta.icons.map((icon: { src: string; sizes: string; purpose: string }) => [icon.src, icon.sizes, icon.purpose]), [
        ["/gui/icon-192.png", "192x192", "any"],
        ["/gui/icon-512.png", "512x512", "any"],
        ["/gui/maskable-512.png", "512x512", "maskable"],
      ]);
      assert.equal(statusOf(await request(s.http, `POST ${path} HTTP/1.1\r\nHost: ${ADDRESS}\r\n\r\n`)), 405, path);
    }
    for (const [path, file] of [["/gui/icon-192.png", "icon-192.png"], ["/gui/icon-512.png", "icon-512.png"],
      ["/gui/maskable-512.png", "maskable-512.png"], ["/control/icon-192.png", "icon-192.png"]]) {
      const raw = await requestBuffer(s.http, `GET ${path} HTTP/1.1\r\nHost: ${ADDRESS}\r\nConnection: close\r\n\r\n`);
      const sep = raw.indexOf("\r\n\r\n");
      const head = raw.subarray(0, sep).toString("latin1");
      assert.match(head, /^HTTP\/1\.1 200 OK\r\n/, path);
      assert.match(head, /\r\nContent-Type: image\/png\r\n/i, path);
      assert.match(head, /\r\nCache-Control: no-store\r\n/i, path);
      assert.doesNotMatch(head, /X-Frame-Options/, path);
      assert.deepEqual(raw.subarray(sep + 4), readFileSync(join(MOD, "assets", file)), path);
    }
    assert.equal(statusOf(await request(s.http, `POST /gui/icon-192.png HTTP/1.1\r\nHost: ${ADDRESS}\r\n\r\n`)), 405);
  } finally { await stopServer(s); }
});

test("control API: UTF-8 labels survive JSON encoding in state and settings", async () => {
  const s = await startServer({
    menu: "demo.0\t200\tCafé · 机\tDemo\t\tmods/demo/bin/demo\t\t\t\n",
    settings: DEFAULT_SETTINGS.replace("Mode\tfast|slow", "Mode · 机\tfast|slow").replace("\tName\n", "\tNom · 机\n"),
  });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const cookie = `Cookie: ${cookieOf(login)}\r\n`;
    const state = JSON.parse(bodyOf(await get(s.http, "/control/api/state", ADDRESS, cookie)));
    assert.equal(state.apps.find((a: { id: string }) => a.id === "demo.0").label, "Café · 机");
    const cfg = JSON.parse(bodyOf(await get(s.http, "/control/api/config", ADDRESS, cookie)));
    const demo = cfg.mods.find((m: { id: string }) => m.id === "demo");
    assert.equal(demo.fields.find((f: { key: string }) => f.key === "mode").label, "Mode · 机");
    assert.equal(demo.fields.find((f: { key: string }) => f.key === "name").label, "Nom · 机");
  } finally { await stopServer(s); }
});

test("control API: wrong PIN is generic, the default 0000 logs in with an HttpOnly SameSite=Strict cookie, state lists apps", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const unauth = await get(s.http, "/control/api/state");
    assert.equal(statusOf(unauth), 401);
    assert.deepEqual(JSON.parse(bodyOf(unauth)), { ok: false, error: "PIN required" });
    assert.equal(headerOf(unauth, "Set-Cookie"), "");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000")), 403, "the custom header is required");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, "X-Tinkerglass-Control: 1\r\nOrigin: https://evil.example\r\n")), 403, "a foreign Origin is refused");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL + `Origin: http://${ADDRESS}:${s.http}\r\n`)), 200, "the link's own Origin passes");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL + "Origin: http://tinkerglass.local\r\n")), 200, "the legacy mDNS name passes");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL + `Origin: http://tinkerglass.local:${s.http}\r\n`)), 200, "the legacy mDNS name with a port passes");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL + "Origin: https://tinkerglass.local\r\n")), 403, "https is not the portal's origin");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL + "Origin: http://tinkerglass.local.evil.example\r\n")), 403, "a suffix trick is refused");
    const bad = await post(s.http, "/control/api/login", "pin=1111", ADDRESS, CTL);
    assert.equal(statusOf(bad), 401);
    assert.deepEqual(JSON.parse(bodyOf(bad)), { ok: false, error: "Not accepted" });
    assert.equal(headerOf(bad, "Set-Cookie"), "");
    const badShort = await post(s.http, "/control/api/login", "pin=1", ADDRESS, CTL);
    assert.equal(statusOf(badShort), 401);
    assert.deepEqual(JSON.parse(bodyOf(badShort)), JSON.parse(bodyOf(bad)), "the same generic answer for a wrong length");
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    assert.equal(statusOf(login), 200);
    assert.deepEqual(JSON.parse(bodyOf(login)), { ok: true });
    const setCookie = headerOf(login, "Set-Cookie");
    assert.match(setCookie, /^tgctl=[0-9a-f]{32}; HttpOnly; SameSite=Strict; Path=\/control; Max-Age=3600$/);
    assert.doesNotMatch(bodyOf(login), /0000|tgctl/);
    const cookie = cookieOf(login);
    const state = await get(s.http, "/control/api/state", ADDRESS, `Cookie: ${cookie}\r\n`);
    assert.equal(statusOf(state), 200);
    const data = JSON.parse(bodyOf(state));
    assert.equal(data.ok, true);
    assert.equal(data.pin_digits, 4);
    assert.deepEqual(data.apps, [
      { id: "core.settings.0", label: "tinkerglass" },
      { id: "demo.0", label: "Demo App" },
      { id: "action.0", label: "Do Thing" },
      { id: "quoted.0", label: 'The "App"' },
      { id: "foxhunt.0", label: "Fox Hunt" },
    ], "hidden and toggle entries are left out");
    assert.doesNotMatch(bodyOf(state), /0000/);
    // a cookie is bound to the client address that logged in
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, `Cookie: ${cookie}\r\n`, "127.0.0.2")), 401);
    // logout clears the cookie and forgets the token
    const logout = await post(s.http, "/control/api/logout", "", ADDRESS, `${CTL}Cookie: ${cookie}\r\n`);
    assert.equal(statusOf(logout), 200);
    assert.match(headerOf(logout, "Set-Cookie"), /^tgctl=; HttpOnly; SameSite=Strict; Path=\/control; Max-Age=0$/);
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, `Cookie: ${cookie}\r\n`)), 401);
    // no response ever echoes CORS to a control API
    assert.equal(headerOf(state, "Access-Control-Allow-Origin"), "");
    assert.doesNotMatch(s.err(), /0000|1111/);
  } finally { await stopServer(s); }
});

test("control PIN: read from the config on each login, leading zeros kept, invalid config falls back to 0000", async () => {
  const s = await startServer({ pin: "0042" });
  try {
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL)), 401);
    const ok = await post(s.http, "/control/api/login", "pin=0042", ADDRESS, CTL);
    assert.equal(statusOf(ok), 200);
    // changing the config takes effect without restarting the portal
    writeFileSync(s.config, "mode=hotspot\ncontrol_pin=1357\n");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0042", ADDRESS, CTL)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=1357", ADDRESS, CTL)), 200);
    // an invalid stored PIN is not accepted; the fresh default 0000 is
    writeFileSync(s.config, "mode=hotspot\ncontrol_pin=12\n");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=12", ADDRESS, CTL)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL)), 200);
    rmSync(s.config);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL)), 200);
  } finally { await stopServer(s); }
});

test("control PIN: failed logins per client lock that client out after fails_max, another client still logs in", async () => {
  const s = await startServer({ pin: "2468" });
  try {
    for (let i = 0; i < contract.network.control_fails_max; i++)
      assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL, "127.0.0.5")), 401, `failure ${i + 1}`);
    const locked = await post(s.http, "/control/api/login", "pin=2468", ADDRESS, CTL, "127.0.0.5");
    assert.equal(statusOf(locked), 429);
    assert.deepEqual(JSON.parse(bodyOf(locked)), { ok: false, error: "Too many attempts" });
    assert.equal(headerOf(locked, "Set-Cookie"), "");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=2468", ADDRESS, CTL, "127.0.0.6")), 200);
  } finally { await stopServer(s); }
});

test("control actions: keys write evdev events, launch writes a core.menu request, reload writes reload.req; all need the session and CSRF header", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const cookie = cookieOf(login);
    const auth = `${CTL}Cookie: ${cookie}\r\n`;
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=key&key=UP", ADDRESS, CTL)), 401, "no session");
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=key&key=UP", ADDRESS, `Cookie: ${cookie}\r\n`)), 403, "no CSRF header");
    const up = await post(s.http, "/control/api/action", "action=key&key=UP", ADDRESS, auth);
    assert.equal(statusOf(up), 200);
    const ev = readFileSync(join(s.input, "event3"));
    assert.equal(ev.length, 4 * 24, "key down, SYN, key up, SYN");
    const at = (i: number, off: number) => ev.readUInt16LE(i * 24 + off);
    assert.deepEqual([at(0, 16), at(0, 18), ev.readInt32LE(20)], [1, 108, 1]);
    assert.deepEqual([at(1, 16), at(1, 18), ev.readInt32LE(24 + 20)], [0, 0, 0]);
    assert.deepEqual([at(2, 16), at(2, 18), ev.readInt32LE(48 + 20)], [1, 108, 0]);
    assert.deepEqual([at(3, 16), at(3, 18), ev.readInt32LE(72 + 20)], [0, 0, 0]);
    const back = await post(s.http, "/control/api/action", "action=key&key=BACK", ADDRESS, auth);
    assert.equal(statusOf(back), 200);
    const ev0 = readFileSync(join(s.input, "event0"));
    assert.equal(ev0.readUInt16LE(16), 1);
    assert.equal(ev0.readUInt16LE(18), 158);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=key&key=HOME", ADDRESS, auth)), 400);
    // launch: only entries the state lists (not hidden, not toggle)
    const launch = await post(s.http, "/control/api/action", "action=launch&entry=demo.0", ADDRESS, auth);
    assert.equal(statusOf(launch), 200);
    const menuDir = join(s.run, "menu");
    const files = readdirSync(menuDir).filter((f) => f.startsWith("launch-control-"));
    assert.equal(files.length, 1);
    assert.equal(readFileSync(join(menuDir, files[0]), "utf8"), "demo.0\n");
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=launch&entry=hidden.0", ADDRESS, auth)), 404);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=launch&entry=toggle.0", ADDRESS, auth)), 404);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=launch&entry=nope.0", ADDRESS, auth)), 404);
    // reload writes the UI reload flag atomically
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=reload", ADDRESS, auth)), 200);
    assert.equal(readFileSync(join(s.run, "reload.req"), "utf8"), "control\n");
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=explode", ADDRESS, auth)), 400);
    // a missing input node is a failed action, not a crash
    rmSync(join(s.input, "event3"));
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=key&key=UP", ADDRESS, auth)), 503);
    // an oversized body is refused before it is read
    const big = await request(s.http, `POST /control/api/login HTTP/1.1\r\nHost: ${ADDRESS}\r\nContent-Length: ${contract.network.control_body_max + 1}\r\n${CTL}Connection: close\r\n\r\n`);
    assert.equal(statusOf(big), 413);
  } finally { await stopServer(s); }
});

test("hosted remote: only the app can request token-only control over CORS", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const site = "https://tg.popi.tech";
    const origin = `Origin: ${site}\r\n`;
    const options = (path: string, from: string) => request(s.http,
      `OPTIONS /control/api/${path} HTTP/1.1\r\nHost: ${ADDRESS}\r\nOrigin: ${from}\r\nAccess-Control-Request-Method: POST\r\nAccess-Control-Request-Private-Network: true\r\n\r\n`);
    for (const path of ["login", "state", "action", "logout"]) {
      const pre = await options(path, site);
      assert.equal(statusOf(pre), 200);
      assert.equal(headerOf(pre, "Access-Control-Allow-Origin"), site);
      assert.equal(headerOf(pre, "Access-Control-Allow-Private-Network"), "true");
      assert.match(headerOf(pre, "Access-Control-Allow-Headers"), /X-Tinkerglass-Control-Token/i);
      assert.equal(headerOf(pre, "Access-Control-Allow-Credentials"), "");
    }
    for (const unapproved of ["http://tg.popi.tech", "https://tg.popi.tech.example", "null"])
      assert.equal(headerOf(await options("login", unapproved), "Access-Control-Allow-Origin"), "");
    assert.equal(headerOf(await options("config", site), "Access-Control-Allow-Origin"), "");
    const login = await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL + origin);
    assert.equal(headerOf(login, "Access-Control-Allow-Origin"), site);
    assert.equal(headerOf(login, "Set-Cookie"), "");
    const { token } = jsonOf(login);
    assert.ok(typeof token === "string" && token.length > 0);
    const auth = `${origin}${CTL}X-Tinkerglass-Control-Token: ${token}\r\n`;
    const state = await get(s.http, "/control/api/state", ADDRESS, auth);
    assert.equal(statusOf(state), 200);
    assert.equal(headerOf(state, "Access-Control-Allow-Origin"), site);
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, `${origin}Cookie: tgctl=${token}\r\n`)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=key&key=UP", ADDRESS, auth)), 200);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=reload", ADDRESS, auth)), 403);
    assert.equal(statusOf(await post(s.http, "/control/api/logout", "", ADDRESS, auth)), 200);
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, auth)), 401);
  } finally { await stopServer(s); }
});

test("control API: the token fallback returns a session token that works without cookies and is bound to the client", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL);
    assert.equal(statusOf(login), 200);
    assert.match(headerOf(login, "Set-Cookie"), /^tgctl=[0-9a-f]{32}; HttpOnly; SameSite=Strict; Path=\/control; Max-Age=3600$/);
    const { token } = jsonOf(login);
    assert.ok(typeof token === "string");
    assert.match(token, /^[0-9a-f]{32}$/);
    const withToken = (t: string, from?: string) => get(s.http, "/control/api/state", ADDRESS, `X-Tinkerglass-Control-Token: ${t}\r\n`, from);
    const state = await withToken(token);
    assert.equal(statusOf(state), 200);
    assert.equal(jsonOf(state).ok, true);
    assert.equal(headerOf(state, "Set-Cookie"), "");
    assert.equal(statusOf(await withToken("0".repeat(32))), 401, "another token is refused");
    assert.equal(statusOf(await withToken(token, "127.0.0.6")), 401, "a token from another client address is refused");
    assert.equal(statusOf(await post(s.http, "/control/api/logout", "", ADDRESS, `${CTL}X-Tinkerglass-Control-Token: ${token}\r\n`)), 200);
    assert.equal(statusOf(await withToken(token)), 401, "logout ends the token session");
  } finally { await stopServer(s); }
});

test("state: battery, network, Screen Cast status and launchable apps are reported without secrets", async () => {
  const s = await startServer({
    menu: MENU,
    systemLog: "I DUSS7F  : 1,10,real_soc:87,bat_on_charge:0,len:43\nI DUSS7F  : 1,10,real_soc:86,bat_on_charge:1,full_capacity:2,current:0,temperature:245,len:43\n",
  });
  try {
    mkdirSync(join(s.run, "network"), { recursive: true });
    writeFileSync(join(s.run, "network/network.state"),
      "state=up\nlink=wifi\nmode=join\npid=1\nstart=1\ninterface=wlan0\naddress=192.168.1.50\nssid=Lab\nband=both\ncountry=US\nportal=80\n");
    writeFileSync(join(s.dir, "screencast.conf"), "http_port=47899\n");
    mkdirSync(join(s.run, "screencast"), { recursive: true });
    writeFileSync(join(s.run, "screencast/status"),
      `pid=${process.pid}\nstart=${startTime(process.pid)}\nvalue=LAN\ndetail=Waiting for a PC\ntone=blue\n`);
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const auth = `${CTL}Cookie: ${cookieOf(login)}\r\n`;
    const readState = async () => jsonOf(await get(s.http, "/control/api/state", ADDRESS, auth)) as Record<string, unknown> & {
      network: Record<string, unknown>;
      screencast: Record<string, unknown>;
      apps: { id: string }[];
    };
    const state = await readState();
    assert.equal(state.ok, true);
    assert.equal(state.pin_digits, 4);
    assert.equal(typeof state.version, "string");
    assert.equal(state.hostname, "tinkerglass.local");
    assert.deepEqual(state.battery, { soc: 86, charging: true, temp_c10: 245 });
    assert.equal(state.network.up, true);
    assert.equal(state.network.mode, "join");
    assert.equal(state.network.address, "192.168.1.50");
    assert.equal(state.network.ssid, "Lab");
    assert.equal(state.screencast.running, true);
    assert.equal(state.screencast.network, true);
    assert.equal(state.screencast.value, "LAN");
    assert.equal(state.screencast.http_port, 47899);
    assert.deepEqual(state.apps.map((a) => a.id), ["core.settings.0", "demo.0", "action.0", "quoted.0", "foxhunt.0"]);
    const page = await get(s.http, "/gui");
    assert.match(headerOf(page, "Content-Security-Policy"), /frame-src http:\/\/127\.0\.0\.1:47899/);
    // a status file whose writer is gone reports Screen Cast off
    writeFileSync(join(s.run, "screencast/status"), "pid=999999\nstart=1\nvalue=LAN\ndetail=x\ntone=blue\n");
    const off = await readState();
    assert.equal(off.screencast.running, false);
    assert.equal(off.screencast.network, false);
    assert.equal(off.screencast.http_port, 47899);
  } finally { await stopServer(s); }
});

test("settings API: lists the schema without secrets, validates, saves atomically under the config lock, and only reloads for non-live fields", async () => {
  const s = await startServer({ menu: MENU });
  try {
    assert.equal(statusOf(await get(s.http, "/control/api/config")), 401, "settings need a session");
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const cookie = cookieOf(login);
    const auth = `${CTL}Cookie: ${cookie}\r\n`;
    assert.equal(statusOf(await get(s.http, "/control/api/config", ADDRESS, `Cookie: ${cookie}\r\n`)), 200, "GET needs the session without a CSRF header");
    const cfg = JSON.parse(bodyOf(await get(s.http, "/control/api/config", ADDRESS, `Cookie: ${cookie}\r\n`)));
    assert.equal(cfg.ok, true);
    assert.equal(cfg.pin_digits, 4);
    const demo = cfg.mods.find((m: { id: string }) => m.id === "demo");
    assert.ok(demo);
    const field = (key: string) => demo.fields.find((f: { key: string }) => f.key === key);
    assert.equal(field("enabled").value, "1");
    assert.equal(field("enabled").live, true);
    assert.equal(field("enabled").type, "bool");
    assert.deepEqual(field("mode").options, ["fast", "slow"]);
    assert.equal(field("level").max, 10);
    assert.equal(field("level").unit, "%");
    assert.deepEqual(field("level").when, { mode: ["slow"] });
    assert.equal(field("name").value, "hello");
    assert.equal(field("secret").value, undefined, "a secret value is never returned");
    assert.equal(field("secret").secret, true);
    assert.equal(field("secret").set, false);
    assert.equal(field("needle").live, false);
    const net = cfg.mods.find((m: { id: string }) => m.id === "network");
    assert.equal(net.fields.find((f: { key: string }) => f.key === "control_pin").value, undefined, "the PIN is never returned");
    assert.equal(net.fields.find((f: { key: string }) => f.key === "control_pin").digits, 4);
    // unknown fields, bad mods, invalid PINs and bad values are refused
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&nope=1", ADDRESS, auth)), 400);
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=missing&enabled=0", ADDRESS, auth)), 404);
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=network&control_pin=1234x", ADDRESS, auth)), 400);
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&mode=nope", ADDRESS, auth)), 400);
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&enabled=0", ADDRESS, `${CTL}Cookie: ${cookie}\r\nOrigin: https://evil.example\r\n`)), 403);
    // live fields apply without a reload flag, values are normalized and unknown lines stay
    writeFileSync(join(s.dir, "demo.conf"), "keep=me\n");
    const live = await post(s.http, "/control/api/config", "mod=demo&enabled=0&mode=slow&level=99&name=New+Name&apply=1", ADDRESS, auth);
    assert.equal(statusOf(live), 200);
    const liveBody = JSON.parse(bodyOf(live));
    assert.equal(liveBody.ok, true);
    assert.equal(liveBody.reload_needed, false);
    assert.equal(liveBody.reloading, false);
    assert.deepEqual(liveBody.changed, ["enabled", "mode", "level", "name"]);
    assert.equal(readFileSync(join(s.dir, "demo.conf"), "utf8"), "keep=me\nenabled=0\nmode=slow\nlevel=10\nname=New Name\n");
    assert.ok(!existsSync(join(s.run, "reload.req")), "no reload for live fields");
    // secrets are written but never read back; set reports their state
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&secret=s3cret", ADDRESS, auth)), 200);
    const afterSecret = JSON.parse(bodyOf(await get(s.http, "/control/api/config", ADDRESS, `Cookie: ${cookie}\r\n`)));
    const secField = afterSecret.mods.find((m: { id: string }) => m.id === "demo").fields.find((f: { key: string }) => f.key === "secret");
    assert.equal(secField.set, true);
    assert.equal(secField.value, undefined);
    assert.match(readFileSync(join(s.dir, "demo.conf"), "utf8"), /secret=s3cret\n/);
    // a non-live field marks reload_needed; apply=1 writes the reload request
    const slowSave = JSON.parse(bodyOf(await post(s.http, "/control/api/config", "mod=demo&needle=x&apply=0", ADDRESS, auth)));
    assert.equal(slowSave.reload_needed, true);
    assert.equal(slowSave.reloading, false);
    assert.ok(!existsSync(join(s.run, "reload.req")));
    const applied = JSON.parse(bodyOf(await post(s.http, "/control/api/config", "mod=demo&needle=y&apply=1", ADDRESS, auth)));
    assert.equal(applied.reload_needed, true);
    assert.equal(applied.reloading, true);
    assert.equal(readFileSync(join(s.run, "reload.req"), "utf8"), "gui\n");
    // changing the PIN applies to the next login and is never echoed
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=network&control_pin=0420", ADDRESS, auth)), 200);
    assert.match(readFileSync(s.config, "utf8"), /control_pin=0420\n/);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0420", ADDRESS, CTL)), 200);
    assert.doesNotMatch(s.err(), /0420|s3cret/);
  } finally { await stopServer(s); }
});

test("control actions: Screen Cast start/stop and power requests use the bounded request files", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const auth = `${CTL}Cookie: ${cookieOf(login)}\r\n`;
    const menuDir = join(s.run, "menu");
    const requests = () => readdirSync(menuDir).filter((f) => f.startsWith("launch-control-")).sort()
      .map((f) => readFileSync(join(menuDir, f), "utf8"));
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=on", ADDRESS, auth)), 200);
    assert.deepEqual(requests(), ["screencast --network\n"]);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=off", ADDRESS, auth)), 200);
    assert.deepEqual(requests(), ["screencast --network\n", "screencast --stop\n"]);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=bad", ADDRESS, auth)), 400);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=power&mode=off", ADDRESS, auth)), 200);
    assert.equal(readFileSync(join(s.run, "power.req"), "utf8"), "off\n");
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=power&mode=reboot", ADDRESS, auth)), 200);
    assert.equal(readFileSync(join(s.run, "power.req"), "utf8"), "reboot\n");
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=power&mode=sleep", ADDRESS, auth)), 400);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=power&mode=off", ADDRESS, `Cookie: ${cookieOf(login)}\r\n`)), 403);
    const plain = await startServer();
    try {
      const l2 = await post(plain.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
      const a2 = `${CTL}Cookie: ${cookieOf(l2)}\r\n`;
      assert.equal(statusOf(await post(plain.http, "/control/api/action", "action=screencast&state=on", ADDRESS, a2)), 404);
    } finally { await stopServer(plain); }
  } finally { await stopServer(s); }
});

test("Fox Hunt companion: state parsing, request token upkeep, saved calibrations and launch request", async () => {
  const s = await startServer({ menu: MENU });
  writeFileSync(join(s.dir, "foxhunt.conf"), "profile=2\nwidth=20\nfreq_mhz=5806\n");
  writeFileSync(join(s.data, "foxhunt/cal-2.txt"), calText(true));
  writeFileSync(join(s.data, "foxhunt/cal-1.txt"), calText(false));
  const app = fakeFox(s, {
    screen: "cal", title: "Learn antennas",
    fields: { state: "Learning antennas", cal: "Turning", cal_mode: "Full", cal_progress: "60", cal_hint: "Too fast: slow down", cal_why: "none", cal_kept: "1", level_db: "-61" },
    rows: [
      { kind: "choice", label: "Mode", value: "Full", options: ["Quick", "Full"] },
      { kind: "row", flags: "", label: "Now", value: "Too fast · slow down" },
      { kind: "row", flags: "", label: "Progress", value: "60%" },
      { kind: "row", flags: "", label: "Verdict", value: "Turning" },
    ],
    sel: 0, note: "Turn slowly · keep", note_failed: 0,
  });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const auth = `${CTL}Cookie: ${cookieOf(login)}\r\n`;
    assert.equal(statusOf(await get(s.http, "/control/api/fox")), 401, "fox state needs a session");
    const r = await get(s.http, "/control/api/fox", ADDRESS, `Cookie: ${cookieOf(login)}\r\n`);
    assert.equal(statusOf(r), 200);
    const reqToken = readFileSync(join(s.run, "ui.state.req"), "utf8").trim();
    assert.match(reqToken, /^web-[0-9a-f]{16}$/);
    const fox = JSON.parse(bodyOf(r));
    assert.equal(fox.ok, true);
    assert.equal(fox.installed, true);
    assert.equal(fox.fox.valid, true);
    assert.equal(fox.fox.req_match, true);
    assert.equal(fox.fox.active, true);
    assert.equal(fox.fox.screen, "cal");
    assert.equal(fox.fox.title, "Learn antennas");
    assert.equal(fox.fox.note, "Turn slowly · keep");
    assert.equal(fox.fox.rows.find((x: { label: string }) => x.label === "Now").value, "Too fast · slow down");
    assert.match(bodyOf(r), /Turn slowly · keep/, "UTF-8 text is passed through, not double-encoded");
    assert.equal(fox.fox.fields.state, "Learning antennas");
    assert.equal(fox.fox.fields.cal_progress, "60");
    assert.equal(fox.fox.fields.ant, undefined);
    assert.equal(fox.fox.rows.find((x: { label: string }) => x.label === "Mode").selected, true);
    assert.deepEqual(fox.fox.rows.find((x: { label: string }) => x.label === "Mode").options, ["Quick", "Full"]);
    assert.equal(fox.fox.rows.find((x: { label: string }) => x.label === "Progress").value, "60%");
    assert.equal(fox.fox.cal_files.length, 3);
    const c1 = fox.fox.cal_files[0], c2 = fox.fox.cal_files[1], c3 = fox.fox.cal_files[2];
    assert.equal(c1.exists, true);
    assert.equal(c1.ok, false);
    assert.match(c1.error, /checksum/);
    assert.equal(c2.exists, true);
    assert.equal(c2.ok, true);
    assert.equal(c2.mode_label, "Full");
    assert.equal(c2.grade_label, "Usable");
    assert.equal(c2.freq_mhz, 5806);
    assert.equal(c2.xerr, 8.5);
    assert.equal(c3.exists, false);
    assert.equal(c3.ok, false);
    assert.deepEqual(fox.fox.setup, { profile: "2", width: 20, freq_mhz: 5806 });
    // the token stays the same and the request file's mtime is refreshed on every call
    const st0 = statSync(join(s.run, "ui.state.req"));
    await sleep(20);
    await get(s.http, "/control/api/fox", ADDRESS, `Cookie: ${cookieOf(login)}\r\n`);
    assert.equal(readFileSync(join(s.run, "ui.state.req"), "utf8").trim(), reqToken);
    assert.ok(statSync(join(s.run, "ui.state.req")).mtimeMs >= st0.mtimeMs);
    // launch: when the app is already open with the screen, no request is written
    const l1 = await post(s.http, "/control/api/fox", "op=launch", ADDRESS, auth);
    assert.equal(statusOf(l1), 200);
    assert.equal(JSON.parse(bodyOf(l1)).already, true);
    assert.equal(JSON.parse(bodyOf(l1)).launched, false);
    assert.ok(!existsSync(join(s.run, "menu")) || readdirSync(join(s.run, "menu")).filter((f) => f.startsWith("launch-control-")).length === 0);
    // close the app state and launch it: a core.menu request for foxhunt is written
    app.stop();
    writeFileSync(join(s.run, "ui.state"), "tgui\t1\nreq\told\npid\t1\napp\tfoxhunt\nopen\t0\nkeys\t0\ndropped\t0\n");
    const l2 = await post(s.http, "/control/api/fox", "op=launch", ADDRESS, auth);
    assert.equal(statusOf(l2), 200);
    const launched = JSON.parse(bodyOf(l2));
    assert.equal(launched.launched, true);
    assert.equal(launched.already, false);
    const reqs = readdirSync(join(s.run, "menu")).filter((f) => f.startsWith("launch-control-"));
    assert.equal(reqs.length, 1);
    assert.equal(readFileSync(join(s.run, "menu", reqs[0]), "utf8"), "foxhunt\n");
  } finally { app.stop(); await stopServer(s); }
});

test("Fox Hunt companion: key sequences wait for each key count, guard stale state, retry a dropped key and never double-send", async () => {
  const s = await startServer({ menu: MENU });
  const app = fakeFox(s, {
    onKey(key, st) {
      if (st.screen === "hunt" && key === "OK") {
        st.screen = "panel"; st.sel = 0;
        st.rows = ["Channel", "Width", "Learn antennas", "Phase log", "Lag check", "Arrow", "Minimap", "Target", "Logging", "Close"].map((label) => ({ label, value: "" }));
      } else if (st.screen === "panel") {
        if (key === "DOWN") st.sel = (st.sel + 1) % st.rows.length;
        else if (key === "UP") st.sel = (st.sel + st.rows.length - 1) % st.rows.length;
        else if (key === "OK") {
          const label = st.rows[st.sel]?.label;
          if (label === "Learn antennas") {
            st.screen = "cal"; st.title = "Learn antennas"; st.sel = 0;
            st.fields = { state: "Learning antennas", cal: "Ready", cal_mode: "Quick", cal_progress: "0", cal_hint: "none", cal_why: "none", cal_kept: "0", level_db: "-55" };
            st.rows = [{ kind: "choice", label: "Mode", value: "Quick", options: ["Quick", "Full"] }, { kind: "row", flags: "", label: "Now", value: "Face the drone, press OK" }, { kind: "row", flags: "", label: "Verdict", value: "Ready" }];
          }
        }
      } else if (st.screen === "cal") {
        if (key === "RIGHT") { st.fields.cal_mode = "Full"; st.rows[0].value = "Full"; }
        else if (key === "OK" && st.fields.cal === "Ready") { st.fields.cal = "Turning"; st.rows[2].value = "Turning"; }
      }
    },
  });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const cookie = cookieOf(login);
    const auth = `${CTL}Cookie: ${cookie}\r\n`;
    const getFox = async () => JSON.parse(bodyOf(await get(s.http, "/control/api/fox", ADDRESS, `Cookie: ${cookie}\r\n`))).fox;
    const act = async (body: string) => post(s.http, "/control/api/fox", body, ADDRESS, auth);
    const f0 = await getFox();
    assert.equal(f0.screen, "hunt");
    // guard: wrong key count is refused and nothing is sent
    const stale = await act(`op=key&key=OK&pid=${f0.pid}&keycount=${f0.keys + 1}&dropped=${f0.dropped}`);
    assert.equal(statusOf(stale), 409);
    assert.equal(JSON.parse(bodyOf(stale)).stop, "moved");
    assert.equal(app.taps.length, 0);
    // missing expected state is refused
    assert.equal(statusOf(await act("op=key&key=OK")), 400);
    // sequence with a delayed acknowledgement: OK opens the panel, DOWN moves to Width, then cal flow
    app.setDelay(40);
    const seq = await act(`op=seq&keys=OK,DOWN,DOWN,OK&pid=${f0.pid}&keycount=${f0.keys}&dropped=${f0.dropped}`);
    assert.equal(statusOf(seq), 200, bodyOf(seq));
    assert.deepEqual(app.taps, ["OK", "DOWN", "DOWN", "OK"]);
    const f1 = JSON.parse(bodyOf(seq)).fox;
    assert.equal(f1.screen, "cal");
    assert.equal(f1.fields.cal, "Ready");
    assert.equal(f1.keys, f0.keys + 4);
    // guard against CSRF header and invalid keys
    assert.equal(statusOf(await post(s.http, "/control/api/fox", `op=seq&keys=BACK&pid=${f1.pid}&keycount=${f1.keys}&dropped=${f1.dropped}`, ADDRESS, `Cookie: ${cookie}\r\n`)), 403);
    for (const bad of ["HOME", "", "UP,,OK", "UP,HOME"]) {
      const r = await act(`op=seq&keys=${encodeURIComponent(bad)}&pid=${f1.pid}&keycount=${f1.keys}&dropped=${f1.dropped}`);
      assert.equal(statusOf(r), 400, bad);
    }
    assert.equal(statusOf(await act(`op=seq&keys=${Array(13).fill("UP").join(",")}&pid=${f1.pid}&keycount=${f1.keys}&dropped=${f1.dropped}`)), 400, "more than 12 keys is refused");
    // calibration: Full, then OK starts turning
    app.setDelay(0);
    const full = await act(`op=seq&keys=RIGHT,OK&pid=${f1.pid}&keycount=${f1.keys}&dropped=${f1.dropped}`);
    assert.equal(statusOf(full), 200, bodyOf(full));
    const f2 = JSON.parse(bodyOf(full)).fox;
    assert.equal(f2.fields.cal_mode, "Full");
    assert.equal(f2.fields.cal, "Turning");
    // a dropped key is retried once and acknowledged
    app.dropNext(1);
    app.resetTaps();
    const retry = await act(`op=key&key=OK&pid=${f2.pid}&keycount=${f2.keys}&dropped=${f2.dropped}`);
    assert.equal(statusOf(retry), 200, bodyOf(retry));
    assert.deepEqual(app.taps, ["OK", "OK"], "one retry after dropped");
    const f3 = JSON.parse(bodyOf(retry)).fox;
    assert.equal(f3.keys, f2.keys + 1);
    assert.equal(f3.dropped, f2.dropped + 1);
    // a key the app never acknowledges times out and is sent exactly once (no duplicate)
    app.setAck(false);
    app.resetTaps();
    const lost = await act(`op=key&key=OK&pid=${f3.pid}&keycount=${f3.keys}&dropped=${f3.dropped}`);
    assert.equal(statusOf(lost), 409);
    assert.equal(JSON.parse(bodyOf(lost)).stop, "timeout");
    assert.deepEqual(app.taps, ["OK"], "no duplicate press on timeout");
    // cancellation is Back while turning; an app that closed makes the next press fail without input
    app.setAck(true);
    app.state.open = 0; app.render();
    const closed = await act(`op=key&key=BACK&pid=${f3.pid}&keycount=${f3.keys}&dropped=${f3.dropped}`);
    assert.equal(statusOf(closed), 409);
    assert.equal(JSON.parse(bodyOf(closed)).stop, "closed");
    assert.deepEqual(app.taps, ["OK"]);
  } finally { app.stop(); await stopServer(s); }
});

test("Fox Hunt companion: an app other than Fox Hunt is never sent keys, and logout releases the UI state request", async () => {
  const s = await startServer({ menu: MENU });
  const app = fakeFox(s, { app: "other" });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const cookie = cookieOf(login);
    const auth = `${CTL}Cookie: ${cookie}\r\n`;
    const fox = JSON.parse(bodyOf(await get(s.http, "/control/api/fox", ADDRESS, `Cookie: ${cookie}\r\n`))).fox;
    assert.equal(fox.active, false);
    const r = await post(s.http, "/control/api/fox", `op=key&key=OK&pid=${fox.pid}&keycount=${fox.keys}&dropped=${fox.dropped}`, ADDRESS, auth);
    assert.equal(statusOf(r), 409);
    assert.equal(JSON.parse(bodyOf(r)).stop, "closed");
    assert.deepEqual(app.taps, []);
    assert.ok(existsSync(join(s.run, "ui.state.req")));
    assert.equal(statusOf(await post(s.http, "/control/api/logout", "", ADDRESS, auth)), 200);
    assert.ok(!existsSync(join(s.run, "ui.state.req")), "logout removes our request");
    assert.ok(!existsSync(join(s.run, "ui.state")), "logout removes the state written for us");
  } finally { app.stop(); await stopServer(s); }
});

test("the portal writes no file for ordinary requests: the run root is the same after a session of every kind of request", async () => {
  const s = await startServer();
  try {
    register(s.run, "screencast", "Screen Cast", 47802, "/");
    const snapshot = () => {
      const out: string[] = [];
      const walk = (d: string) => { for (const n of readdirSync(d).sort()) { const p = join(d, n); const st = statSync(p); out.push(`${p} ${st.size} ${st.mtimeMs} ${st.ino}`); if (st.isDirectory()) walk(p); } };
      walk(s.run);
      return out.join("\n");
    };
    const before = snapshot();
    const tmpBefore = readdirSync(TMP).sort().join(",");
    for (const p of ["/", "/api/services", "/release", "/nope", "/control"]) await get(s.http, p);
    await get(s.http, "/control/api/state");
    await request(s.http, `POST /control/api/login HTTP/1.1\r\nHost: ${ADDRESS}\r\nContent-Length: 8\r\nX-Tinkerglass-Control: 1\r\nConnection: close\r\n\r\npin=9999`);
    await get(s.http, "/", "evil.example");
    await request(s.http, "POST / HTTP/1.1\r\nHost: x\r\n\r\n");
    await dns(s.dns, query("captive.apple.com", 1));
    assert.equal(snapshot(), before);
    assert.equal(readdirSync(TMP).sort().join(","), tmpBefore, "nothing created beside it either");
  } finally { await stopServer(s); }
  // and by reading: the portal core opens nothing for writing, removes nothing, signals nothing, and nothing
  // runs a program; only control.c has the bounded launch/reload request files and input writes
  const toText = (fs: string[]) => fs.map((f) => readFileSync(f, "utf8")).join("\n");
  const core = toText(SOURCES.filter((f) => !f.endsWith("control.c") && !f.endsWith("gui.c") && !f.endsWith("fox.c")));
  assert.doesNotMatch(core, /O_WRONLY|O_RDWR|O_CREAT|O_TRUNC|O_APPEND|\bfopen\b|\bcreat\s*\(|\bunlink|\brename\s*\(|\bmkdir|\btruncate|\bchmod|\bchown|\bsyslog|\bsystem\s*\(|\bexec[lv]|\bpopen|\bkill\s*\(|\bkillpg|\bsetuid|\bsetgid/);
  const all = toText(SOURCES);
  assert.doesNotMatch(all, /\bsyslog|\bsystem\s*\(|\bexec[lv]|\bpopen|\bkill\s*\(|\bkillpg|\bsetuid|\bsetgid/);
});

test("it binds the link's address only: another loopback address is refused on TCP and silent on UDP, and 0.0.0.0 is no address", async () => {
  await new Promise<void>((ok, bad) => {
    const c = connect({ port: srv.http, host: "127.0.0.2" });
    c.on("connect", () => { c.destroy(); bad(new Error("connected to 127.0.0.2: the listener is on every address")); });
    c.on("error", (e: NodeJS.ErrnoException) => { try { assert.equal(e.code, "ECONNREFUSED"); ok(); } catch (x) { bad(x); } });
  });
  const udp = createSocket("udp4");
  let heard = false;
  udp.on("message", () => (heard = true));
  await new Promise<void>((ok) => udp.bind(0, "127.0.0.2", () => ok()));
  udp.send(query("captive.apple.com", 1), srv.dns, "127.0.0.2");
  await sleep(300);
  udp.close();
  assert.equal(heard, false);
  assert.ok(await dns(srv.dns, query("captive.apple.com", 1)), "the link's own address answers");
  for (const address of ["0.0.0.0", "", "not-an-address", "::1", "192.168.4.1/24"]) {
    const r = spawnSync(BIN, ["serve", address, String(await freePort("tcp")), "0", mkdtempSync(join(TMP, "run-")), "/", "0"], { encoding: "utf8", timeout: 5000 });
    assert.equal(r.status, 1, `${JSON.stringify(address)}: ${r.stderr}`);
    assert.match(r.stderr, /not a usable IPv4 address/);
  }
});

// ---- the real program: its config, detaching, failed binds ------------------------------------

function pidsOf(conf: string): number[] {
  return readdirSync("/proc").filter((n) => /^\d+$/.test(n) && Number(n) !== process.pid).filter((n) => {
    try { return readFileSync(`/proc/${n}/cmdline`, "utf8").split("\0").includes(conf); } catch { return false; }
  }).map(Number);
}

async function launch(lines: string[]) {
  const dir = mkdtempSync(join(TMP, "real-"));
  const conf = join(dir, "network_portal.conf");
  writeFileSync(conf, [...lines, "mdns=0"].join("\n") + "\n");
  const t0 = Date.now();
  // 'exit', not 'close': the daemon keeps the launcher's stderr open, as it does under the network program's runner
  const child = spawn(REAL, [conf], { stdio: ["ignore", "ignore", "pipe"] });
  let stderr = "";
  child.stderr!.on("data", (d) => (stderr += d));
  const stuck = setTimeout(() => child.kill("SIGKILL"), 6000);
  const status = await new Promise<number | null>((ok) => child.once("exit", (code) => ok(code)));
  clearTimeout(stuck);
  await sleep(30);
  const r = { status, stderr };
  return { r, ms: Date.now() - t0, conf, dir, pids: () => pidsOf(conf) };
}

async function reap(pids: number[]) {
  for (const pid of pids) { try { process.kill(pid, "SIGTERM"); } catch { /* gone */ } }
  for (let i = 0; i < 100 && pids.some((p) => { try { process.kill(p, 0); return true; } catch { return false; } }); i++) await sleep(50);
}

test("the program: reads its config, detaches once it is bound (the starter's runner waits for its exit), serves, stops on SIGTERM", async () => {
  const http = await freePort("tcp"), udp = await freePort("udp");
  const run = mkdtempSync(join(TMP, "run-"));
  const l = await launch(["address=127.0.0.1", "mode=ap", `port=${http}`, `dns=${udp}`, `run=${run}`]);
  try {
    assert.equal(l.r.status, 0, l.r.stderr);
    assert.ok(l.ms < 3000, `the launcher returned after ${l.ms} ms`);
    assert.match(l.r.stderr, /portal: ready on 127\.0\.0\.1/);
    const pids = l.pids();
    assert.equal(pids.length, 1, "one daemon carries the config path on its command line (what the network program records)");
    const r = await get(http, "/");
    assert.equal(statusOf(r), 302);
    assert.equal(headerOf(r, "Location"), `http://127.0.0.1/gui`);
    const d = await dns(udp, query("connectivitycheck.gstatic.com", 1));
    assert.ok(d && d.readUInt16BE(6) === 1);
    process.kill(pids[0], "SIGTERM");
    for (let i = 0; i < 100 && l.pids().length; i++) await sleep(50);
    assert.deepEqual(l.pids(), [], "SIGTERM ends it");
    assert.equal(await request(http, "GET / HTTP/1.1\r\nHost: x\r\n\r\n").catch(() => "refused"), "refused");
  } finally { await reap(l.pids()); }
});

test("the program: join mode has no DNS part, whatever dns= says", async () => {
  const http = await freePort("tcp"), udp = await freePort("udp");
  const run = mkdtempSync(join(TMP, "run-"));
  const l = await launch(["address=127.0.0.1", "mode=join", `port=${http}`, `dns=${udp}`, `run=${run}`]);
  try {
    assert.equal(l.r.status, 0, l.r.stderr);
    assert.equal(statusOf(await get(http, "/")), 302);
    assert.equal(await dns(udp, query("captive.apple.com", 1)), null, "no answer on the DNS port");
    const probe = createSocket("udp4");
    await new Promise<void>((ok, bad) => { probe.once("error", bad); probe.bind(udp, ADDRESS, () => { probe.close(); ok(); }); });
  } finally { await reap(l.pids()); }
});

test("the program: a bind that fails is exit 1 at once with the reason, nothing is left bound, and the starter is never kept waiting", async () => {
  const taken = createServer();
  await new Promise<void>((ok) => taken.listen(0, ADDRESS, () => ok()));
  const http = (taken.address() as { port: number }).port;
  const udpTaken = createSocket("udp4");
  await new Promise<void>((ok) => udpTaken.bind(0, ADDRESS, () => ok()));
  const udp = udpTaken.address().port;
  const run = mkdtempSync(join(TMP, "run-"));
  try {
    const tcpFail = await launch(["address=127.0.0.1", "mode=join", `port=${http}`, "dns=0", `run=${run}`]);
    assert.equal(tcpFail.r.status, 1);
    assert.match(tcpFail.r.stderr, /cannot bind TCP \d+ on 127\.0\.0\.1: Address already in use/);
    assert.ok(tcpFail.ms < 3000);
    assert.deepEqual(tcpFail.pids(), []);

    const free = await freePort("tcp");
    const udpFail = await launch(["address=127.0.0.1", "mode=ap", `port=${free}`, `dns=${udp}`, `run=${run}`]);
    assert.equal(udpFail.r.status, 1, "a missing DNS side fails the portal: the lease must not name a DNS server that is not there");
    assert.match(udpFail.r.stderr, /cannot bind UDP \d+ on 127\.0\.0\.1/);
    assert.deepEqual(udpFail.pids(), []);
    await new Promise<void>((ok, bad) => { const s = createServer(); s.once("error", bad); s.listen(free, ADDRESS, () => s.close(() => ok())); });

    const bad = await launch(["address=0.0.0.0", "mode=join", `port=${free}`, "dns=0", `run=${run}`]);
    assert.equal(bad.r.status, 1);
    const none = spawnSync(REAL, [join(TMP, "does-not-exist")], { encoding: "utf8" });
    assert.equal(none.status, 1);
    assert.equal(spawnSync(REAL, [], { encoding: "utf8" }).status, 2);
  } finally {
    taken.close();
    udpTaken.close();
  }
});
