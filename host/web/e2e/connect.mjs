// The connect page against a host-run Network portal, in a real browser: Chromium for the whole flow
// (local network access, remembered sign-in, the embedded viewer, buttons, settings, a portal restart,
// forgetting) and, for the matrix, Firefox and WebKit for what an https page can reach on a private address.
//
// Run it inside a private network namespace so the portal can have port 80 and a private address, and so
// nothing here is reachable from the outside (run.sh in this folder does that):
//   unshare -Urn --map-root-user sh host/web/e2e/run.sh <out dir>
// Needs: cc, node, a Chromium (CHROMIUM=/path), playwright-core (PLAYWRIGHT_CORE=/path/to/node_modules/playwright-core),
// optionally geckodriver + firefox (FIREFOX_BIN) for the Firefox probe and playwright's WebKit.
import { spawn, execFileSync } from "node:child_process";
import { createServer as httpServer, request as httpRequest } from "node:http";
import { createServer as httpsServer } from "node:https";
import { mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync, existsSync } from "node:fs";
import { setTimeout as sleep } from "node:timers/promises";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(HERE, "../../..");
const OUT = resolve(process.argv[2] ?? join(tmpdir(), "connect-e2e"));
const GOGGLES = "10.77.0.1";            // a private address, as the goggles have on a home network
const SITE = "tg.popi.tech";             // the hosted origin the portal allows
const PIN = "0000";
const log = (...a) => console.log(...a);
mkdirSync(OUT, { recursive: true });

const results = [];
const check = (name, ok, detail = "") => { results.push({ name, ok, detail }); log(`${ok ? "PASS" : "FAIL"}  ${name}${detail ? `  (${detail})` : ""}`); };

// ---- the goggles: the portal as the goggles run it, and a stand-in for Screen Cast's viewer -----------------

const net = join(ROOT, "mods-external/network");   // the pinned fork: the first tg dev build checks it out
const bin = join(OUT, "portal_driver");
execFileSync("cc", ["-g", "-O1", "-Wall", "-std=gnu11", "-I", join(ROOT, "device/sdk"), "-I", join(net, "gen"), "-I", join(net, "portal"), "-DTG_PORTAL_HOST_TEST", "-o", bin,
  ...["policy", "dns", "mdns", "portal", "control", "gui", "devices", "sha256"].map((f) => join(net, "portal", `${f}.c`)), join(net, "test/portal_driver.c")]);

const work = mkdtempSync(join(tmpdir(), "goggles-"));
const dirs = { run: join(work, "run"), data: join(work, "data"), input: join(work, "input") };
for (const d of Object.values(dirs)) mkdirSync(d, { recursive: true });
mkdirSync(join(dirs.run, "screencast"), { recursive: true });
mkdirSync(join(dirs.run, "network"), { recursive: true });
writeFileSync(join(work, "network.conf"), `mode=join\ncontrol_pin=${PIN}\n`);
writeFileSync(join(work, "screencast.conf"), "http_port=47802\n");
writeFileSync(join(work, "menu"), "demo.0\t200\tDemo App\tA demo\t\tmods/demo/bin/demo\t\t\t\n");
for (const f of ["event0", "event3"]) writeFileSync(join(dirs.input, f), "");
writeFileSync(join(work, "settings"), ["tinkerglass-settings\t1", "mod\tanalog\tAnalog FPV", "bool\tanalog\tcalm\t0\tCalm weak picture", "live\tanalog\tcalm",
  "int\tanalog\tgrade\t3\tPicture grade\t1|10|1|", "live\tanalog\tgrade", ""].join("\n"));
