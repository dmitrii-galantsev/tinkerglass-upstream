// The captive portal (mods/network/portal): the policy table, DNS on loopback, HTTP answers, the
// registration reader and /release. Built for the host with -DTG_PORTAL_HOST_TEST.
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync, type ChildProcess } from "node:child_process";
import { createHash } from "node:crypto";
import { createServer, connect } from "node:net";
import { createSocket } from "node:dgram";
import { chmodSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, renameSync, rmSync, statSync, symlinkSync, writeFileSync } from "node:fs";
import { setTimeout as sleep } from "node:timers/promises";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";
import contract from "../contract.json" with { type: "json" };
import networkMod from "../mod.json" with { type: "json" };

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
const SOURCES = ["policy.c", "dns.c", "mdns.c", "portal.c", "control.c", "gui.c", "devices.c", "sha256.c"].map((f) => join(MOD, "portal", f));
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

/** The Network mod's settings lines, derived from its manifest as the build's settings file does. */
function networkSettings(): string[] {
  const id = networkMod.id;
  const lines = [`mod\t${id}\t${networkMod.name}`];
  for (const [key, f] of Object.entries(networkMod.config)) {
    if (f.type === "bool") lines.push(`bool\t${id}\t${key}\t${f.default ? "1" : "0"}\t${f.label}`);
    else if (f.type === "enum") lines.push(`enum\t${id}\t${key}\t${f.default}\t${f.label}\t${f.options.join("|")}`);
    else if (f.type === "int") lines.push(`int\t${id}\t${key}\t${f.default}\t${f.label}\t${f.min ?? 0}|${f.max ?? 100}|${f.step ?? 1}|${f.unit ?? ""}`);
    else lines.push(`${f.type}\t${id}\t${key}\t${f.default}\t${f.label}`);
    if (f.live) lines.push(`live\t${id}\t${key}`);
    if (f.secret) lines.push(`secret\t${id}\t${key}`);
  }
  return lines;
}

const DEFAULT_SETTINGS = [
  "tinkerglass-settings\t1",
  ...networkSettings(),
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

interface ServerOpts { id?: string; pin?: string; menu?: string; input?: boolean; settings?: string; systemLog?: string; again?: Server; env?: Record<string, string> }

/** again: a portal started anew on the files of an earlier one (a restart: its RAM is gone, its folders are not) */
async function startServer(opts: ServerOpts = {}): Promise<Server> {
  const dir = opts.again ? opts.again.dir : mkdtempSync(join(TMP, "srv-"));
  const run = join(dir, "run");
  mkdirSync(join(run, "menu"), { recursive: true });
  const config = join(dir, "network.conf");
  if (!opts.again || opts.pin) writeFileSync(config, `mode=hotspot\ncontrol_pin=${opts.pin ?? "0000"}\n`);
  const data = join(dir, "data");
  mkdirSync(data, { recursive: true });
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
  const http = await freePort("tcp");
  const dnsPort = await freePort("udp");
  const child = spawn(BIN, ["serve", ADDRESS, String(http), String(dnsPort), run, "/", "1", config, menu, input, settings, systemLog, gui, data],
    { env: { ...process.env, ...(opts.id ? { TG_PORTAL_ID: opts.id } : {}), ...opts.env }, stdio: ["ignore", "ignore", "pipe"] });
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
      assert.match(headerOf(r, "Content-Security-Policy"), /img-src 'self';/, `${path}: the page's own icon, no other image source`);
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

test("control API: state reports the running platform version from its index, unknown when unreadable", async () => {
  const dir = mkdtempSync(join(TMP, "index-"));
  const index = join(dir, "index");
  const cases: [string | null, string][] = [
    ["tinkerglass-index 1\nversion 0.5.0-dev-feedf00d\nid 0123abcd\nsdk 1.5.0\n", "0.5.0-dev-feedf00d"],
    [null, "unknown"],
    ["tinkerglass-index 2\nversion 9.9.9\n", "unknown"],
    ["tinkerglass-index 1\nversion bad\"quote\n", "unknown"],
  ];
  for (const [text, want] of cases) {
    if (text === null) rmSync(index, { force: true }); else writeFileSync(index, text);
    const s = await startServer({ env: { TG_PORTAL_INDEX: index } });
    try {
      const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
      const state = JSON.parse(bodyOf(await get(s.http, "/control/api/state", ADDRESS, `Cookie: ${cookieOf(login)}\r\n`)));
      assert.equal(state.version, want, text ?? "no index");
    } finally { await stopServer(s); }
  }
  rmSync(dir, { recursive: true, force: true });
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
    assert.deepEqual(JSON.parse(bodyOf(login)), { ok: true, remembered: false, days: 0 });
    const setCookie = headerOf(login, "Set-Cookie");
    assert.match(setCookie, /^tgctl=[0-9a-f]{32}; HttpOnly; SameSite=Strict; Path=\/$/);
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
    ], "hidden and toggle entries are left out");
    assert.doesNotMatch(bodyOf(state), /0000/);
    // a cookie is bound to the client address that logged in
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, `Cookie: ${cookie}\r\n`, "127.0.0.2")), 401);
    // logout clears the cookie and forgets the token
    const logout = await post(s.http, "/control/api/logout", "", ADDRESS, `${CTL}Cookie: ${cookie}\r\n`);
    assert.equal(statusOf(logout), 200);
    assert.match(headerOf(logout, "Set-Cookie"), /^tgctl=; HttpOnly; SameSite=Strict; Path=\/; Max-Age=0$/);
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
    for (const path of ["login", "state", "action", "logout", "config"]) {
      const pre = await options(path, site);
      assert.equal(statusOf(pre), 200, path);
      assert.equal(headerOf(pre, "Access-Control-Allow-Origin"), site, path);
      assert.equal(headerOf(pre, "Access-Control-Allow-Private-Network"), "true", path);
      assert.match(headerOf(pre, "Access-Control-Allow-Headers"), /X-Tinkerglass-Control-Token/i, path);
      assert.equal(headerOf(pre, "Access-Control-Allow-Credentials"), "", path);
    }
    for (const unapproved of ["http://tg.popi.tech", "https://tg.popi.tech.example", "https://evil.example", "null"])
      for (const path of ["login", "config"]) {
        const pre = await options(path, unapproved);
        assert.equal(statusOf(pre), 403, `${path} from ${unapproved}`);
        assert.equal(headerOf(pre, "Access-Control-Allow-Origin"), "", `${path} from ${unapproved}`);
      }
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

