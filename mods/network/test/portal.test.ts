// The captive portal (mods/network/portal): the policy table, DNS on loopback, HTTP answers, the
// registration reader and /release. Built for the host with -DTG_PORTAL_HOST_TEST.
import assert from "node:assert/strict";
import { execFileSync, spawn, type ChildProcess } from "node:child_process";
import { createServer, connect } from "node:net";
import { createSocket } from "node:dgram";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { setTimeout as sleep } from "node:timers/promises";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";
import { device } from "../../../host/core/src/contract.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const MOD = resolve(HERE, "..");
const SDK = resolve(HERE, "../../../device/sdk");
const TMP = tmpDir("portal-");
const BIN = join(TMP, "portal_driver");
const ADDRESS = "127.0.0.1";

const KIND: Record<string, number> = {
  apple: 0, redirect: 1, service: 2, landing: 3, list: 4, services: 5, release: 6, notfound: 7, method: 8,
};

before(() => {
  const flags = ["-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-DTG_PORTAL_HOST_TEST", "-I", SDK, "-I", join(MOD, "portal")];
  execFileSync("cc", [...flags, "-o", BIN, join(MOD, "portal/policy.c"), join(MOD, "portal/dns.c"), join(MOD, "portal/portal.c"), join(HERE, "portal_driver.c")]);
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
  const names: string[] = device.wifi.portal_names;
  assert.equal(names.length, 12);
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

test("policy: the link's own address carries the landing page, the service redirect, the list, /api/services and /release", () => {
  const host = "192.168.4.1";
  assert.equal(decide("GET", host, "", "/", false, 0), KIND.landing);
  assert.equal(decide("GET", `${host}:80`, "", "/", false, 0), KIND.landing);
  assert.equal(decide("GET", host, "", "/", false, 1), KIND.service);
  assert.equal(decide("GET", host, "", "/", false, 2), KIND.list);
  assert.equal(decide("GET", host, "", "/api/services", false, 0), KIND.services);
  assert.equal(decide("GET", host, "", "/api/services?x=1", false, 0), KIND.services);
  assert.equal(decide("GET", host, "", "/release", false, 0), KIND.release);
  assert.equal(decide("GET", host, "", "/other", false, 0), KIND.notfound);
  for (const method of ["POST", "PUT", "HEAD", "DELETE"]) assert.equal(decide(method, host, "", "/", false, 0), KIND.method, method);
});

// ---- a running portal on loopback -----------------------------------------------------------

interface Server { child: ChildProcess; http: number; dns: number; run: string }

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

async function startServer(): Promise<Server> {
  const run = mkdtempSync(join(TMP, "run-"));
  const http = await freePort("tcp");
  const dnsPort = await freePort("udp");
  const child = spawn(BIN, ["serve", ADDRESS, String(http), String(dnsPort), run, "/", "1"], { stdio: ["ignore", "ignore", "pipe"] });
  let err = "";
  child.stderr!.on("data", (d) => (err += d));
  for (let i = 0; i < 100 && !err.includes("portal: ready"); i++) await sleep(50);
  assert.match(err, /portal: ready/, err);
  return { child, http, dns: dnsPort, run };
}

async function stopServer(s: Server) {
  s.child.kill("SIGTERM");
  await new Promise<void>((ok) => s.child.once("exit", () => ok()));
}

const startTime = (pid: number) => Number(readFileSync(`/proc/${pid}/stat`, "utf8").replace(/^.*\) /, "").split(" ")[19]);

/** A registration file as a mod writes it: the test process is the live writer. */
function register(run: string, id: string, title: string, port: number, path: string, pid = process.pid, start = startTime(process.pid)) {
  const dir = join(run, id);
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, "portal"), `pid=${pid}\nstart=${start}\ntitle=${title}\nport=${port}\npath=${path}\n`);
}

/** One raw HTTP request on its own connection; returns the whole reply. */
function request(port: number, text: string): Promise<string> {
  return new Promise((ok, bad) => {
    let out = "";
    const c = connect(port, ADDRESS, () => c.write(text));
    c.on("data", (d) => (out += d));
    c.on("close", () => ok(out));
    c.on("error", bad);
    setTimeout(() => { c.destroy(); ok(out); }, 3000).unref();
  });
}