writeFileSync(join(work, "system.log"), "I DUSS7F  : 1,10,real_soc:81,bat_on_charge:0,len:43\n");
const startTime = (pid) => Number(readFileSync(`/proc/${pid}/stat`, "utf8").replace(/^.*\) /, "").split(" ")[19]);
writeFileSync(join(dirs.run, "network/network.state"), `state=up\nlink=wifi\nmode=join\npid=1\nstart=1\ninterface=wlan0\naddress=${GOGGLES}\nssid=Lab\nband=24\ncountry=US\nportal=80\n`);
const castStatus = (on) => on
  ? `pid=${process.pid}\nstart=${startTime(process.pid)}\nvalue=LAN\ndetail=Live over the network\ntone=green\n`
  : "pid=999999\nstart=1\nvalue=off\ndetail=\ntone=idle\n";
writeFileSync(join(dirs.run, "screencast/status"), castStatus(true));

let portal;
async function startPortal() {
  portal = spawn(bin, ["serve", GOGGLES, "80", "0", dirs.run, "/", "0", join(work, "network.conf"), join(work, "menu"), dirs.input, join(work, "settings"),
    join(work, "system.log"), join(net, "assets/gui.html"), dirs.data], { env: { ...process.env, TG_PORTAL_ID: "ab12" }, stdio: ["ignore", "ignore", "pipe"] });
  let err = "";
  portal.stderr.on("data", (d) => (err += d));
  for (let i = 0; i < 100 && !err.includes("portal: ready"); i++) await sleep(50);
  assert.match(err, /portal: ready/, err);
}
const stopPortal = async () => { const p = portal; p.kill("SIGTERM"); await new Promise((ok) => p.once("exit", ok)); };

// the viewer's page: what Screen Cast serves on its own port, reduced to something a test can see
const viewer = httpServer((req, res) => {
  if (req.url === "/api/cast" || req.url === "/api/ping") { res.writeHead(200, { "content-type": "application/json", "access-control-allow-origin": "*" }); res.end("{}"); return; }
  res.writeHead(200, { "content-type": "text/html" });
  res.end(`<!doctype html><title>viewer</title><body style="margin:0;background:#103;color:#7fd;font:20px sans-serif"><div id=t>viewer ${new Date().getFullYear()}</div><script>parent.postMessage("viewer-hello", "*")</script><canvas id=c width=320 height=180 style="width:100%"></canvas><script>const x=document.getElementById("c").getContext("2d");let n=0;setInterval(()=>{x.fillStyle="hsl("+(n++*7%360)+",60%,40%)";x.fillRect(0,0,320,180);document.getElementById("t").textContent="viewer live frame "+n},100)</script>`);
});
viewer.on("upgrade", (req, socket) => {
  const accept = createHash("sha1").update(`${req.headers["sec-websocket-key"]}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`).digest("base64");
  socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
  setTimeout(() => socket.destroy(), 500);
});
await new Promise((ok) => viewer.listen(47802, GOGGLES, ok));
await startPortal();

// ---- the site: vite's dev server behind a self-signed https on 443, the hosted origin ----------------------------

const key = join(OUT, "site.key"), crt = join(OUT, "site.crt");
if (!existsSync(crt)) execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", crt, "-days", "2", "-subj", `/CN=${SITE}`,
  "-addext", `subjectAltName=DNS:${SITE}`], { stdio: "ignore" });