test("hosted config and Screen Cast actions stay bounded: token, origin, secrets and Network settings refused", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const site = "https://tg.popi.tech";
    const origin = `Origin: ${site}\r\n`;
    const auth = `${origin}${CTL}`;
    // no session token: refused before any work
    assert.equal(statusOf(await get(s.http, "/control/api/config", ADDRESS, origin)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&name=Hi", ADDRESS, auth)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=on", ADDRESS, auth)), 401);
    // other origins keep no hosted exception
    for (const bad of ["http://tg.popi.tech", "https://tg.popi.tech.example", "https://evil.example", "null"]) {
      const reply = await post(s.http, "/control/api/config", "mod=demo&name=Hi", ADDRESS, `${CTL}Origin: ${bad}\r\n`);
      assert.equal(statusOf(reply), 403, bad);
      assert.equal(headerOf(reply, "Access-Control-Allow-Origin"), "", bad);
    }
    const login = await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL + origin);
    const { token } = jsonOf(login);
    assert.ok(typeof token === "string" && token.length > 0);
    const tokenAuth = `${origin}${CTL}X-Tinkerglass-Control-Token: ${token}\r\n`;
    // hosted config GET: secrets redacted, CORS echoed
    const cfgReply = await get(s.http, "/control/api/config", ADDRESS, tokenAuth);
    assert.equal(statusOf(cfgReply), 200);
    assert.equal(headerOf(cfgReply, "Access-Control-Allow-Origin"), site);
    const cfg = jsonOf(cfgReply);
    const demo = (cfg.mods as { id: string; fields: Record<string, unknown>[] }[]).find((m) => m.id === "demo")!;
    const secret = demo.fields.find((f) => f.key === "secret")!;
    assert.equal(secret.value, undefined);
    assert.equal(secret.secret, true);
    assert.equal(secret.set, false);
    assert.equal((cfg.mods as { id: string }[]).some((m) => m.id === networkMod.id), false,
      "hosted config omits Network and all of its values");
    assert.doesNotMatch(bodyOf(cfgReply), /"ap_psk"|"ssid"|"control_pin"/);
    // non-secret demo settings save; malformed writes rejected
    const saved = await post(s.http, "/control/api/config", "mod=demo&name=Hosted+Name&apply=0", ADDRESS, tokenAuth);
    assert.equal(statusOf(saved), 200);
    assert.equal(headerOf(saved, "Access-Control-Allow-Origin"), site);
    assert.equal(jsonOf(saved).ok, true);
    assert.match(readFileSync(join(s.dir, "demo.conf"), "utf8"), /name=Hosted Name\n/);
    for (const bad of [
      "mod=demo&nope=1", "mod=demo&mode=nope", "mod=demo&level=x",
      "mod=demo&enabled=maybe", "mod=..&name=x",
    ]) assert.equal(statusOf(await post(s.http, "/control/api/config", bad, ADDRESS, tokenAuth)), 400, bad);
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=missing&name=x", ADDRESS, tokenAuth)), 404);
    // every secret value and PIN is refused for the hosted origin
    const before = readFileSync(join(s.dir, "demo.conf"), "utf8");
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&secret=leak", ADDRESS, tokenAuth)), 403);
    assert.equal(readFileSync(join(s.dir, "demo.conf"), "utf8"), before);
    // all Network settings stay with the goggles, including the PIN, credentials and portal/radio choices
    const netBefore = readFileSync(s.config, "utf8");
    for (const key of Object.keys(networkMod.config)) {
      const reply = await post(s.http, "/control/api/config", `mod=${networkMod.id}&${key}=changed`, ADDRESS, tokenAuth);
      assert.equal(statusOf(reply), 403, key);
      assert.equal(jsonOf(reply).ok, false, key);
    }
    assert.equal(readFileSync(s.config, "utf8"), netBefore);
    assert.equal(readFileSync(join(s.dir, "demo.conf"), "utf8"), before);
    // hosted actions: keys, launches and Screen Cast only; reload and power stay forbidden
    const menuDir = join(s.run, "menu");
    const requests = () => readdirSync(menuDir).filter((f) => f.startsWith("launch-control-")).sort()
      .map((f) => readFileSync(join(menuDir, f), "utf8"));
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=on", ADDRESS, tokenAuth)), 200);
    assert.deepEqual(requests(), ["screencast --network\n"]);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=off", ADDRESS, tokenAuth)), 200);
    assert.deepEqual(requests(), ["screencast --network\n", "screencast --stop\n"]);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=bad", ADDRESS, tokenAuth)), 400);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast", ADDRESS, tokenAuth)), 400);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=reload", ADDRESS, tokenAuth)), 403);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=power&mode=off", ADDRESS, tokenAuth)), 403);
    assert.ok(!existsSync(join(s.run, "power.req")));
    assert.ok(!existsSync(join(s.run, "reload.req")));
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=on", ADDRESS, `${CTL}Origin: https://evil.example\r\n`)), 403);
  } finally { await stopServer(s); }
});

test("hosted config omits Network but local reads stay unchanged, honors the default PIN and cannot reload", async () => {
  const s = await startServer({ menu: MENU });
  try {
    writeFileSync(s.config, "mode=join\nssid=Example\npsk=join-secret\ncontrol_pin=0000\n");
    const site = "https://tg.popi.tech";
    const origin = `Origin: ${site}\r\n`;
    const login = await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL + origin);
    const { token } = jsonOf(login);
    const tokenAuth = `${origin}${CTL}X-Tinkerglass-Control-Token: ${token}\r\n`;
    const cfgReply = await get(s.http, "/control/api/config", ADDRESS, tokenAuth);
    assert.equal(statusOf(cfgReply), 200);
    const cfg = jsonOf(cfgReply);
    for (const mod of cfg.mods as { id: string; fields: Record<string, unknown>[] }[])
      for (const field of mod.fields)
        if (field.secret || field.type === "pin") assert.equal(field.value, undefined, `${mod.id}.${field.key}`);
    assert.equal((cfg.mods as { id: string }[]).some((m) => m.id === networkMod.id), false);
    assert.doesNotMatch(bodyOf(cfgReply), /"ap_psk"|"ssid"|"control_pin"|join-secret|Example/);
    const localLogin = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const localReply = await get(s.http, "/control/api/config", ADDRESS, `Cookie: ${cookieOf(localLogin)}\r\n`);
    assert.equal(statusOf(localReply), 200);
    assert.equal(headerOf(localReply, "Access-Control-Allow-Origin"), "");
    const localCfg = jsonOf(localReply);
    const localNetwork = (localCfg.mods as { id: string; fields: Record<string, unknown>[] }[]).find((m) => m.id === networkMod.id)!;
    assert.equal(localNetwork.fields.find((f) => f.key === "ap_psk")?.value, "tinkerglass");
    assert.equal(localNetwork.fields.find((f) => f.key === "ssid")?.value, "Example");
    const localPsk = localNetwork.fields.find((f) => f.key === "psk")!;
    assert.equal(localPsk.secret, true);
    assert.equal(localPsk.set, true);
    assert.equal(localPsk.value, undefined);
    assert.equal(localNetwork.fields.find((f) => f.key === "control_pin")?.value, undefined);
    assert.equal(statusOf(await get(s.http, "/control/api/config", ADDRESS, `${origin}Cookie: tgctl=${token}\r\n`)), 401,
      "a hosted cookie is not a session");
    const tokenOnly = `${origin}X-Tinkerglass-Control-Token: ${token}\r\n`;
    assert.equal(statusOf(await get(s.http, "/control/api/config", ADDRESS, tokenOnly)), 200,
      "a read needs the token but not the CSRF header");
    writeFileSync(join(s.dir, "demo.conf"), "name=Before\n");
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&name=Changed", ADDRESS, tokenOnly)), 403,
      "a valid token does not replace the CSRF header");
    assert.equal(readFileSync(join(s.dir, "demo.conf"), "utf8"), "name=Before\n");
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=screencast&state=on", ADDRESS, tokenOnly)), 403);
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&name=Changed", ADDRESS,
      `${CTL}Origin: https://evil.example\r\nX-Tinkerglass-Control-Token: ${token}\r\n`)), 403,
      "a valid token does not widen the exact origin");
    assert.equal(readFileSync(join(s.dir, "demo.conf"), "utf8"), "name=Before\n");
    assert.equal(readdirSync(join(s.run, "menu")).filter((f) => f.startsWith("launch-control-")).length, 0);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, origin)), 403,
      "hosted login also needs the custom header");

    writeFileSync(s.config, "mode=hotspot\n");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=9999&token=1", ADDRESS, CTL + origin)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL + origin)), 200,
      "an unset PIN keeps the documented default");

    writeFileSync(join(s.dir, "demo.conf"), "needle=before\n");
    const before = readFileSync(join(s.dir, "demo.conf"), "utf8");
    const denied = await post(s.http, "/control/api/config", "mod=demo&needle=after&apply=1", ADDRESS, tokenAuth);
    assert.equal(statusOf(denied), 403, "hosted config cannot bypass the reload action ban");
    assert.equal(readFileSync(join(s.dir, "demo.conf"), "utf8"), before);
    assert.ok(!existsSync(join(s.run, "reload.req")));
    const saved = await post(s.http, "/control/api/config", "mod=demo&needle=after&apply=0", ADDRESS, tokenAuth);
    assert.equal(statusOf(saved), 200);
    assert.equal(jsonOf(saved).reload_needed, true);
    assert.equal(jsonOf(saved).reloading, false);
    assert.match(readFileSync(join(s.dir, "demo.conf"), "utf8"), /needle=after\n/);
    assert.ok(!existsSync(join(s.run, "reload.req")));
    assert.equal(statusOf(await post(s.http, "/control/api/config", "mod=demo&name=Live&apply=1", ADDRESS, tokenAuth)), 200,
      "a live change needs no reload");
    assert.ok(!existsSync(join(s.run, "reload.req")));

    const beforeBig = readFileSync(join(s.dir, "demo.conf"), "utf8");
    for (const path of ["config", "action"]) {
      const big = await request(s.http, `POST /control/api/${path} HTTP/1.1\r\nHost: ${ADDRESS}\r\nContent-Length: ${contract.network.control_body_max + 1}\r\n${tokenAuth}Connection: close\r\n\r\n`);
      assert.equal(statusOf(big), 413, path);
    }
    assert.equal(readFileSync(join(s.dir, "demo.conf"), "utf8"), beforeBig);
    assert.ok(!existsSync(join(s.run, "reload.req")));
  } finally { await stopServer(s); }
});

test("control API: the token fallback returns a session token that works without cookies and is bound to the client", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL);
    assert.equal(statusOf(login), 200);
    assert.match(headerOf(login, "Set-Cookie"), /^tgctl=[0-9a-f]{32}; HttpOnly; SameSite=Strict; Path=\/$/);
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

// ---- remembered browsers ----------------------------------------------------------------------

const SITE = "https://tg.popi.tech";
const HOSTED = `Origin: ${SITE}\r\n`;
const DAY = 86400;

