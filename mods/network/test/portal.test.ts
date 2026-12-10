// The captive portal (mods/network/portal): the policy table, DNS on loopback, HTTP answers, the
// registration reader and /release. Built for the host with -DTG_PORTAL_HOST_TEST.
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync, type ChildProcess } from "node:child_process";
import { createServer, connect } from "node:net";
import { createSocket } from "node:dgram";
import { mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, symlinkSync, writeFileSync } from "node:fs";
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

const REAL = join(TMP, "network_portal");
const SOURCES = ["policy.c", "dns.c", "portal.c"].map((f) => join(MOD, "portal", f));
let sanitized = false;

before(() => {
  const flags = ["-g", "-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", SDK, "-I", join(MOD, "portal")];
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

interface Server { child: ChildProcess; http: number; dns: number; run: string; err: () => string }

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
  return { child, http, dns: dnsPort, run, err: () => err };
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
  writeFileSync(join(dir, "portal"), `pid=${pid}\nstart=${start}\ntitle=${title}\nport=${port}\npath=${path}\n`);
}

/** One raw HTTP request on its own connection; returns the whole reply. */
function request(port: number, text: string, from?: string): Promise<string> {
  return new Promise((ok, bad) => {
    let out = "";
    const c = connect({ port, host: ADDRESS, localAddress: from }, () => c.write(text));
    c.on("data", (d) => (out += d));
    c.on("close", () => ok(out));
    c.on("error", bad);
    setTimeout(() => { c.destroy(); ok(out); }, 3000).unref();
  });
}

const get = (port: number, path: string, host = ADDRESS, headers = "", from?: string) =>
  request(port, `GET ${path} HTTP/1.1\r\nHost: ${host}\r\n${headers}Connection: close\r\n\r\n`, from);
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
    // rows 3 to 5: / on the address by the number of live registrations
    [A, "", "/", false, 1, KIND.service],
    [`${A}:80`, "", "/?x=1", false, 1, KIND.service],
    [A, "", "/", false, 0, KIND.landing],
    [A, "", "/", false, 2, KIND.list],
    [A, "", "/", false, 8, KIND.list],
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
  const names: string[] = device.wifi.portal_names;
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
  const limit = device.network.portal_dns_per_s;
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
  const ninth = await request(srv.http, `GET /nope HTTP/1.1\r\nHost: ${ADDRESS}\r\n\r\n`);
  assert.equal(ninth, "", "the table is full: no answer");
  await Promise.all([...stalled, ...more].map((h) => h.closed));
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
    ["landing 200", (o) => get(srv.http, "/", ADDRESS, `Origin: ${o}\r\n`)],
    ["/api/services 200", (o) => get(srv.http, "/api/services", ADDRESS, `Origin: ${o}\r\n`)],
    ["404", (o) => get(srv.http, "/nope", ADDRESS, `Origin: ${o}\r\n`)],
    ["302 for a probe", (o) => get(srv.http, "/generate_204", "connectivitycheck.gstatic.com", `Origin: ${o}\r\n`)],
    ["204 release", (o) => get(srv.http, "/release", ADDRESS, `Origin: ${o}\r\n`)],
    ["405", (o) => request(srv.http, `POST / HTTP/1.1\r\nHost: ${ADDRESS}\r\nOrigin: ${o}\r\n\r\n`)],
  ];
  const wanted = ["https://x.example", "https://phone.local:8443", "http://localhost:5173", "http://localhost", "http://127.0.0.1:3000"];
  const refused = ["http://evil.example", "http://localhost.evil.example", "http://127.0.0.1.evil.example", "http://localhost:80a", "http://localhost:123456",
    "null", "https://", "https://bad host", "https://a\"b", "ftp://x", "http://192.168.4.1:47802"];
  for (const [name, ask] of answers) {
    for (const o of wanted) assert.equal(headerOf(await ask(o), "Access-Control-Allow-Origin"), o, `${name}: ${o}`);
    for (const o of refused) assert.equal(headerOf(await ask(o), "Access-Control-Allow-Origin"), "", `${name}: ${o}`);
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
    const max: number = device.network.portal_released_max;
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
    assert.deepEqual(await services(), []);
    register(s.run, "zeta", "Zeta", 47810, "/z");
    register(s.run, "alpha", "Alpha", 47811, "/a?x=1");
    assert.deepEqual((await services()).map((x) => x.id), ["alpha", "zeta"]);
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
    assert.deepEqual((await services()).map((x) => x.id), ["alpha", "zeta"]);
    assert.ok(Date.now() - t0 < 1000, "a FIFO in the run root does not block the portal");
    const page = await get(s.http, "/");
    assert.equal(statusOf(page), 200);
    assert.ok(bodyOf(page).indexOf("Alpha") < bodyOf(page).indexOf("Zeta"));
  } finally { await stopServer(s); }
});

test("registrations: more than eight are cut at eight and the answer is still valid JSON", async () => {
  const s = await startServer();
  try {
    for (let i = 0; i < 12; i++) register(s.run, `mod${String(i).padStart(2, "0")}`, `Service ${i}`, 47900 + i, "/");
    const api = JSON.parse(bodyOf(await get(s.http, "/api/services")));
    assert.equal(api.services.length, 8);
    assert.equal(statusOf(await get(s.http, "/")), 200);
  } finally { await stopServer(s); }
});

test("the portal writes no file: the run root is the same after a session of every kind of request", async () => {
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
    for (const p of ["/", "/api/services", "/release", "/nope"]) await get(s.http, p);
    await get(s.http, "/", "evil.example");
    await request(s.http, "POST / HTTP/1.1\r\nHost: x\r\n\r\n");
    await dns(s.dns, query("captive.apple.com", 1));
    assert.equal(snapshot(), before);
    assert.equal(readdirSync(TMP).sort().join(","), tmpBefore, "nothing created beside it either");
  } finally { await stopServer(s); }
  // and by reading: the sources open nothing for writing, remove nothing, signal nothing, and run no program
  const text = SOURCES.map((f) => readFileSync(f, "utf8")).join("\n");
  assert.doesNotMatch(text, /O_WRONLY|O_RDWR|O_CREAT|O_TRUNC|O_APPEND|\bfopen\b|\bcreat\s*\(|\bunlink|\brename\s*\(|\bmkdir|\btruncate|\bchmod|\bchown|\bsyslog|\bsystem\s*\(|\bexec[lv]|\bpopen|\bkill\s*\(|\bkillpg|\bsetuid|\bsetgid/);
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
  writeFileSync(conf, lines.join("\n") + "\n");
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
    register(run, "screencast", "Screen Cast", 47802, "/");
    const r = await get(http, "/");
    assert.equal(statusOf(r), 302);
    assert.equal(headerOf(r, "Location"), `http://127.0.0.1:47802/`);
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
    assert.equal(statusOf(await get(http, "/")), 200);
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