const vite = spawn(join(ROOT, "node_modules/.bin/vite"), ["--host", "127.0.0.1", "--port", "5199", "--strictPort"], { cwd: join(ROOT, "host/web"), stdio: ["ignore", "pipe", "pipe"], env: { ...process.env, NO_COLOR: "1" } });
let viteLog = "";
vite.stdout.on("data", (d) => (viteLog += d)); vite.stderr.on("data", (d) => (viteLog += d));
for (let i = 0; i < 200 && !/Local:/.test(viteLog); i++) await sleep(100);
assert.match(viteLog, /Local:/, viteLog);
const probePage = `<!doctype html><meta charset=utf-8><title>probe</title><body><script>
const out = {};
const base = "http://${GOGGLES}";
async function run() {
  try { const r = await fetch(base + "/api/services", { targetAddressSpace: "local", cache: "no-store" }); out.fetch = r.status + " " + (await r.json()).name; } catch (e) { out.fetch = "blocked: " + e.name + ": " + e.message; }
  try { const r = await fetch(base + "/api/services", { cache: "no-store" }); out.fetchPlain = r.status; } catch (e) { out.fetchPlain = "blocked: " + e.name; }
  out.iframe = await new Promise((ok) => { const f = document.createElement("iframe"); f.src = base + ":47802/"; addEventListener("message", (e) => { if (e.origin === base + ":47802" && e.source === f.contentWindow && e.data === "viewer-hello") ok("page loaded and ran"); }); setTimeout(() => ok("blocked (nothing ran)"), 4000); document.body.append(f); });
  out.img = await new Promise((ok) => { const i = new Image(); i.onload = () => ok("loaded"); i.onerror = () => ok("blocked"); i.src = base + "/gui/icon-192.png"; setTimeout(() => ok("timeout"), 3000); });
  out.ws = await new Promise((ok) => { try { const w = new WebSocket("ws://${GOGGLES}:47802/x"); w.onerror = () => ok("blocked or refused"); w.onopen = () => ok("open"); setTimeout(() => ok("timeout"), 3000); } catch (e) { ok("blocked: " + e.name); } });
  window.__probe = out;
}
run();
</script>`;
const proxy = httpsServer({ key: readFileSync(key), cert: readFileSync(crt) }, (req, res) => {
  if (req.url === "/__probe.html") { res.writeHead(200, { "content-type": "text/html" }); res.end(probePage); return; }
  const up = httpRequest({ host: "127.0.0.1", port: 5199, path: req.url, method: req.method, headers: { ...req.headers, host: "127.0.0.1:5199" } }, (r) => { res.writeHead(r.statusCode, r.headers); r.pipe(res); });
  up.on("error", () => { res.writeHead(502); res.end(); });
  req.pipe(up);
});
await new Promise((ok) => proxy.listen(443, "127.0.0.1", ok));
const cleanup = async () => {
  vite.kill("SIGTERM"); proxy.close(); viewer.close();
  try { portal.kill("SIGTERM"); } catch { /* gone */ }
  rmSync(work, { recursive: true, force: true });
};
process.on("exit", () => { try { vite.kill("SIGTERM"); portal.kill("SIGTERM"); } catch { /* gone */ } });

// ---- helpers ----------------------------------------------------------------------------------------------------

const pw = await import(process.env.PLAYWRIGHT_CORE ? pathToFileURL(join(process.env.PLAYWRIGHT_CORE, "index.mjs")).href : "playwright-core");
const chromiumArgs = ["--no-sandbox", "--ignore-certificate-errors", `--host-resolver-rules=MAP ${SITE} 127.0.0.1`,
  "--ip-address-space-overrides=127.0.0.1:443=public", "--disable-dev-shm-usage"];
const keysSent = () => readFileSync(join(dirs.input, "event0"), "utf8").length + readFileSync(join(dirs.input, "event3"), "utf8").length;
const deviceFile = () => join(dirs.data, "control_devices");
const url = `https://${SITE}/connect/`;

async function chromium(extra = {}) {
  const browser = await pw.chromium.launch({ executablePath: process.env.CHROMIUM, headless: true, args: chromiumArgs, ...extra });
  return browser;
}
const lnaState = (page) => page.evaluate(async () => {
  const out = {};
  for (const n of ["local-network-access", "local-network"]) { try { out[n] = (await navigator.permissions.query({ name: n })).state; } catch (e) { out[n] = "n/a"; } }
  return out;
});

// ---- Chromium: the whole flow ------------------------------------------------------------------------------------