/** A login that asks to be remembered; token is the device token (also in the cookie) */
async function remember(s: Server, extra = "", headers = CTL, from?: string) {
  const reply = await post(s.http, "/control/api/login", `pin=0000&remember=1&token=1${extra}`, ADDRESS, headers, from);
  assert.equal(statusOf(reply), 200, reply);
  const body = jsonOf(reply);
  assert.equal(body.remembered, true);
  assert.match(String(body.token), /^[0-9a-f]{48}$/);
  return { token: String(body.token), cookie: cookieOf(reply), reply };
}
const stateAs = (s: Server, cookie: string, from?: string, headers = "") => get(s.http, "/control/api/state", ADDRESS, `Cookie: ${cookie}\r\n${headers}`, from);
const viaToken = (s: Server, token: string, headers = "") => get(s.http, "/control/api/state", ADDRESS, `X-Tinkerglass-Control-Token: ${token}\r\n${headers}`);
const deviceFile = (s: Server) => join(s.data, contract.network.control_devices_file);
const deviceFloorFile = (s: Server) => join(s.data, contract.network.control_devices_floor_file);
/** the file's records as lines of tab-separated fields, after its header */
const deviceRows = (s: Server) => readFileSync(deviceFile(s), "utf8").split("\n").slice(1).filter(Boolean).map((l) => l.split("\t"));
const deviceHeader = (s: Server) => readFileSync(deviceFile(s), "utf8").split("\n")[0].split("\t");
/** write the records back as given, under the file's own header (what a test that ages a record does) */
const writeRows = (s: Server, rows: string[][]) =>
  writeFileSync(deviceFile(s), `${deviceHeader(s).join("\t")}\n${rows.map((r) => r.join("\t")).join("\n")}\n`);
/** the PIN lives in the portal's config file */
const setPin = (s: Server, pin: string, extra = "") => writeFileSync(s.config, `mode=hotspot\ncontrol_pin=${pin}\n${extra}`);
const sha256 = (text: string) => createHash("sha256").update(text).digest("hex");

test("remembered browser: a PIN session is lost when the portal restarts, a remembered one is not", async () => {
  const s = await startServer({ menu: MENU });
  let again: Server | undefined;
  try {
    const plain = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const plainCookie = cookieOf(plain);
    const staleTmp = `${deviceFile(s)}.${s.child.pid}`;
    writeFileSync(staleTmp, "stale", { mode: 0o644 });
    chmodSync(staleTmp, 0o644);
    const kept = await remember(s, "&label=Chrome%20on%20Linux");
    assert.match(headerOf(kept.reply, "Set-Cookie"), new RegExp(`^tgctl=${kept.token}; HttpOnly; SameSite=Strict; Path=/; Max-Age=${30 * DAY}$`));
    assert.equal(jsonOf(kept.reply).days, 30);
    assert.equal(statusOf(await stateAs(s, plainCookie)), 200);
    assert.equal(statusOf(await stateAs(s, kept.cookie)), 200);
    assert.equal(jsonOf(await stateAs(s, kept.cookie)).remembered, true);
    assert.equal(jsonOf(await stateAs(s, plainCookie)).remembered, false);
    await stopServer(s);
    again = await startServer({ again: s, menu: MENU });
    assert.equal(statusOf(await stateAs(again, plainCookie)), 401, "RAM sessions end with the process (the cause of the re-prompts)");
    assert.equal(statusOf(await stateAs(again, kept.cookie)), 200, "a remembered browser does not notice the restart");
    assert.equal(statusOf(await viaToken(again, kept.token)), 200, "nor does the token a hosted app keeps");
    const rows = deviceRows(again);
    assert.equal(rows.length, 1);
    assert.equal(rows[0][1], sha256(kept.token), "only the hash is on the goggles");
    assert.equal(rows[0][6], "Chrome on Linux");
    const storeText = readFileSync(deviceFile(again), "utf8");
    assert.match(storeText, /^tinkerglass-devices\t3\t1\t[0-9:]+\n/, "format 3: a generation and the config file's stat");
    assert.equal(rows[0][2], "1", "the record carries the PIN generation it was made in");
    assert.doesNotMatch(storeText, new RegExp(`${kept.token}|0000`), "no token, no PIN");
    for (const f of [rows[0][1], ""]) assert.notEqual(rows[0][2], sha256(`${f}:0000`).slice(0, 16), "no PIN fingerprint of any kind");
    assert.equal(readdirSync(again.data).some((n) => /key/.test(n)), false, "and no key file to guard");
    assert.equal(statSync(deviceFile(again)).mode & 0o777, 0o600, "a pre-existing temp file cannot widen the mode");
    assert.doesNotMatch(again.err(), new RegExp(`${kept.token}|0000`));
  } finally { if (again) await stopServer(again); else await stopServer(s); }
});

test("remembered browser: a store others can write is refused, a readable one is fine, and an old prototype's files are removed", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const kept = await remember(s);
    chmodSync(deviceFile(s), 0o644);
    assert.equal(statusOf(await viaToken(s, kept.token)), 200, "hashes are no secret: readable is fine");
    chmodSync(deviceFile(s), 0o666);
    assert.equal(statusOf(await viaToken(s, kept.token)), 401, "a store anyone can write could gain a browser: refused");
    chmodSync(deviceFile(s), 0o600);
    assert.equal(statusOf(await viaToken(s, kept.token)), 200, "and fine again once only its owner can write it");
    // a format-1 or format-2 store from the prototype, with its key file: removed, not migrated
    for (const header of ["tinkerglass-devices\t1", "tinkerglass-devices\t2"]) {
      const rows = deviceRows(s);
      writeFileSync(deviceFile(s), `${header}\n${rows.map((r) => r.join("\t")).join("\n")}\n`, { mode: 0o600 });
      writeFileSync(join(s.data, "control_devices_key"), `${"a".repeat(64)}\n`, { mode: 0o600 });
      assert.equal(statusOf(await viaToken(s, kept.token)), 401, `${header}: not accepted`);
      assert.equal(existsSync(deviceFile(s)), false, "the old store is gone");
      assert.equal(existsSync(join(s.data, "control_devices_key")), false, "and so is its key");
      const again = await remember(s);
      assert.equal(statusOf(await viaToken(s, again.token)), 200, "a new login starts a clean store");
      assert.equal(deviceRows(s).length, 1);
      kept.token = again.token;
    }
  } finally { await stopServer(s); }
});

test("remembered browser: logout during a store outage is retryable, and absence is idempotent", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const kept = await remember(s);
    const logout = (token = kept) => post(s.http, "/control/api/logout", "", ADDRESS, `${CTL}Cookie: ${token.cookie}\r\n`);
    chmodSync(deviceFile(s), 0o666);
    assert.equal(statusOf(await logout()), 503, "an unchecked credential is not reported as revoked");
    chmodSync(deviceFile(s), 0o600);
    assert.equal(statusOf(await viaToken(s, kept.token)), 200, "the credential survived the outage");
    assert.equal(statusOf(await logout()), 200, "the same logout can be retried");
    assert.equal(statusOf(await viaToken(s, kept.token)), 401);

    const absent = await remember(s);
    rmSync(deviceFile(s));
    assert.equal(statusOf(await logout(absent)), 200, "a confirmed absent credential needs no retry");
  } finally { await stopServer(s); }
});

