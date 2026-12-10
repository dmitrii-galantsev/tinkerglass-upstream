// The card's /api/services reader against the JSON the portal's C really emits: the portal's host-test
// driver serves on loopback, a registration is written as a mod writes it, and lan.ts parses the answer.
// The portal's port 80 is redirected to its loopback port by the page's fetch, nothing else is faked.
import assert from "node:assert/strict";
import { execFileSync, spawn, type ChildProcess } from "node:child_process";
import { createServer } from "node:net";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { setTimeout as sleep } from "node:timers/promises";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { device } from "#core/contract.ts";
import { probe, probeCast, BRIDGE_PORT, type LocalRequestInit } from "#web/lan.ts";
import { linuxC } from "../../testing.ts";
import { tmpDir } from "../../leftovers.ts";
import { startViewerServer } from "../../../mods/screencast/test/viewer_server.ts";

const { after, before, test } = linuxC;

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "../../..");
const MOD = join(ROOT, "mods/network");
const TMP = tmpDir("seam-portal-");
const BIN = join(TMP, "portal_driver");
const LOOP = "127.0.0.1";
const ORIGIN = "https://tinkerglass.example";

before(() => {
  const flags = ["-g", "-O1", "-Wall", "-Wextra", "-Werror", "-std=gnu11", "-I", join(ROOT, "device/sdk"), "-I", join(MOD, "portal")];
  execFileSync("cc", [...flags, "-DTG_PORTAL_HOST_TEST", "-o", BIN, ...["policy.c", "dns.c", "portal.c"].map((f) => join(MOD, "portal", f)),
    join(MOD, "test/portal_driver.c")]);
});
after(() => rmSync(TMP, { recursive: true, force: true }));

const freeTcp = () => new Promise<number>((ok) => {
  const s = createServer();
  s.listen(0, LOOP, () => { const p = (s.address() as { port: number }).port; s.close(() => ok(p)); });
});

const startTime = (pid: number) => Number(readFileSync(`/proc/${pid}/stat`, "utf8").replace(/^.*\) /, "").split(" ")[19]);

/** A registration as a mod writes it (the portal's reader: pid and start of a live writer, title, port, path). */
function register(run: string, id: string, title: string, port: number, path: string) {
  mkdirSync(join(run, id), { recursive: true });
  writeFileSync(join(run, id, device.files.portal_entry), `pid=${process.pid}\nstart=${startTime(process.pid)}\ntitle=${title}\nport=${port}\npath=${path}\n`);
}

async function startPortal(): Promise<{ child: ChildProcess; http: number; run: string; err: () => string }> {
  const run = mkdtempSync(join(TMP, "run-"));
  const http = await freeTcp();
  const dns = await freeTcp();
  const child = spawn(BIN, ["serve", LOOP, String(http), String(dns), run, "/", "1"], { stdio: ["ignore", "ignore", "pipe"] });
  let err = "";
  child.stderr!.on("data", (d) => (err += d));
  for (let i = 0; i < 100 && !err.includes("portal: ready"); i++) await sleep(50);
  assert.match(err, /portal: ready/, err);
  return { child, http, run, err: () => err };
}

async function stopPortal(p: { child: ChildProcess }) {
  const exited = new Promise<number | null>((ok) => p.child.once("exit", (c) => ok(c)));
  p.child.kill("SIGTERM");
  await exited;
}

interface Seen { url: string; origin?: string; allow?: string | null }

/** The page's fetch from an https origin: `http://<address>/...` (port 80) goes to the portal, `:<port>` to `map[port]`. */
function pageFetch(portal: number, map: Record<number, string>, seen: Seen[]): typeof fetch {
  return (async (input: string | URL | Request, init?: LocalRequestInit) => {
    const u = new URL(String(input));
    const target = u.port === "" || u.port === "80" ? `http://${LOOP}:${portal}${u.pathname}${u.search}` : `${map[Number(u.port)]}${u.pathname}${u.search}`;
    const r = await fetch(target, { ...init, headers: { ...init?.headers as Record<string, string>, Origin: ORIGIN } });
    seen.push({ url: String(input), origin: ORIGIN, allow: r.headers.get("access-control-allow-origin") });
    return r;
  }) as typeof fetch;
}

test("probe parses what the portal emits: name, mode, the registered Screen Cast, and CORS for an https page", async () => {
  const p = await startPortal();
  try {
    register(p.run, "screencast", "Screen Cast", 47802, "/");
    const seen: Seen[] = [];
    const lan = await probe("192.168.4.1", { fetch: pageFetch(p.http, {}, seen), timeoutMs: 3000 });
    assert.ok(lan, p.err());
    assert.equal(lan.services.name, "tinkerglass");
    assert.equal(lan.services.mode, "ap");
    assert.deepEqual(lan.cast, { id: "screencast", title: "Screen Cast", port: 47802, path: "/" });
    assert.deepEqual(seen.map((s) => s.allow), [ORIGIN], "the answer names the https origin, or a browser refuses it");
  } finally { await stopPortal(p); }
});

test("probe with nothing registered finds the portal but no cast; a registration of another mod is not Screen Cast", async () => {
  const p = await startPortal();
  try {
    const none = await probe("192.168.4.1", { fetch: pageFetch(p.http, {}, []), timeoutMs: 3000 });
    assert.ok(none && none.services.services.length === 0 && none.cast === null);
    register(p.run, "pcdisplay", "PC Display", 47803, "/");
    const other = await probe("192.168.4.1", { fetch: pageFetch(p.http, {}, []), timeoutMs: 3000 });
    assert.deepEqual(other?.services.services.map((s) => s.id), ["pcdisplay"]);
    assert.equal(other?.cast, null);
  } finally { await stopPortal(p); }
});

test("probeCast takes the bridge's port from the portal's list, and asks the bridge there", async () => {
  const p = await startPortal();
  const bridge = await startViewerServer({ w: 1920, h: 1080 });
  try {
    const port = 47810;
    assert.notEqual(port, BRIDGE_PORT);
    register(p.run, "screencast", "Screen Cast", port, "/");
    const seen: Seen[] = [];
    const found = await probeCast("192.168.4.1", { fetch: pageFetch(p.http, { [port]: bridge.url }, seen), timeoutMs: 3000 });
    assert.ok(found, p.err());
    assert.equal(found.base, `http://192.168.4.1:${port}`);
    assert.equal(found.cast.port, port);
    assert.equal(found.state, "live");
    assert.deepEqual(seen.map((s) => new URL(s.url).pathname), ["/api/services", "/api/cast"]);
  } finally { await stopPortal(p); await bridge.close(); }
});