async function chromiumFlow() {
  const browser = await chromium();
  const version = browser.version();
  log(`chromium ${version}`);
  const ctx = await browser.newContext({ viewport: { width: 1360, height: 1000 }, permissions: ["local-network-access"] });
  const page = await ctx.newPage();
  const consoleErrors = [];
  page.on("console", (m) => { if (m.type() === "error") consoleErrors.push(m.text()); });
  await page.goto(url);
  await page.waitForSelector("text=Connect goggles");
  const lna = await lnaState(page);
  check("chromium: local network access is granted to the hosted origin for this context", lna["local-network"] === "granted", JSON.stringify(lna));

  // first visit: find, PIN once
  await page.fill('input[aria-label="Optional goggles IP address or name"]', GOGGLES);
  await page.getByRole("button", { name: /Find goggles/ }).click();
  await page.waitForSelector(".found .item", { timeout: 15000 }).catch(async (e) => {
    writeFileSync(join(OUT, "find-failed.txt"), (await page.locator("#wifi").innerText()) + "\n" + JSON.stringify(await lnaState(page)));
    await page.screenshot({ path: join(OUT, "find-failed.png") });
    throw e;
  });
  check("chromium: Find goggles discovers the portal on a private address over http from https", true);
  await page.getByRole("button", { name: "Remote", exact: true }).click();
  await page.waitForSelector('input[type="password"]');
  await page.screenshot({ path: join(OUT, "01-pin.png") });
  await page.fill('input[type="password"]', PIN);
  await page.getByRole("button", { name: "Connect", exact: true }).click();
  await page.waitForSelector('[data-testid="goggles-live"] iframe', { timeout: 15000 });
  check("chromium: after the PIN the live panel shows and the viewer is embedded", true);
  check("chromium: the http viewer is sandboxed", await page.locator('[data-testid="goggles-live"] iframe').getAttribute("sandbox") === "allow-scripts allow-same-origin");
  const frame = page.frames().find((f) => f.url().startsWith(`http://${GOGGLES}:47802`));
  await sleep(800);
  const text = frame ? await frame.evaluate(() => document.getElementById("t")?.textContent ?? "") : "";
  check("chromium: the viewer inside the iframe loaded and is running", /viewer live frame/.test(text), text);
  await page.screenshot({ path: join(OUT, "02-live.png") });

  // controls: a key, a setting, the remembered token
  const before = keysSent();
  await page.getByRole("button", { name: "OK", exact: true }).first().click();
  await sleep(600);
  check("chromium: the OK button reaches the goggles' input device", keysSent() > before, `${keysSent() - before} bytes`);
  const stored = await page.evaluate(() => localStorage.getItem("tg.goggles.tokens") ?? "");
  const entry = JSON.parse(stored || "[]")[0];
  check("chromium: the token (not the PIN) is kept in local storage under the goggles id", entry?.key === "ab12" && /^[0-9a-f]{48}$/.test(entry.token) && !stored.includes(PIN), `${entry?.key} ${entry?.token?.slice(0, 6)}...`);
  const rows = readFileSync(deviceFile(), "utf8").trim().split("\n").slice(1);
  const store = readFileSync(deviceFile(), "utf8");
  check("chromium: nothing in the goggles' store is derived from the PIN: a generation, no fingerprint, no key file",
    /^tinkerglass-devices\t3\t1\t/.test(store) && store.trim().split("\n")[1].split("\t")[2] === "1" && !store.includes(PIN) && !readdirSync(dirs.data).some((n) => /key/.test(n)));
  check("chromium: the goggles keep only a hash and a label for it", rows.length === 1 && !readFileSync(deviceFile(), "utf8").includes(entry.token) && /Chrome on Linux/.test(rows[0]), rows[0]?.split("\t").slice(0, 2).map((x) => x.slice(0, 10)).join(" "));

  // a visit later: no PIN
  await page.reload();
  await page.waitForSelector('[data-testid="goggles-live"] iframe', { timeout: 20000 });
  check("chromium: a reload signs in again with no PIN", (await page.locator('input[type="password"]').count()) === 0);
  await page.screenshot({ path: join(OUT, "03-resumed.png") });

  // the portal restarts (a UI reload, a reboot): a PIN session would be gone, the remembered browser is not
  await stopPortal();
  await startPortal();
  await page.reload();
  await page.waitForSelector('[data-testid="goggles-live"] iframe', { timeout: 20000 });
  check("chromium: after a portal restart the same browser is still signed in, no PIN", (await page.locator('input[type="password"]').count()) === 0);

  // disconnect and open the same goggles again from the list: the token is still good, no PIN
  await page.getByRole("button", { name: "Disconnect" }).click();
  await page.getByRole("button", { name: /Search again|Find goggles/ }).click();
  await page.waitForSelector(".found .item", { timeout: 15000 });
  await page.getByRole("button", { name: "Remote", exact: true }).click();
  await page.waitForSelector('[data-testid="goggles-live"] iframe', { timeout: 15000 });
  check("chromium: Disconnect keeps the token; Remote on the same goggles opens it with no PIN", (await page.locator('input[type="password"]').count()) === 0);

  // the /screen page uses the same remembered token: no PIN typed
  const screen = await ctx.newPage();
  await screen.goto(`https://${SITE}/screen/`);
  await screen.fill('input[placeholder="192.168.4.1 or tinkerglass.local"]', GOGGLES);
  await screen.getByRole("button", { name: /Connect over network/ }).click();
  await screen.waitForSelector("text=Connected", { timeout: 15000 });
  await screen.screenshot({ path: join(OUT, "08-screen-page.png") });
  check("chromium: the /screen page connects with the remembered token, no PIN typed", true);
  await screen.close();

  // another browser context (a second browser) needs the PIN once, with its own token
  const ctx2 = await browser.newContext({ viewport: { width: 1360, height: 900 }, permissions: ["local-network-access"] });
  const page2 = await ctx2.newPage();
  await page2.goto(url);
  await page2.waitForSelector("text=Connect goggles");
  await page2.fill('input[aria-label="Optional goggles IP address or name"]', GOGGLES);
  await page2.getByRole("button", { name: /Find goggles/ }).click();
  await page2.waitForSelector(".found .item", { timeout: 15000 });
  await page2.getByRole("button", { name: "Remote", exact: true }).click();
  await page2.fill('input[type="password"]', "9999");
  await page2.getByRole("button", { name: "Connect", exact: true }).click();
  await page2.waitForSelector("text=Not accepted", { timeout: 8000 });
  check("chromium: a wrong PIN is refused with the portal's generic answer", true);
  await page2.fill('input[type="password"]', PIN);
  await page2.getByRole("button", { name: "Connect", exact: true }).click();
  await page2.waitForSelector('[data-testid="goggles-live"] iframe', { timeout: 15000 });
  const devices = readFileSync(deviceFile(), "utf8").trim().split("\n").slice(1).length;
  check("chromium: a second browser gets its own remembered token", devices === 2, `${devices} on the goggles`);
  await ctx2.close();

  // the owner forgets everything on the goggles: the open page notices within a poll
  rmSync(deviceFile());
  await page.waitForSelector("text=Signed out", { timeout: 15000 });
  check("chromium: forgetting the browser on the goggles signs the open page out at its next poll", true);
  await page.screenshot({ path: join(OUT, "04-signed-out.png") });
  check("chromium: the stale token is dropped from local storage", !(await page.evaluate(() => localStorage.getItem("tg.goggles.tokens") ?? "")).includes('"ab12"'));

  // screen cast off: the panel offers to start it
  writeFileSync(join(dirs.run, "screencast/status"), castStatus(false));
  await page.fill('input[type="password"]', PIN);
  await page.getByRole("button", { name: "Connect", exact: true }).click();
  await page.waitForSelector("text=Screen Cast is off", { timeout: 15000 });
  await page.screenshot({ path: join(OUT, "05-cast-off.png") });
  check("chromium: with Screen Cast off the panel offers Start Screen Cast", (await page.getByRole("button", { name: /Start Screen Cast/ }).count()) === 1);
  writeFileSync(join(dirs.run, "screencast/status"), castStatus(true));

  // the Forget button: the goggles forget it, the next visit asks for the PIN
  await page.getByRole("button", { name: /^Forget$/ }).click();
  await page.waitForSelector("text=Enter the PIN to connect again", { timeout: 8000 });
  const left = existsSync(deviceFile()) ? readFileSync(deviceFile(), "utf8").trim().split("\n").slice(1).length : 0;
  check("chromium: Forget signs out and the goggles drop the token", left === 0, `${left} left`);

  // local network access denied: a clear message, nothing else breaks
  const ctx3 = await browser.newContext();
  const page3 = await ctx3.newPage();
  await page3.goto(url);
  await page3.waitForSelector("text=Connect goggles");
  await page3.fill('input[aria-label="Optional goggles IP address or name"]', GOGGLES);
  await page3.getByRole("button", { name: /Find goggles/ }).click();
  await page3.waitForSelector("text=Local network access is blocked", { timeout: 10000 });
  await page3.screenshot({ path: join(OUT, "06-denied.png") });
  check("chromium: with local network access denied the page says so", true);
  await ctx3.close();

  const bad = consoleErrors.filter((e) => !/Failed to load resource|favicon|ERR_/.test(e));
  check("chromium: no unexpected console errors", bad.length === 0, bad.slice(0, 2).join(" | "));
  await browser.close();
}