test("remembered browser: Forget all removes even a store that is refused", async () => {
  const s = await startServer({ menu: MENU });
  try {
    await remember(s);
    const plain = cookieOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL));
    chmodSync(deviceFile(s), 0o666);
    const reply = await post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${plain}\r\n`);
    assert.equal(statusOf(reply), 200);
    assert.equal(existsSync(deviceFile(s)), false, "fixing the mode later cannot resurrect the records");
  } finally { await stopServer(s); }
});

test("control PIN: a large config uses its bounded prefix and never guesses the public default", async () => {
  const s = await startServer({ pin: "0042" });
  try {
    writeFileSync(s.config, `control_pin=0042\n${"x".repeat(9000)}`);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0042&token=1", ADDRESS, CTL)), 200,
      "a valid PIN at the start of a large config is read");
    writeFileSync(s.config, `${"x".repeat(9000)}\ncontrol_pin=0042\n`);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL)), 503,
      "an unread PIN beyond the bound is an error, not the public default");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0042&token=1", ADDRESS, CTL)), 503);
  } finally { await stopServer(s); }
});

test("PIN generation: a new PIN voids every remembered browser, however it is noticed, and nothing is derived from the PIN", async () => {
  const s = await startServer({ menu: MENU });
  let again: Server | undefined;
  try {
    const a = await remember(s);
    // the same PIN rewritten, or another setting written while the portal runs, is no PIN change
    setPin(s, "0000", "ssid=Lab\n");
    await sleep(900);
    assert.equal(statusOf(await stateAs(s, a.cookie)), 200, "another setting changed, the PIN did not");
    assert.equal(deviceHeader(s)[2], "1");
    // a new PIN, seen by the portal's own tick before any request
    setPin(s, "4321");
    await sleep(900);
    assert.equal(deviceHeader(s)[2], "2", "the generation moved on its own");
    assert.equal(deviceRows(s).length, 0, "with no record of the old generation");
    assert.equal(statusOf(await stateAs(s, a.cookie)), 401);
    const b = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    const token = String(jsonOf(b).token);
    assert.equal(deviceRows(s)[0][2], "2", "a new record is of the new generation");
    assert.doesNotMatch(readFileSync(deviceFile(s), "utf8"), /4321|0000/);
    // a record of an older generation that turns up in the file (a restored copy) is not honoured
    const stale = "c".repeat(48);
    const staleHash = sha256(stale);
    writeFileSync(deviceFile(s), `${readFileSync(deviceFile(s), "utf8")}${[staleHash.slice(0, 12), staleHash, "1", "0", "1", "1", ""].join("\t")}\n`, { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, stale)), 401, "a record of generation 1 in a generation 2 store");
    assert.equal(statusOf(await viaToken(s, token)), 200);
    // the PIN changes while the portal is not running: its config file shows it
    await stopServer(s);
    setPin(s, "1357");
    again = await startServer({ again: s, menu: MENU });
    assert.equal(statusOf(await viaToken(again, token)), 401, "noticed at the next start");
    assert.equal(deviceHeader(again)[2], "3");
    const c = await post(again.http, "/control/api/login", "pin=1357&remember=1&token=1", ADDRESS, CTL);
    const token2 = String(jsonOf(c).token);
    await stopServer(again);
    again = await startServer({ again, menu: MENU });
    assert.equal(statusOf(await viaToken(again, token2)), 200, "a restart with the file untouched is no change");
    await stopServer(again);
    writeFileSync(again.config, "mode=hotspot\ncontrol_pin=1357\nssid=Other\n");
    again = await startServer({ again, menu: MENU });
    assert.equal(statusOf(await viaToken(again, token2)), 401,
      "another setting written while the portal was down looks like a PIN change to a portal that never saw the PIN: it signs out, never in");
  } finally { if (again) await stopServer(again); else await stopServer(s); }
});

test("PIN generation: a PIN write racing a login cannot mint a credential under the new PIN", async () => {
  for (const remember of [false, true]) {
    const s = await startServer({ menu: MENU, env: { TG_PORTAL_LOGIN_RACE_PIN: "4321" } });
    try {
      const reply = await post(s.http, "/control/api/login", `pin=0000&token=1${remember ? "&remember=1" : ""}`, ADDRESS, CTL);
      assert.equal(statusOf(reply), 401, `old PIN accepted after the write (remember=${remember})`);
      const token = String(jsonOf(reply).token ?? "");
      if (token) assert.equal(statusOf(await viaToken(s, token)), 401, "a token issued by the raced login is not usable");
      if (remember) assert.equal(existsSync(deviceFile(s)) ? deviceRows(s).length : 0, 0, "a rejected login leaves no browser row");
      assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=4321&token=1&remember=1", ADDRESS, CTL)), 200,
        "the new PIN still works");
    } finally { await stopServer(s); }
  }
});

test("PIN generation: restoring an older store cannot roll back revocation", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s);
    const backup = readFileSync(deviceFile(s), "utf8");
    setPin(s, "4321");
    await sleep(900);
    const b = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(b), 200);
    writeFileSync(deviceFile(s), backup, { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, a.token)), 401, "a generation-1 backup is not accepted under generation 2");
    setPin(s, "0000");
    await sleep(900);
    writeFileSync(deviceFile(s), backup, { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, a.token)), 401, "changing back to the old PIN does not revive its first generation");
  } finally { await stopServer(s); }
});

test("PIN generation: a new store after Forget all advances the generation", async () => {
  const s = await startServer({ menu: MENU });
  try {
    await remember(s);
    setPin(s, "4321");
    await sleep(900);
    const b = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    const cookie = cookieOf(b);
    assert.equal(statusOf(await post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${cookie}\r\n`)), 200);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL)), 200);
    assert.equal(deviceHeader(s)[2], "3", "Forget all advances the PIN generation instead of resetting it");
  } finally { await stopServer(s); }
});

test("PIN generation: the floor survives Forget all and restart, and the first new login works", async () => {
  let cur = await startServer({ menu: MENU });
  try {
    await remember(cur);
    setPin(cur, "4321");
    await sleep(900);
    const second = await post(cur.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    const secondToken = String(jsonOf(second).token);
    const backup = readFileSync(deviceFile(cur), "utf8");
    setPin(cur, "1357");
    await sleep(900);
    const third = await post(cur.http, "/control/api/login", "pin=1357&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(await post(cur.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${cookieOf(third)}\r\n`)), 200);
    assert.match(readFileSync(deviceFloorFile(cur), "utf8"), /\t4\n/);
    await stopServer(cur);
    setPin(cur, "4321");
    cur = await startServer({ again: cur, menu: MENU });
    const first = await post(cur.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(first), 200, "the first correct login after the restart works");
    assert.equal(deviceHeader(cur)[2], "5", "the downtime PIN change advances the persisted floor again");
    writeFileSync(deviceFile(cur), backup, { mode: 0o600 });
    assert.equal(statusOf(await viaToken(cur, secondToken)), 401, "a backup below the persisted floor is rejected");
    assert.match(readFileSync(deviceFloorFile(cur), "utf8"), /\t5\n/);
  } finally { await stopServer(cur); }
});

test("PIN generation: the exact pre-Forget-all backup stays revoked after restart", async () => {
  let cur = await startServer({ menu: MENU });
  try {
    const a = await remember(cur);
    const backup = readFileSync(deviceFile(cur), "utf8");
    assert.equal(statusOf(await post(cur.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${a.cookie}\r\n`)), 200);
    assert.match(readFileSync(deviceFloorFile(cur), "utf8"), /\t2\n/);
    await stopServer(cur);
    writeFileSync(deviceFile(cur), backup, { mode: 0o600 });
    cur = await startServer({ again: cur, menu: MENU });
    assert.equal(statusOf(await viaToken(cur, a.token)), 401, "the exact forgotten generation is below the advanced floor");
    const b = await post(cur.http, "/control/api/login", "pin=0000&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(b), 200, "a new login works on the first try");
    assert.equal(deviceHeader(cur)[2], "3", "a missing store after restart is conservatively a new generation");
  } finally { await stopServer(cur); }
});

test("PIN generation: a damaged older store cannot lower the floor before the next check", async () => {
  const s = await startServer({ menu: MENU });
  try {
    await remember(s);
    setPin(s, "4321");
    await sleep(900);
    const second = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    const secondToken = String(jsonOf(second).token);
    const backup = readFileSync(deviceFile(s), "utf8");
    setPin(s, "1357");
    await sleep(900);
    setPin(s, "4321");
    await sleep(900);
    writeFileSync(deviceFile(s), "tinkerglass-devices\t3\t1\t1:2:3:4\nnot-a-record\n", { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, secondToken)), 401, "the damaged store is refused");
    writeFileSync(deviceFile(s), backup, { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, secondToken)), 401, "the damaged load did not lower the floor for this restore");
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t4\n/);
  } finally { await stopServer(s); }
});

test("PIN generation: a plain login does not mark a changed PIN as already seen", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s);
    setPin(s, "4321");
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=4321&token=1", ADDRESS, CTL)), 200);
    await sleep(900);
    assert.equal(statusOf(await viaToken(s, a.token)), 401, "the plain login did not suppress the generation change");
    assert.equal(deviceHeader(s)[2], "2");
  } finally { await stopServer(s); }
});

test("PIN generation: fallback without a store still revokes and retries the floor write", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s);
    const backup = readFileSync(deviceFile(s), "utf8");
    setPin(s, "4321");
    rmSync(s.data, { recursive: true });
    const fallback = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(fallback), 200);
    assert.equal(jsonOf(fallback).remembered, false, "no store means a plain session, not a remembered one");
    mkdirSync(s.data, { recursive: true });
    await sleep(900);
    writeFileSync(deviceFile(s), backup, { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, a.token)), 401, "the fallback did not bless the old generation");
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/);
  } finally { await stopServer(s); }
});

test("PIN generation: raising the floor revokes records already in memory", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s);
    writeFileSync(deviceFloorFile(s), "tinkerglass-generation\t2\n", { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, a.token)), 401, "the old record does not acquire the new generation in place");
    const b = await post(s.http, "/control/api/login", "pin=0000&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(b), 200);
    assert.equal(deviceHeader(s)[2], "2");
  } finally { await stopServer(s); }
});

test("PIN generation: a floor write stays pending until durable and both Forget paths retry", async () => {
  const s = await startServer({ menu: MENU, env: { TG_PORTAL_TICK_OFF: "1" } });
  try {
    const a = await remember(s);
    const blocked = `${deviceFloorFile(s)}.${s.child.pid}`;
    const revoke = (cookie: string) => post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${cookie}\r\n`);
    const logout = (cookie: string) => post(s.http, "/control/api/logout", "", ADDRESS, `${CTL}Cookie: ${cookie}\r\n`);
    mkdirSync(blocked);
    assert.equal(statusOf(await revoke(a.cookie)), 503);
    assert.equal(existsSync(deviceFile(s)), true, "the old store is not removed before the floor is durable");
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t1\n/);
    assert.equal(statusOf(await post(s.http, "/control/api/devices", "revoke=all", ADDRESS, CTL)), 401,
      "an unauthenticated request cannot finish a pending revocation");
    assert.equal(statusOf(await logout(a.cookie)), 503);
    rmSync(blocked, { recursive: true });
    assert.equal(statusOf(await logout(a.cookie)), 200, "logout retries the pending floor write and revocation");
    assert.equal(statusOf(await viaToken(s, a.token)), 401);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/);

    const b = await remember(s);
    mkdirSync(blocked);
    assert.equal(statusOf(await revoke(b.cookie)), 503);
    rmSync(blocked, { recursive: true });
    assert.equal(statusOf(await revoke(b.cookie)), 200, "revoke=all retries the same pending revocation");
    assert.equal(statusOf(await viaToken(s, b.token)), 401);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t3\n/);
  } finally { await stopServer(s); }
});

test("PIN generation: a floor write that keeps failing is tried again on a backoff, however busy the portal is", async () => {
  const log = join(TMP, `floor-writes-${process.pid}-${Math.random().toString(16).slice(2)}`);
  const s = await startServer({ menu: MENU, env: { TG_PORTAL_FLOOR_WRITE_LOG: log } });
  try {
    const a = await remember(s);
    const attempts = () => (existsSync(log) ? statSync(log).size : 0);
    const blocked = `${deviceFloorFile(s)}.${s.child.pid}`;
    mkdirSync(blocked);
    setPin(s, "4321");
    await sleep(700);
    const before = attempts();
    assert.ok(before >= 1, "the PIN change tried to write the generation");
    for (let i = 0; i < 120; i++) assert.equal(statusOf(await viaToken(s, a.token)), 401);
    assert.ok(attempts() - before <= 3, `120 requests made ${attempts() - before} more floor writes`);
    rmSync(blocked, { recursive: true });
    for (let i = 0; i < 80 && !/\t2\n/.test(readFileSync(deviceFloorFile(s), "utf8")); i++) await sleep(100);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/, "the generation is written once the folder works again, within the longest wait");
    assert.equal(statusOf(await viaToken(s, a.token)), 401);
    const done = attempts();
    await sleep(900);
    assert.equal(attempts(), done, "no more writes once it is durable");
  } finally { await stopServer(s); }
});

