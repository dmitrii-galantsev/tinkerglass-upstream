// The committed goggle GUI page belongs to the sources in front of it, fits the mod contract,
// works in iOS/PC browsers as a self-contained HTTP page, and carries no default PIN.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import contract from "../contract.json" with { type: "json" };
import { buildGui, guiStatus } from "../../../host/cli/src/genviewer.ts";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const MOD = join(dirname(fileURLToPath(import.meta.url)), "..");
const committed = () => readFileSync(join(MOD, "assets/gui.html"), "utf8");

test("the committed gui.html equals a fresh build", async () => {
  const status = await guiStatus(MOD);
  assert.equal(status.problem, undefined, status.problem);
  assert.equal(committed(), await buildGui(MOD));
  assert.equal(committed(), await buildGui(MOD), "a build is deterministic");
});

test("the GUI page fits network.gui_max_bytes and is a self-contained HTTP page", () => {
  const bytes = Buffer.byteLength(committed());
  assert.ok(bytes <= contract.network.gui_max_bytes, `${bytes} bytes`);
  assert.ok(bytes < 60_000, `the page should stay small: ${bytes}`);
  const html = committed();
  assert.match(html, /<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">/);
  assert.match(html, /<title>Tinkerglass<\/title>/);
  assert.match(html, /role="tablist"/);
  assert.match(html, /<svg class="sprite"/);
  for (const name of ["goggles", "lock", "cast", "key", "settings", "info"])
    assert.ok(html.includes(`id="i-${name}"`), name);
  assert.match(html, /<use href="#i-cast"\/>/);
  assert.match(html, /inputmode="numeric"/);
  assert.match(html, /env\(safe-area-inset-top\)/);
  assert.match(html, /@media \(min-width: 900px\)/);
  assert.match(html, /@media \(orientation: landscape\) and \(max-height: 520px\)/, "a phone on its side has its own layout");
  assert.equal((html.match(/<script/g) ?? []).length, 1, "one inlined script");
  assert.ok(!/<script[^>]+src=/.test(html), "nothing to fetch for the script");
  assert.ok(!/<link[^>]+rel="stylesheet"/.test(html), "no external stylesheet");
  const links = [...html.matchAll(/<link\b[^>]*\bhref="([^"]*)"/g)].map((m) => m[1]);
  assert.deepEqual(links, ["/gui/manifest.webmanifest", "/gui/icon-192.png", "/gui/icon-192.png"],
    "only the local web-app manifest and icons");
  assert.match(html, /rel="manifest" href="\/gui\/manifest\.webmanifest"/);
  assert.match(html, /rel="apple-touch-icon" href="\/gui\/icon-192\.png"/);
  assert.match(html, /name="apple-mobile-web-app-capable" content="yes"/);
  assert.match(html, /name="mobile-web-app-capable" content="yes"/);
  assert.ok(!/https?:\/\/(?!\$\{)/.test(html), "no hard-coded external link; the live view URL is built from the link host");
  assert.ok(!html.includes("\u2014"), "no em dash");
  assert.ok(!html.includes("\u2013"), "no en dash");
  assert.ok(!/0000|control_pin/.test(html), "no default PIN or secret key name in the page");
  // The player is inherited by embedding the existing viewer; the page only points at the link host and configured port.
  for (const api of ["/control/api/login", "/control/api/state", "/control/api/config", "/control/api/action", "/control/api/logout"])
    assert.ok(html.includes(api), api);
  assert.match(html, /iframe|ManagedMediaSource|frame-wrap/);
  assert.match(html, /X-Tinkerglass-Control-Token/);
  assert.match(html, /localStorage/);
  assert.match(html, /sandbox/);
  assert.match(html, /api\/services/);
  assert.doesNotMatch(html, /http:\/\/\$\{location\.hostname\}/);
  assert.match(html, /http:\/\/\$\{[^}]+\}:\$\{[^}]+\.http_port\}\//);
});

test("the mobile app manifest assets are present and declared by the mod", () => {
  const mod = JSON.parse(readFileSync(join(MOD, "mod.json"), "utf8")) as { assets: string[] };
  for (const name of ["icon-192.png", "icon-512.png", "maskable-512.png"]) {
    assert.ok(mod.assets.includes(`assets/${name}`), name);
    const png = readFileSync(join(MOD, "assets", name));
    assert.equal(png.subarray(0, 8).toString("hex"), "89504e470d0a1a0a", `${name}: PNG signature`);
  }
});

test("the GUI sources state the iOS and PC browser paths and the PIN/CSRF rules", () => {
  const src = readFileSync(join(MOD, "web/gui/main.ts"), "utf8");
  assert.match(src, /token=1/, "cookie fallback for captive webviews");
  assert.match(src, /X-Tinkerglass-Control-Token/);
  assert.match(src, /X-Tinkerglass-Control/);
  assert.match(src, /ManagedMediaSource/);
  assert.match(src, /WebCodecs/);
  assert.match(src, /window\.confirm/);
  assert.match(src, /remember=1/, "asks the portal to remember the browser");
  assert.match(src, /\/control\/api\/devices/, "lists and forgets remembered browsers");
  assert.match(src, /identifyToken/, "chooses storage only after reading the public goggles id");
  assert.match(src, /tokenKey = id/, "separates fallback tokens by goggles id");
});