// ---- the matrix: what an https page may reach on a private address --------------------------------------------

async function probeChromium(grant) {
  const browser = await chromium();
  const ctx = await browser.newContext({ permissions: grant ? ["local-network-access"] : [] });
  const page = await ctx.newPage();
  await page.goto(`https://${SITE}/__probe.html`);
  await page.waitForFunction("window.__probe && window.__probe.ws", null, { timeout: 30000 });
  const out = await page.evaluate(() => window.__probe);
  await browser.close();
  return { engine: `chromium ${browser.version()}`, ...out };
}

async function probeWebkit() {
  if (!pw.webkit) return null;
  try {
    const browser = await pw.webkit.launch({ headless: true });
    const ctx = await browser.newContext({ ignoreHTTPSErrors: true });
    const page = await ctx.newPage();
    await page.goto(`https://${SITE}/__probe.html`);
    await page.waitForFunction("window.__probe && window.__probe.ws", null, { timeout: 30000 });
    const out = await page.evaluate(() => window.__probe);
    const v = browser.version();
    await browser.close();
    return { engine: `webkit ${v}`, ...out };
  } catch (e) { return { engine: "webkit", error: String(e).slice(0, 200) }; }
}

async function probePwFirefox(prefs = {}, label = "") {
  try {
    const browser = await pw.firefox.launch({ headless: true, firefoxUserPrefs: { "network.dns.localDomains": SITE, ...prefs } });
    const ctx = await browser.newContext({ ignoreHTTPSErrors: true });
    const page = await ctx.newPage();
    await page.goto(`https://${SITE}/__probe.html`);
    await page.waitForFunction("window.__probe && window.__probe.ws", null, { timeout: 30000 });
    const out = await page.evaluate(() => window.__probe);
    const lna = await page.evaluate(async () => { try { return (await navigator.permissions.query({ name: "local-network" })).state; } catch (e) { return "n/a"; } });
    const v = browser.version();
    await browser.close();
    return { engine: `playwright firefox ${v}${label}`, lnaPermission: lna, ...out };
  } catch (e) { return { engine: `playwright firefox${label}`, error: String(e).slice(0, 300) }; }
}