test("PIN generation: a renamed floor with an unsynced parent is not acknowledged", async () => {
  const flag = join(TMP, `fsync-fail-${process.pid}-${Math.random().toString(16).slice(2)}`);
  const s = await startServer({ menu: MENU, env: { TG_PORTAL_FSYNC_DIR_FAIL_FILE: flag, TG_PORTAL_TICK_OFF: "1" } });
  try {
    const a = await remember(s);
    const revoke = () => post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${a.cookie}\r\n`);
    writeFileSync(flag, "fail\n");
    assert.equal(statusOf(await revoke()), 503, "the visible rename is not durable until the parent is synced");
    assert.equal(existsSync(deviceFile(s)), true, "the old store stays while revocation is pending");
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/, "the new floor may be visible but is not acknowledged");
    rmSync(flag);
    assert.equal(statusOf(await revoke()), 200, "the same authorized request retries the pending durability write");
    assert.equal(statusOf(await viaToken(s, a.token)), 401);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/);
  } finally {
    rmSync(flag, { force: true });
    await stopServer(s);
  }
});

test("PIN generation: a refused floor is not replaced and the retry stays authorized", async () => {
  const s = await startServer({ menu: MENU });
  try {
    await remember(s);
    setPin(s, "4321");
    await sleep(900);
    const b = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    const token = String(jsonOf(b).token);
    const plain = cookieOf(await post(s.http, "/control/api/login", "pin=4321&token=1", ADDRESS, CTL));
    chmodSync(deviceFloorFile(s), 0o666);
    const revoke = () => post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${plain}\r\n`);
    assert.equal(statusOf(await revoke()), 503, "an unverifiable floor is not replaced");
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/);
    chmodSync(deviceFloorFile(s), 0o600);
    assert.equal(statusOf(await viaToken(s, token)), 200, "the failed revocation leaves the credential retryable");
    assert.equal(statusOf(await revoke()), 200);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t3\n/);
    assert.equal(statusOf(await viaToken(s, token)), 401);
  } finally { await stopServer(s); }
});

test("PIN generation: a completed Forget all acknowledges only the same retry credential", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s);
    const b = await remember(s);
    const blocked = `${deviceFloorFile(s)}.${s.child.pid}`;
    const revoke = (cookie: string) => post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${cookie}\r\n`);
    mkdirSync(blocked);
    assert.equal(statusOf(await revoke(a.cookie)), 503);
    const plain = cookieOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL));
    assert.equal(statusOf(await revoke(plain)), 503, "a helper's failed retry does not replace the original receipt");
    const unrelated = await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL + HOSTED);
    assert.equal(statusOf(unrelated), 200, "an unrelated hosted login does not cancel the retry receipt");
    rmSync(blocked, { recursive: true });
    await sleep(900); // the production tick finishes the pending revocation first
    assert.equal(statusOf(await revoke(b.cookie)), 401, "a different credential is not an authorized retry");
    const retry = await revoke(a.cookie);
    assert.equal(statusOf(retry), 200, "the previously authorized retry is idempotent after the tick");
    assert.equal(jsonOf(retry).removed, 0, "the retry does not start another revocation");
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/);
    assert.equal(statusOf(await post(s.http, "/control/api/devices", "revoke=all", ADDRESS, CTL)), 401,
      "an unrelated unauthenticated request is not accepted");
  } finally { await stopServer(s); }
});

test("PIN generation: a PIN-session retry keeps its client binding after the tick", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s);
    const plain = cookieOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL));
    const blocked = `${deviceFloorFile(s)}.${s.child.pid}`;
    const revoke = (from?: string) => post(s.http, "/control/api/devices", "revoke=all", ADDRESS,
      `${CTL}Cookie: ${plain}\r\n`, from);
    mkdirSync(blocked);
    assert.equal(statusOf(await revoke()), 503);
    assert.equal(statusOf(await revoke("127.0.0.2")), 401, "the same session token from another address is not a retry");
    rmSync(blocked, { recursive: true });
    await sleep(900);
    const retry = await revoke();
    assert.equal(statusOf(retry), 200);
    assert.equal(jsonOf(retry).removed, 0);
    assert.equal(statusOf(await viaToken(s, a.token)), 401);
  } finally { await stopServer(s); }
});

test("PIN generation: a later Forget all is not suppressed by an old PIN-session receipt", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const plain = cookieOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL));
    const revoke = () => post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${plain}\r\n`);
    await remember(s);
    assert.equal(statusOf(await revoke()), 200, "the first Forget all succeeds immediately");
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/);
    const b = await remember(s);
    const second = await revoke();
    assert.equal(statusOf(second), 200);
    assert.equal(jsonOf(second).removed, 1, "an immediate success left no receipt to suppress the new operation");
    assert.equal(statusOf(await viaToken(s, b.token)), 401);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t3\n/);

    await remember(s);
    const blocked = `${deviceFloorFile(s)}.${s.child.pid}`;
    mkdirSync(blocked);
    assert.equal(statusOf(await revoke()), 503);
    rmSync(blocked, { recursive: true });
    await sleep(900);
    const d = await remember(s);
    const third = await revoke();
    assert.equal(statusOf(third), 200);
    assert.equal(jsonOf(third).removed, 1, "a later enrollment ends the old PIN-session retry epoch");
    assert.equal(statusOf(await viaToken(s, d.token)), 401);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t5\n/);
  } finally { await stopServer(s); }
});

