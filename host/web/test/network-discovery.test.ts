import assert from "node:assert/strict";
import { test } from "node:test";
import { findNetworkGoggles, localNetworkPermission, normalizeGogglesBase, parseServices } from "../src/lib/network-discovery.ts";

test("network discovery: parses the portal's /api/services answer, rejects anything else", () => {
  const g = parseServices({
    name: "tinkerglass", address: "192.168.4.1", mode: "ap",
    services: [{ id: "screencast", title: "Screen Cast", port: 47802, path: "/" }, { id: "bad" }],
  }, "http://192.168.4.1");
  assert.deepEqual(g, {
    id: "", hostname: "tinkerglass.local",
    address: "192.168.4.1", mode: "hotspot", guiUrl: "http://192.168.4.1/gui", foundVia: "http://192.168.4.1",
    services: [{ id: "screencast", title: "Screen Cast", port: 47802, path: "/" }],
  });
  const joined = parseServices({ name: "tinkerglass", id: "ab12", hostname: "tinkerglass-ab12.local", address: "192.168.68.20", mode: "join" }, "http://tinkerglass.local");
  assert.equal(joined?.mode, "joined");
  assert.equal(joined?.id, "ab12");
  assert.equal(joined?.hostname, "tinkerglass-ab12.local");
  assert.equal(parseServices({ name: "tinkerglass", address: "192.168.68.20", mode: "join" }, "x")?.hostname, "tinkerglass.local");
  assert.equal(parseServices({ name: "other", address: "192.168.4.1" }, "x"), null);
  assert.equal(parseServices({ name: "tinkerglass", address: "not-an-ip" }, "x"), null);
  assert.equal(parseServices({ name: "tinkerglass", address: "999.1.1.1" }, "x"), null);
  assert.equal(parseServices(null, "x"), null);
});

test("network discovery: probes the candidates, dedupes by address, and ignores failures", async () => {
  const spaces: unknown[] = [];
  const asked: string[] = [];
  const fetchFn = (async (input: RequestInfo | URL, init?: RequestInit & { targetAddressSpace?: string }) => {
    spaces.push(init?.targetAddressSpace);
    const url = input instanceof Request ? input.url : String(input);
    asked.push(url);
    if (url.startsWith("http://192.168.4.1")) {
      return new Response(JSON.stringify({ name: "tinkerglass", address: "192.168.4.1", mode: "ap", services: [] }), { status: 200 });
    }
    if (url.startsWith("http://tinkerglass.local")) throw new Error("cannot resolve");
    return new Response("no", { status: 404 });
  }) as typeof fetch;
  const found = await findNetworkGoggles({ fetchFn });
  assert.deepEqual(found.map((g) => g.address), ["192.168.4.1"]);
  assert.deepEqual(asked.sort(), ["http://192.168.4.1/api/services", "http://tinkerglass.local/api/services"]);
  assert.deepEqual(spaces, ["local", "local"]);

  // the same goggles reached by both names become one entry
  const both = (async () => new Response(JSON.stringify({
    name: "tinkerglass", address: "192.168.68.20", mode: "join", services: [],
  }), { status: 200 })) as typeof fetch;
  assert.deepEqual((await findNetworkGoggles({ fetchFn: both })).map((g) => g.guiUrl), ["http://192.168.68.20/gui"]);
});

test("network discovery: an unresponsive candidate times out and the others still answer", async () => {
  const fetchFn = ((input: RequestInfo | URL, init?: RequestInit) => {
    const url = input instanceof Request ? input.url : String(input);
    if (url.startsWith("http://192.168.4.1")) return new Promise((_ok, bad) => {
      init?.signal?.addEventListener("abort", () => bad(new Error("aborted")));
    });
    return Promise.resolve(new Response(JSON.stringify({ name: "tinkerglass", address: "192.168.68.20", mode: "join" }), { status: 200 }));
  }) as typeof fetch;
  const t0 = Date.now();
  const found = await findNetworkGoggles({ fetchFn, timeoutMs: 80 });
  assert.deepEqual(found.map((g) => g.address), ["192.168.68.20"]);
  assert.ok(Date.now() - t0 < 1000);
});

test("network discovery: the permission query is unsupported without navigator.permissions", async () => {
  assert.equal(await localNetworkPermission(), "unsupported");
});

test("network discovery: a typed goggles address or name becomes a safe base URL", () => {
  assert.equal(normalizeGogglesBase("tinkerglass-ab12.local"), "http://tinkerglass-ab12.local");
  assert.equal(normalizeGogglesBase(" Tinkerglass-CD34.local. "), "http://tinkerglass-cd34.local");
  assert.equal(normalizeGogglesBase("192.168.1.50"), "http://192.168.1.50");
  assert.equal(normalizeGogglesBase("192.168.1.50:8080"), "http://192.168.1.50:8080");
  for (const bad of ["", "http://x", "tinkerglass.local/gui", "a b", "999.1.1.1", "x:70000", "-bad.local"])
    assert.equal(normalizeGogglesBase(bad), null, bad);
});