// Firefox through geckodriver (WebDriver classic), so the stock Firefox is what is measured
async function probeFirefox(prefs = {}) {
  const gd = process.env.GECKODRIVER;
  if (!gd) return null;
  const port = 4444 + Math.floor(Math.random() * 500);
  const drv = spawn(gd, ["--port", String(port)], { stdio: "ignore" });
  await sleep(1500);
  const api = async (method, path, body) => {
    const r = await fetch(`http://127.0.0.1:${port}${path}`, { method, headers: { "content-type": "application/json" }, body: body ? JSON.stringify(body) : undefined });
    const j = await r.json();
    if (j.value?.error) throw new Error(`${j.value.error}: ${j.value.message}`);
    return j.value;
  };
  try {
    const s = await api("POST", "/session", { capabilities: { alwaysMatch: { browserName: "firefox", acceptInsecureCerts: true,
      "moz:firefoxOptions": { binary: process.env.FIREFOX_BIN, args: ["-headless"], prefs: { "network.dns.localDomains": SITE, ...prefs } } } } });
    const id = s.sessionId;
    const version = s.capabilities.browserVersion;
    await api("POST", `/session/${id}/url`, { url: `https://${SITE}/__probe.html` });
    let out = null;
    for (let i = 0; i < 60 && !out; i++) {
      await sleep(500);
      out = await api("POST", `/session/${id}/execute/sync`, { script: "return window.__probe && window.__probe.ws ? window.__probe : null", args: [] });
    }
    await api("DELETE", `/session/${id}`);
    return { engine: `firefox ${version}`, ...out };
  } catch (e) { return { engine: "firefox", error: String(e).slice(0, 300) }; } finally { drv.kill("SIGTERM"); }
}