test("PIN generation: a Forget-all retry receipt expires on its own monotonic lifetime", async () => {
  const s = await startServer({ menu: MENU, env: { TG_PORTAL_SESSION_MS: "150", TG_PORTAL_TICK_OFF: "1" } });
  const blocked = `${deviceFloorFile(s)}.${s.child.pid}`;
  try {
    const a = await remember(s);
    const revoke = () => post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${a.cookie}\r\n`);
    mkdirSync(blocked);
    assert.equal(statusOf(await revoke()), 503);
    await sleep(250);
    assert.equal(statusOf(await revoke()), 401, "an expired receipt is not accepted even while revocation is pending");
    assert.equal(existsSync(deviceFile(s)), true);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t1\n/);
  } finally {
    rmSync(blocked, { recursive: true, force: true });
    await stopServer(s);
  }
});

test("PIN generation: a new login after a no-store PIN change keeps the advanced generation", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s);
    const backup = readFileSync(deviceFile(s), "utf8");
    rmSync(deviceFile(s));
    setPin(s, "4321");
    await sleep(900);
    const b = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(b), 200);
    assert.equal(jsonOf(b).remembered, true);
    assert.equal(deviceHeader(s)[2], "2");
    const token = String(jsonOf(b).token);
    writeFileSync(deviceFile(s), backup, { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, a.token)), 401, "the new login did not reset the generation and revive the old browser");
    assert.equal(statusOf(await viaToken(s, token)), 401);
    const c = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(c), 200, "the first new login after the rejected restore works");
    assert.equal(deviceHeader(s)[2], "2");
    assert.equal(deviceRows(s).length, 1);
  } finally { await stopServer(s); }
});

test("PIN generation: Forget all with no store still advances the floor", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s);
    const backup = readFileSync(deviceFile(s), "utf8");
    rmSync(deviceFile(s));
    await sleep(900);
    const plain = cookieOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL));
    assert.equal(statusOf(await post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${plain}\r\n`)), 200);
    assert.match(readFileSync(deviceFloorFile(s), "utf8"), /\t2\n/);
    writeFileSync(deviceFile(s), backup, { mode: 0o600 });
    assert.equal(statusOf(await viaToken(s, a.token)), 401, "a same-generation backup cannot undo Forget all");
  } finally { await stopServer(s); }
});

test("PIN generation: a store-only restore after restart still notices a changed PIN", async () => {
  let cur = await startServer({ menu: MENU });
  try {
    const a = await remember(cur);
    const backup = readFileSync(deviceFile(cur), "utf8");
    setPin(cur, "4321");
    await sleep(900);
    await stopServer(cur);
    writeFileSync(deviceFile(cur), backup, { mode: 0o600 });
    cur = await startServer({ again: cur, menu: MENU });
    assert.equal(statusOf(await viaToken(cur, a.token)), 401, "the changed config stat starts a new generation before authentication");
    assert.equal(deviceRows(cur).length, 0);
  } finally { await stopServer(cur); }
});

test("clock policy: the periodic tick anchors an undated record without a control request", async () => {
  const clockDir = mkdtempSync(join(TMP, "clock-tick-"));
  const wallFile = join(clockDir, "wall");
  const setWall = (v: number) => writeFileSync(wallFile, `${v}\n`);
  setWall(1_000_000_000);
  const s = await startServer({ menu: MENU, env: { TG_PORTAL_WALL_FILE: wallFile } });
  try {
    const a = await remember(s);
    const stamp = () => Number(deviceRows(s).find((r) => r[1] === sha256(a.token))![5]);
    assert.equal(stamp(), 0);
    setWall(1_700_000_100);
    await sleep(900);
    assert.ok(stamp() > 1_700_000_000 && stamp() <= 1_700_000_100, `the tick dated the record (${stamp()})`);
  } finally { await stopServer(s); }
});

test("PIN session: its idle lifetime slides while the browser is used, and ends when it is not", async () => {
  const s = await startServer({ menu: MENU, env: { TG_PORTAL_SESSION_MS: "1500" } });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL);
    const cookie = cookieOf(login);
    assert.doesNotMatch(headerOf(login, "Set-Cookie"), /Max-Age/, "a session cookie: the portal's idle timer decides, not a fixed browser-side hour");
    await sleep(900);
    assert.equal(statusOf(await stateAs(s, cookie)), 200);
    await sleep(900);
    assert.equal(statusOf(await stateAs(s, cookie)), 200, "1.8 s after login but 0.9 s after the last use: still in");
    await sleep(1800);
    assert.equal(statusOf(await stateAs(s, cookie)), 401, "left alone past the idle time: out");
  } finally { await stopServer(s); }
});

test("PIN session: a PIN change ends every PIN session, whether the tick or a request sees it first", async () => {
  for (const tick of [true, false]) {
    const s = await startServer({ menu: MENU, env: tick ? {} : { TG_PORTAL_TICK_OFF: "1" } });
    try {
      const cookie = cookieOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL));
      const token = String(jsonOf(await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL)).token);
      assert.equal(statusOf(await stateAs(s, cookie)), 200);
      setPin(s, "0000", "ssid=Lab\n");
      if (tick) await sleep(900);
      assert.equal(statusOf(await stateAs(s, cookie)), 200, `another setting is no PIN change (tick=${tick})`);
      setPin(s, "4321");
      if (tick) await sleep(900);
      assert.equal(statusOf(await stateAs(s, cookie)), 401, `the cookie session is out (tick=${tick})`);
      assert.equal(statusOf(await viaToken(s, token)), 401, `the token session is out (tick=${tick})`);
      const fresh = cookieOf(await post(s.http, "/control/api/login", "pin=4321", ADDRESS, CTL));
      assert.equal(statusOf(await stateAs(s, fresh)), 200, "a session under the new PIN works");
    } finally { await stopServer(s); }
  }
});

test("remembered browser: not bound to the client address, a PIN session is", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const kept = await remember(s);
    assert.equal(statusOf(await stateAs(s, kept.cookie, "127.0.0.2")), 200, "the phone came back with another lease");
    assert.equal(statusOf(await viaToken(s, kept.token)), 200);
    const plain = cookieOf(await post(s.http, "/control/api/login", "pin=0000", ADDRESS, CTL));
    assert.equal(statusOf(await stateAs(s, plain, "127.0.0.2")), 401);
  } finally { await stopServer(s); }
});

test("remembered browser: idle for 30 days ends it, use moves the end and renews the cookie, an unset clock expires nothing", async () => {
  const s = await startServer({ menu: MENU, env: { TG_PORTAL_TOUCH_S: "2" } });
  try {
    const now = () => Math.floor(Date.now() / 1000);
    const age = (token: string, lastUsed: number) => {
      const rows = deviceRows(s);
      const row = rows.find((r) => r[1] === sha256(token))!;
      row[5] = String(lastUsed);
      writeRows(s, rows);
    };
    const a = await remember(s);
    age(a.token, now() - 31 * DAY);
    assert.equal(statusOf(await stateAs(s, a.cookie)), 401, "31 days idle");
    assert.equal(existsSync(deviceFile(s)) ? deviceRows(s).length : 0, 0, "and gone from the file");

    const b = await remember(s);
    age(b.token, now() - 29 * DAY);
    const used = await stateAs(s, b.cookie);
    assert.equal(statusOf(used), 200, "29 days idle");
    assert.match(headerOf(used, "Set-Cookie"), new RegExp(`^tgctl=${b.token}; HttpOnly; SameSite=Strict; Path=/; Max-Age=${30 * DAY}$`), "the cookie lives on with it");
    assert.ok(Math.abs(Number(deviceRows(s)[0][5]) - now()) < 5, "last_used moved to now");
    const second = await stateAs(s, b.cookie);
    assert.equal(headerOf(second, "Set-Cookie"), "", "not renewed again within the gap");

    const c = await remember(s);
    age(c.token, 0);
    assert.equal(statusOf(await stateAs(s, c.cookie)), 200, "a record made before the clock was set");
    assert.ok(Number(deviceRows(s).find((r) => r[1] === sha256(c.token))![5]) > 1_700_000_000, "is dated at its first use with a set clock");
    age(c.token, now() + 40 * DAY);
    assert.equal(statusOf(await stateAs(s, c.cookie)), 200, "a clock that went back is not an expiry");
    assert.ok(Math.abs(Number(deviceRows(s).find((r) => r[1] === sha256(c.token))![5]) - now()) < 5,
      "a future timestamp is rebased instead of keeping the token alive indefinitely");
    age(c.token, now() - 31 * DAY);
    assert.equal(statusOf(await stateAs(s, c.cookie)), 401, "and the rebased record can still expire");
  } finally { await stopServer(s); }
});

