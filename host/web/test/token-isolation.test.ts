// What keeps the remembered goggles tokens (localStorage, tg.popi.tech) from script that is not this app's own:
// the app has no way to turn text into markup or code, and mod panels, which run code from elsewhere, sit in
// opaque-origin sandboxes. These are the facts the docs/safety.md argument rests on; the day one changes, so must it.
import assert from "node:assert/strict";
import { readdirSync, readFileSync, statSync } from "node:fs";
import { join, relative } from "node:path";
import { test } from "node:test";

const SRC = new URL("../src/", import.meta.url).pathname;
const files = (dir: string): string[] => readdirSync(dir).flatMap((n) => {
  const p = join(dir, n);
  return statSync(p).isDirectory() ? files(p) : /\.(svelte|ts)$/.test(n) ? [p] : [];
});
const source = files(SRC).map((p) => ({ path: relative(SRC, p), text: readFileSync(p, "utf8") }));

test("the app never turns text into markup or code", () => {
  const sinks = /\{@html|\.innerHTML\s*=|\.outerHTML\s*=|insertAdjacentHTML|document\.write\(|\beval\(|new Function\(|setTimeout\(\s*["'`]|\.srcdoc\s*=/;
  const hits = source.filter((f) => sinks.test(f.text.replace(/\/\/.*$/gm, ""))).map((f) => f.path);
  // (ExternalPanel gives the mod's page to its sandbox as a srcdoc attribute, which the next test pins)
  assert.deepEqual(hits, []);
});

test("every iframe is one of two: the mod panel in an opaque-origin sandbox, the http viewer sandboxed to its own origin", () => {
  const frames = source.flatMap((f) => [...f.text.matchAll(/<iframe\b[^>]*>/g)].map((m) => ({ path: f.path, tag: m[0] })));
  const byFile = Object.fromEntries(frames.map((f) => [f.path, f.tag]));
  assert.deepEqual(Object.keys(byFile).sort(), ["lib/components/ExternalPanel.svelte", "lib/components/GogglesLive.svelte"]);
  // no allow-same-origin: the panel's code cannot read this origin's storage
  assert.match(byFile["lib/components/ExternalPanel.svelte"], /sandbox="allow-scripts"/);
  // the viewer is another origin (http://<goggles>:<port>), so its same-origin grant is its own, never the app's
  assert.match(byFile["lib/components/GogglesLive.svelte"], /sandbox="allow-scripts allow-same-origin"/);
  assert.match(byFile["lib/components/GogglesLive.svelte"], /src=\{`\$\{castBase\}\/`\}/);
});

test("the goggles tokens are read and written in one module", () => {
  const users = source.filter((f) => /tg\.goggles\.tokens|REMEMBER_KEY/.test(f.text)).map((f) => f.path).sort();
  assert.deepEqual(users, ["lib/remembered.ts"]);
});