// the goggles' own page (/gui), opened on the goggles' address as a phone or a PC browser does
async function guiFlow() {
  const browser = await chromium();
  const ctx = await browser.newContext({ viewport: { width: 520, height: 900 } });
  const page = await ctx.newPage();
  const gui = `http://${GOGGLES}/gui`;
  await page.goto(gui);
  await page.waitForSelector("#pin");
  check("gui: the unlock box offers Remember, ticked", await page.locator("#remember").isChecked());
  await page.fill("#pin", PIN);
  await page.click("#loginbtn");
  await page.waitForSelector("#app:not(.hidden)", { timeout: 10000 });
  await page.screenshot({ path: join(OUT, "09-gui.png") });
  check("gui: the http viewer is sandboxed", await page.locator("#view-live iframe").getAttribute("sandbox") === "allow-scripts allow-same-origin");
  const cookies = await ctx.cookies();
  const c = cookies.find((x) => /^tgctl/.test(x.name));
  check("gui: the cookie is a 30-day one for the whole site", !!c && c.path === "/" && c.httpOnly && c.sameSite === "Strict" && c.value.length === 48 && c.expires - Date.now() / 1000 > 29 * 86400, JSON.stringify({ name: c?.name, path: c?.path, len: c?.value.length }));
  await page.reload();
  await page.waitForSelector("#app:not(.hidden)", { timeout: 10000 });
  check("gui: a reload needs no PIN", await page.locator("#login.hidden").count() === 1);
  await stopPortal();
  await startPortal();
  await page.reload();
  await page.waitForSelector("#app:not(.hidden)", { timeout: 10000 });
  check("gui: a portal restart (a UI reload on the goggles) needs no PIN", await page.locator("#login.hidden").count() === 1);
  await page.click('nav.tabs button[data-tab="info"]');
  await page.waitForSelector("text=Remembered browsers");
  await page.waitForSelector("text=this one");
  await page.screenshot({ path: join(OUT, "10-gui-info.png") });
  check("gui: the Info tab lists this browser by name", /Chrome on Linux, this one/.test(await page.locator("#view-info").innerText()));
  page.once("dialog", (d) => d.accept());
  await page.getByRole("button", { name: "Forget all" }).click();
  await page.waitForSelector("#login:not(.hidden)", { timeout: 8000 });
  check("gui: Forget all signs this browser out and the goggles drop every token", !existsSync(deviceFile()) || readFileSync(deviceFile(), "utf8").trim().split("\n").length === 1);
  // without Remember: a plain session, still no PIN across a reload, gone with a portal restart
  await page.fill("#pin", PIN);
  await page.uncheck("#remember");
  await page.click("#loginbtn");
  await page.waitForSelector("#app:not(.hidden)", { timeout: 10000 });
  await page.reload();
  await page.waitForSelector("#app:not(.hidden)", { timeout: 10000 });
  await stopPortal();
  await startPortal();
  await page.reload();
  await page.waitForSelector("#login:not(.hidden)", { timeout: 10000 });
  check("gui: without Remember a portal restart asks for the PIN, as it always did", true);
  const retry = await ctx.newPage();
  let failIdentity = true;
  await retry.route("**/api/services", (route) => failIdentity ? route.fulfill({ status: 503, body: "unavailable" }) : route.continue());
  await retry.goto(gui);
  await retry.waitForSelector("text=Cannot identify the goggles", { timeout: 10000 });
  failIdentity = false;
  await retry.fill("#pin", PIN);
  await retry.click("#loginbtn");
  await retry.waitForSelector("#app:not(.hidden)", { timeout: 10000 });
  check("gui: a failed identity lookup is retried before using fallback storage", true);
  await retry.close();
  await browser.close();
}