test("clock policy: a time scale of the portal's own, nothing expires on an untrusted clock, nothing lives past 30 days from its next use", async () => {
  const clockDir = mkdtempSync(join(TMP, "clock-"));
  const wallFile = join(clockDir, "wall");
  const setWall = (v: number) => writeFileSync(wallFile, `${v}\n`);
  const env = { TG_PORTAL_WALL_FILE: wallFile, TG_PORTAL_TOUCH_S: "1" };
  const W = 1_700_000_100;
  const stamp = (s: Server, token: string) => Number(deviceRows(s).find((r) => r[1] === sha256(token))![5]);
  setWall(1_000_000_000);                         // boot with the clock not set
  let cur = await startServer({ menu: MENU, env });
  try {
    const a = await remember(cur);
    assert.equal(stamp(cur, a.token), 0, "made while the clock is unset: no time yet");
    assert.equal(statusOf(await stateAs(cur, a.cookie)), 200);
    assert.equal(stamp(cur, a.token), 0, "used while the clock is unset: still none, and it works");
    setWall(W);                                   // the app sets the clock
    assert.equal(statusOf(await stateAs(cur, a.cookie)), 200);
    assert.ok(stamp(cur, a.token) <= W && stamp(cur, a.token) > W - 10, `dated at the use, not at some later moment (${stamp(cur, a.token) - W})`);

    // a record older than 30 days by the trusted clock goes at once; one 29 days old is not extended past its 30th
    const b = await remember(cur);
    const rows = deviceRows(cur);
    rows.find((r) => r[1] === sha256(b.token))![5] = String(W - 31 * DAY);
    writeRows(cur, rows);
    assert.equal(statusOf(await stateAs(cur, b.cookie)), 401, "31 days idle on a trusted clock");

    // wall clock jumps while running are ignored: the scale carries on
    setWall(W + 40 * DAY);
    await sleep(1100);
    assert.equal(statusOf(await stateAs(cur, a.cookie)), 200, "a forward jump is not 40 idle days");
    assert.ok(stamp(cur, a.token) < W + 100, "and the stamp follows the scale, not the wall clock");
    setWall(W - 40 * DAY);
    await sleep(1100);
    assert.equal(statusOf(await stateAs(cur, a.cookie)), 200, "a backward jump is no expiry");
    assert.ok(stamp(cur, a.token) >= W && stamp(cur, a.token) < W + 100, "and moves nothing back");

    // boot with the clock earlier than the newest record: nothing expires until a browser is used
    const c = await remember(cur);
    const old = await remember(cur);
    const all = deviceRows(cur);
    all.find((r) => r[1] === sha256(a.token))![5] = String(W + 10 * DAY);      // written under a clock that was ahead
    all.find((r) => r[1] === sha256(old.token))![5] = String(W - 40 * DAY);    // idle for 40 days by any clock
    writeRows(cur, all);
    await stopServer(cur);
    setWall(W);
    cur = await startServer({ again: cur, menu: MENU, env });
    assert.equal(statusOf(await viaToken(cur, "f".repeat(48))), 401);
    assert.equal(deviceRows(cur).length, 3, "an unproven clock expires nothing (not even a stranger's try)");
    assert.equal(statusOf(await viaToken(cur, c.token)), 200, "a browser in use: the clock is the one to follow");
    assert.equal(stamp(cur, a.token), W, "the future timestamp is rebased to now");
    assert.equal(statusOf(await viaToken(cur, old.token)), 401, "and what is idle by that clock expires then");

    // boot with the clock unset again, then set: use dates the record at the use, and an unused one is not extended
    const d = await remember(cur);
    const e = await remember(cur);
    const rows2 = deviceRows(cur);
    rows2.find((r) => r[1] === sha256(d.token))![5] = String(W - 29 * DAY);
    rows2.find((r) => r[1] === sha256(e.token))![5] = String(W - 29 * DAY);
    writeRows(cur, rows2);
    await stopServer(cur);
    setWall(1_000_000_000);
    cur = await startServer({ again: cur, menu: MENU, env });
    assert.equal(statusOf(await viaToken(cur, d.token)), 200, "used while the clock is unset");
    assert.equal(stamp(cur, d.token), 0, "its older time no longer stands for the use");
    assert.equal(stamp(cur, e.token), W - 29 * DAY, "an unused record keeps its own");
    await sleep(1100);
    setWall(W + 2 * DAY);                         // the clock is set, two days after the stamps' scale
    assert.equal(statusOf(await viaToken(cur, a.token)), 200);
    assert.ok(stamp(cur, d.token) <= W + 2 * DAY && stamp(cur, d.token) > W + 2 * DAY - 10, "the use is dated by when it was");
    assert.equal(statusOf(await viaToken(cur, e.token)), 401, "29 days at W is 31 at W + 2 days: it was not extended by the use of another");
  } finally { await stopServer(cur); }
});

test("remembered browser: a list, forgetting one, forgetting all, and deleting the file", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const a = await remember(s, "&label=Laptop");
    const b = await remember(s, "&label=Phone");
    const list = jsonOf(await get(s.http, "/control/api/devices", ADDRESS, `Cookie: ${a.cookie}\r\n`));
    assert.equal(list.days, 30);
    assert.deepEqual((list.devices as { id: string; label: string; current: boolean; hosted: boolean }[]).map((d) => [d.label, d.current, d.hosted]),
      [["Phone", false, false], ["Laptop", true, false]], "least recently used first");
    assert.doesNotMatch(bodyOf(await get(s.http, "/control/api/devices", ADDRESS, `Cookie: ${a.cookie}\r\n`)), new RegExp(`${a.token}|${b.token}|${sha256(a.token)}`));
    assert.equal(statusOf(await get(s.http, "/control/api/devices")), 401);
    const id = (list.devices as { id: string; label: string }[]).find((d) => d.label === "Phone")!.id;
    assert.equal(statusOf(await post(s.http, "/control/api/devices", `revoke=${id}`, ADDRESS, `Cookie: ${a.cookie}\r\n`)), 403, "the CSRF header is required");
    assert.equal(statusOf(await post(s.http, "/control/api/devices", `revoke=${id}`, ADDRESS, `${CTL}Cookie: ${a.cookie}\r\n`)), 200);
    assert.equal(statusOf(await stateAs(s, b.cookie)), 401, "the phone is out");
    assert.equal(statusOf(await stateAs(s, a.cookie)), 200, "the laptop is not");
    const c = await remember(s);
    const all = await post(s.http, "/control/api/devices", "revoke=all", ADDRESS, `${CTL}Cookie: ${a.cookie}\r\n`);
    assert.equal(statusOf(all), 200);
    assert.match(headerOf(all, "Set-Cookie"), /^tgctl=; .*Max-Age=0$/);
    for (const x of [a, c]) assert.equal(statusOf(await stateAs(s, x.cookie)), 401);
    // the file is the truth: removing it forgets every browser, with no restart
    const d = await remember(s);
    assert.equal(statusOf(await stateAs(s, d.cookie)), 200);
    rmSync(deviceFile(s));
    assert.equal(statusOf(await stateAs(s, d.cookie)), 401);
    // logout forgets the browser it was called from
    const e = await remember(s);
    assert.equal(statusOf(await post(s.http, "/control/api/logout", "", ADDRESS, `${CTL}Cookie: ${e.cookie}\r\n`)), 200);
    assert.equal(statusOf(await stateAs(s, e.cookie)), 401);
    assert.equal(existsSync(deviceFile(s)) ? deviceRows(s).length : 0, 0);
  } finally { await stopServer(s); }
});

test("remembered browser: a failed revocation is an error and leaves the credential available to retry", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const kept = await remember(s);
    const blockedTmp = `${deviceFile(s)}.${s.child.pid}`;
    mkdirSync(blockedTmp);
    const logout = () => post(s.http, "/control/api/logout", "", ADDRESS, `${CTL}Cookie: ${kept.cookie}\r\n`);
    assert.equal(statusOf(await logout()), 503);
    assert.equal(statusOf(await viaToken(s, kept.token)), 200, "the credential remains valid after the failed revocation");
    rmSync(blockedTmp, { recursive: true });
    assert.equal(statusOf(await logout()), 200, "the same credential can retry the revocation");
    assert.equal(statusOf(await viaToken(s, kept.token)), 401);
  } finally { await stopServer(s); }
});

test("remembered browser: another PIN ends every remembered browser; the PIN itself is never kept", async () => {
  const s = await startServer({ menu: MENU });
  let again: Server | undefined;
  try {
    const a = await remember(s);
    assert.equal(statusOf(await stateAs(s, a.cookie)), 200);
    assert.doesNotMatch(readFileSync(deviceFile(s), "utf8"), /0000|pin=/);
    writeFileSync(s.config, "mode=hotspot\ncontrol_pin=4321\n");
    assert.equal(statusOf(await stateAs(s, a.cookie)), 401, "the old PIN's browsers are out the moment the PIN changes");
    const b = await post(s.http, "/control/api/login", "pin=4321&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(b), 200);
    const token = String(jsonOf(b).token);
    assert.equal(statusOf(await viaToken(s, token)), 200);
    await stopServer(s);
    again = await startServer({ again: s, menu: MENU });
    assert.equal(statusOf(await viaToken(again, token)), 200, "and the new one survives a restart");
  } finally { if (again) await stopServer(again); else await stopServer(s); }
});

test("remembered browser: lockout rules stay, a wrong PIN or token is not a way in, a lock leaves remembered browsers alone", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const kept = await remember(s);
    for (let i = 0; i < 5; i++) assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=1111&remember=1&token=1", ADDRESS, CTL)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000&remember=1&token=1", ADDRESS, CTL)), 429, "locked, even with the right PIN");
    assert.equal(statusOf(await stateAs(s, kept.cookie)), 200, "a remembered browser is not a login attempt");
    assert.equal(statusOf(await stateAs(s, `tgctl=${"0".repeat(48)}`)), 401);
    const altered = `${kept.token.slice(0, 47)}${kept.token[47] === "0" ? "1" : "0"}`;
    assert.equal(statusOf(await stateAs(s, `tgctl=${altered}`)), 401, "a different token is refused even when the original ends in 0");
    assert.equal(statusOf(await stateAs(s, `tgctl=${kept.token.toUpperCase()}`)), 401);
    assert.equal(statusOf(await post(s.http, "/control/api/login", "pin=0000&remember=1&token=1", ADDRESS, CTL, "127.0.0.3")), 200, "another client is not locked");
    assert.equal(deviceRows(s).length, 2, "no record from the refused logins");
  } finally { await stopServer(s); }
});