const get = (port: number, path: string, host = ADDRESS, headers = "") =>
  request(port, `GET ${path} HTTP/1.1\r\nHost: ${host}\r\n${headers}Connection: close\r\n\r\n`);
const statusOf = (reply: string) => Number(reply.split(" ")[1]);
const headerOf = (reply: string, name: string) => reply.match(new RegExp(`^${name}: (.*)$`, "mi"))?.[1] ?? "";
const bodyOf = (reply: string) => reply.slice(reply.indexOf("\r\n\r\n") + 4);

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

test("HTTP: the landing page with nothing registered; /api/services says so", async () => {
  rmSync(srv.run, { recursive: true, force: true });
  mkdirSync(srv.run, { recursive: true });
  const r = await get(srv.http, "/", ADDRESS);
  assert.equal(statusOf(r), 200);
  assert.match(bodyOf(r), /Nothing is on yet/);
  assert.match(headerOf(r, "Cache-Control"), /no-store/);
  const api = await get(srv.http, "/api/services", ADDRESS, "Origin: https://x.example\r\n");
  assert.equal(statusOf(api), 200);
  assert.equal(headerOf(api, "Access-Control-Allow-Origin"), "https://x.example");
  assert.deepEqual(JSON.parse(bodyOf(api)), { name: "tinkerglass", address: ADDRESS, mode: "ap", services: [] });
});

test("HTTP: one live registration redirects / to it; a dead writer, a bad port and a bad path are ignored", async () => {
  rmSync(srv.run, { recursive: true, force: true });
  mkdirSync(srv.run, { recursive: true });
  register(srv.run, "screencast", "Screen Cast", 47802, "/");
  let r = await get(srv.http, "/", ADDRESS);
  assert.equal(statusOf(r), 302);
  assert.equal(headerOf(r, "Location"), `http://${ADDRESS}:47802/`);
  // a writer that is gone
  register(srv.run, "pcdisplay", "PC Display", 47803, "/", 999999, 1234567);
  // values out of range
  register(srv.run, "bad-port", "Bad", 70000, "/");
  register(srv.run, "bad-path", "Bad", 47804, "nope");
  register(srv.run, "bad-title", 'Bad "quoted"', 47805, "/");
  register(srv.run, "bad-path-char", "Bad", 47806, '/"><script>');
  r = await get(srv.http, "/", ADDRESS);
  assert.equal(headerOf(r, "Location"), `http://${ADDRESS}:47802/`, "only the good registration counts");
  const api = JSON.parse(bodyOf(await get(srv.http, "/api/services", ADDRESS)));
  assert.deepEqual(api.services, [{ id: "screencast", title: "Screen Cast", port: 47802, path: "/" }]);
});

test("HTTP: several registrations list their links; a foreign Host and a non-GET redirect or refuse", async () => {
  rmSync(srv.run, { recursive: true, force: true });
  mkdirSync(srv.run, { recursive: true });
  register(srv.run, "screencast", "Screen Cast", 47802, "/");
  register(srv.run, "pcdisplay", "PC Display", 47803, "/panel");
  const r = await get(srv.http, "/", ADDRESS);
  assert.equal(statusOf(r), 200);
  assert.match(bodyOf(r), /Screen Cast/);
  assert.match(bodyOf(r), /PC Display/);
  assert.match(bodyOf(r), new RegExp(`http://${ADDRESS}:47803/panel`));

  const probe = await get(srv.http, "/", "connectivitycheck.gstatic.com");
  assert.equal(statusOf(probe), 302);
  assert.equal(headerOf(probe, "Location"), `http://${ADDRESS}/`);
  const post = await request(srv.http, `POST / HTTP/1.1\r\nHost: ${ADDRESS}\r\nConnection: close\r\n\r\n`);
  assert.equal(statusOf(post), 405);
  assert.equal(statusOf(await get(srv.http, "/nope")), 404);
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