// Firefox: the page cannot reach the goggles, and says so with the way out (the goggle GUI)
async function firefoxFallback() {
  if (!pw.firefox) return;
  try {
    const browser = await pw.firefox.launch({ headless: true, firefoxUserPrefs: { "network.dns.localDomains": SITE } });
    const ctx = await browser.newContext({ ignoreHTTPSErrors: true, viewport: { width: 1200, height: 800 } });
    const page = await ctx.newPage();
    await page.goto(url);
    await page.waitForSelector("text=Connect goggles", { timeout: 30000 });
    await page.fill('input[aria-label="Optional goggles IP address or name"]', GOGGLES);
    await page.getByRole("button", { name: /Find goggles/ }).click();
    await page.waitForSelector("text=No reply", { timeout: 20000 });
    const note = await page.locator('[data-testid="no-embed"]').innerText();
    await page.screenshot({ path: join(OUT, "07-firefox.png") });
    check("firefox: the connect page says up front that it cannot reach the goggles, and offers the goggle GUI", /Firefox blocks http goggles/.test(note) && note.length < 100 && (await page.getByRole("link", { name: "Hotspot" }).count()) === 1, note.slice(0, 60));
    await browser.close();
  } catch (e) { check("firefox: the connect page fallback", false, String(e).split("\n")[0]); }
}

try {
  try { await chromiumFlow(); } catch (e) { check("chromium flow completed", false, String(e).split("\n")[0]); }
  try { await guiFlow(); } catch (e) { check("gui flow completed", false, String(e).split("\n")[0]); }
  await firefoxFallback();
  const matrix = [];
  matrix.push(await probeChromium(true));
  matrix.push({ ...(await probeChromium(false)), engine: "chromium, permission not granted" });
  const wk = await probeWebkit(); if (wk) matrix.push(wk);
  matrix.push(await probePwFirefox());
  matrix.push(await probePwFirefox({ "network.lna.blocking": false, "network.lna.enabled": false }, ", its local network access check off"));
  const ff = await probeFirefox(); if (ff) matrix.push(ff);
  const ff2 = await probeFirefox({ "network.lna.blocking": false, "network.lna.enabled": false }); if (ff2) matrix.push({ ...ff2, engine: `${ff2.engine} with its local network access check off` });
  writeFileSync(join(OUT, "matrix.json"), JSON.stringify(matrix, null, 2));
  log(JSON.stringify(matrix, null, 2));
} finally {
  await cleanup();
}
writeFileSync(join(OUT, "results.json"), JSON.stringify(results, null, 2));
const failed = results.filter((r) => !r.ok);
log(`${results.length - failed.length}/${results.length} checks passed`);
process.exit(failed.length ? 1 : 0);