test("control tokens: short PIN sessions and remembered tokens both keep their origin scope", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const hostedLogin = await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL + HOSTED);
    const hosted = String(jsonOf(hostedLogin).token);
    assert.match(hosted, /^[0-9a-f]{32}$/);
    const localLogin = await post(s.http, "/control/api/login", "pin=0000&token=1", ADDRESS, CTL);
    const local = String(jsonOf(localLogin).token);
    assert.match(local, /^[0-9a-f]{32}$/);
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, `${HOSTED}X-Tinkerglass-Control-Token: ${hosted}\r\n`)), 200);
    assert.equal(statusOf(await viaToken(s, hosted)), 401, "a hosted session is not a local credential");
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, `${HOSTED}X-Tinkerglass-Control-Token: ${local}\r\n`)), 401,
      "a local session is not a hosted credential");
    assert.equal(statusOf(await viaToken(s, local)), 200);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=reload", ADDRESS,
      `${HOSTED}${CTL}X-Tinkerglass-Control-Token: ${hosted}\r\n`)), 403, "hosted limits still apply in scope");
  } finally { await stopServer(s); }
});

test("remembered browser: the hosted app's token is for its origin alone, and keeps the hosted limits", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const hosted = await remember(s, "", CTL + HOSTED);
    assert.equal(headerOf(hosted.reply, "Set-Cookie"), "", "a hosted login sets no cookie");
    assert.equal(headerOf(hosted.reply, "Access-Control-Allow-Origin"), SITE);
    const auth = `${HOSTED}${CTL}X-Tinkerglass-Control-Token: ${hosted.token}\r\n`;
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, auth)), 200);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=key&key=OK", ADDRESS, auth)), 200);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=reload", ADDRESS, auth)), 403);
    assert.equal(statusOf(await post(s.http, "/control/api/action", "action=power&mode=off", ADDRESS, auth)), 403);
    assert.equal(statusOf(await get(s.http, "/control/api/devices", ADDRESS, auth)), 401, "the hosted app cannot list or forget the others: its token is not valid there");
    assert.equal(headerOf(await get(s.http, "/control/api/devices", ADDRESS, auth), "Access-Control-Allow-Origin"), "");
    // the other way round: a token minted for the hosted origin is refused without it, and a local one is refused with it
    assert.equal(statusOf(await viaToken(s, hosted.token)), 401);
    assert.equal(statusOf(await stateAs(s, `tgctl=${hosted.token}`)), 401);
    const local = await remember(s);
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, `${HOSTED}${CTL}X-Tinkerglass-Control-Token: ${local.token}\r\n`)), 401);
    assert.equal(statusOf(await viaToken(s, local.token)), 200);
    // forgetting itself is the hosted app's logout
    assert.equal(statusOf(await post(s.http, "/control/api/logout", "", ADDRESS, auth)), 200);
    assert.equal(statusOf(await get(s.http, "/control/api/state", ADDRESS, auth)), 401);
    assert.equal(statusOf(await viaToken(s, local.token)), 200, "and only itself");
  } finally { await stopServer(s); }
});

test("remembered browser: sixteen are kept, the least recently used makes room, and a full disk or a missing folder leaves a plain session", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const all: string[] = [];
    for (let i = 0; i < contract.network.control_devices_max + 1; i++) all.push((await remember(s)).token);
    assert.equal(deviceRows(s).length, contract.network.control_devices_max);
    assert.equal(statusOf(await viaToken(s, all[0])), 401, "the oldest went");
    assert.equal(statusOf(await viaToken(s, all[all.length - 1])), 200);
    rmSync(s.data, { recursive: true });
    const login = await post(s.http, "/control/api/login", "pin=0000&remember=1&token=1", ADDRESS, CTL);
    assert.equal(statusOf(login), 200);
    assert.equal(jsonOf(login).remembered, false, "told that it is not remembered");
    assert.match(String(jsonOf(login).token), /^[0-9a-f]{32}$/);
    assert.equal(statusOf(await viaToken(s, String(jsonOf(login).token))), 200);
  } finally { await stopServer(s); }
});

test("remembered browser: LRU order still works while the clock is unset", async () => {
  const clockDir = mkdtempSync(join(TMP, "clock-lru-"));
  const wallFile = join(clockDir, "wall");
  writeFileSync(wallFile, "1000000000\n");
  const s = await startServer({ menu: MENU, env: { TG_PORTAL_WALL_FILE: wallFile } });
  try {
    const all: string[] = [];
    for (let i = 0; i < contract.network.control_devices_max; i++) all.push((await remember(s)).token);
    assert.equal(statusOf(await viaToken(s, all[0])), 200, "use the oldest record before making room");
    all.push((await remember(s)).token);
    assert.equal(statusOf(await viaToken(s, all[0])), 200, "the recently used record stays");
    assert.equal(statusOf(await viaToken(s, all[1])), 401, "the least recently used record makes room");
    assert.equal(deviceRows(s).length, contract.network.control_devices_max);
  } finally { await stopServer(s); }
});

test("remembered browser: with the clock trusted the oldest timestamp makes room, whatever the list order", async () => {
  const s = await startServer({ menu: MENU });
  try {
    const all: string[] = [];
    for (let i = 0; i < contract.network.control_devices_max; i++) all.push((await remember(s)).token);
    const rows = deviceRows(s);
    const now = Math.floor(Date.now() / 1000);
    rows.forEach((r, i) => { r[5] = String(now - 100 - (i === 5 ? 5000 : i)); });
    writeRows(s, rows);
    all.push((await remember(s)).token);
    assert.equal(statusOf(await viaToken(s, all[5])), 401, "the oldest by time went");
    assert.equal(statusOf(await viaToken(s, all[0])), 200);
    assert.equal(deviceRows(s).length, contract.network.control_devices_max);
  } finally { await stopServer(s); }
});

test("cookies: an old cookie scoped to /control does not hide the new one, and two goggles that share a name keep their own", async () => {
  const s = await startServer({ menu: MENU, id: "ab12" });
  const other = await startServer({ menu: MENU, id: "cd34" });
  try {
    const login = await post(s.http, "/control/api/login", "pin=0000&remember=1", ADDRESS, CTL);
    assert.match(headerOf(login, "Set-Cookie"), /^tgctl-ab12=[0-9a-f]{48}; HttpOnly; SameSite=Strict; Path=\/; Max-Age=\d+$/);
    assert.match(bodyOf(login), /"remembered":true/);
    assert.match(login, /Set-Cookie: tgctl=; HttpOnly; SameSite=Strict; Path=\/control; Max-Age=0/, "the 0.5.8 cookie is put away");
    const cookie = cookieOf(login);
    assert.equal(statusOf(await stateAs(s, cookie)), 200);
    assert.equal(statusOf(await stateAs(other, cookie)), 401, "the other goggles do not know it");
    const stale = `tgctl-ab12=${"1".repeat(48)}; ${cookie}`;
    assert.equal(statusOf(await stateAs(s, stale)), 200, "the first cookie of the name is not the only one tried");
    const legacy = `tgctl=${"2".repeat(32)}; ${cookie}`;
    assert.equal(statusOf(await stateAs(s, legacy)), 200);
  } finally { await stopServer(s); await stopServer(other); }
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
    assert.deepEqual(state.apps.map((a) => a.id), ["core.settings.0", "demo.0", "action.0", "quoted.0"]);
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
    const net = cfg.mods.find((m: { id: string }) => m.id === networkMod.id);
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
  // runs a program; only control.c has the bounded launch/reload request files and input writes, devices.c the remembered browsers' file
  const toText = (fs: string[]) => fs.map((f) => readFileSync(f, "utf8")).join("\n");
  const core = toText(SOURCES.filter((f) => !/\/(control|gui|devices)\.c$/.test(f)));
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
