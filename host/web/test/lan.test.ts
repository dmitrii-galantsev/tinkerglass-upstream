// The network half of the card: what may be asked, with what permission, and the one request
// each address gets. The fake fetch throws when a request must never be made.
import assert from "node:assert/strict";
import { test } from "node:test";
import { candidates, castBase, DEFAULT_ADDRESS, isPrivateIpv4, localNetworkPermission, MAX_REMEMBERED,
  probe, rememberAddress, type LocalRequestInit } from "#web/lan.ts";

const SERVICES = { name: "tinkerglass", address: "192.168.4.1", mode: "ap",
  services: [{ id: "screencast", title: "Screen Cast", port: 47802, path: "/" }] };

const answer = (body: unknown, ok = true) => (async () => ({ ok, json: async () => body }) as Response);

test("a probe asks /api/services with targetAddressSpace local", async () => {
  const seen: { url: string; init: LocalRequestInit }[] = [];
  const f = (async (url: string, init: LocalRequestInit) => { seen.push({ url, init }); return answer(SERVICES)(); }) as unknown as typeof fetch;
  const lan = await probe("192.168.4.1", { fetch: f });
  assert.ok(lan);
  assert.equal(seen.length, 1);
  assert.equal(seen[0].url, "http://192.168.4.1/api/services");
  assert.equal(seen[0].init.targetAddressSpace, "local");
  assert.equal(lan.cast?.port, 47802);
  assert.equal(castBase(lan), "http://192.168.4.1:47802");
});

test("a public address is refused before a request leaves", async () => {
  let calls = 0;
  const counting = (async () => { calls++; return answer(SERVICES)(); }) as unknown as typeof fetch;
  assert.equal(await probe("93.184.216.34", { fetch: counting }), null);
  assert.equal(await probe("192.168.4.1.evil.example", { fetch: counting }), null);
  assert.equal(await probe("", { fetch: counting }), null);
  assert.equal(calls, 0, "no request was made");
});

test("a timeout, a non-JSON answer and a foreign service list are not found, never an error", async () => {
  const hang = (async (_url: string, init: LocalRequestInit) => new Promise<Response>((_ok, fail) => {
    init.signal?.addEventListener("abort", () => fail(new DOMException("aborted", "AbortError")));
  })) as unknown as typeof fetch;
  const started = Date.now();
  assert.equal(await probe(DEFAULT_ADDRESS, { fetch: hang, timeoutMs: 60 }), null);
  assert.ok(Date.now() - started < 2000, "the timeout ended the request");
  const html = (async () => ({ ok: true, json: async () => { throw new SyntaxError("not json"); } }) as unknown as Response) as unknown as typeof fetch;
  assert.equal(await probe(DEFAULT_ADDRESS, { fetch: html }), null);
  const other = (async () => answer({ name: "something else", services: [] })()) as unknown as typeof fetch;
  assert.equal(await probe(DEFAULT_ADDRESS, { fetch: other }), null);
  const notOk = (async () => answer(SERVICES, false)()) as unknown as typeof fetch;
  assert.equal(await probe(DEFAULT_ADDRESS, { fetch: notOk }), null);
});

test("the permission is read, and a browser without it cannot detect", async () => {
  const nav = (state?: PermissionState) => ({
    permissions: state === undefined ? {} : { query: async () => ({ state }) },
  }) as unknown as Navigator;
  assert.equal(await localNetworkPermission(nav("granted")), "granted");
  assert.equal(await localNetworkPermission(nav("prompt")), "prompt");
  assert.equal(await localNetworkPermission(nav("denied")), "denied");
  // Chrome before 142 throws TypeError for a name it does not know
  assert.equal(await localNetworkPermission(nav()), "unsupported");
  const throwing = { permissions: { query: async () => { throw new TypeError("unknown name"); } } } as unknown as Navigator;
  assert.equal(await localNetworkPermission(throwing), "unsupported");
});

test("a remembered address is private, newest first, at most four", () => {
  let list: string[] = [];
  for (const a of ["10.0.0.2", "192.168.68.70", "172.20.0.9", "169.254.1.1", "192.168.1.5", "192.168.1.6"])
    list = rememberAddress(list, a);
  assert.deepEqual(list, ["192.168.1.6", "192.168.1.5", "169.254.1.1", "172.20.0.9"].slice(0, MAX_REMEMBERED));
  assert.equal(list.length, MAX_REMEMBERED);
  // the same address moves to the front, no duplicate
  assert.deepEqual(rememberAddress(list, "10.0.0.2"), ["10.0.0.2", "192.168.1.6", "192.168.1.5", "169.254.1.1"]);
  // a tampered state file or a typo cannot point the page outside the LAN
  for (const bad of ["8.8.8.8", "93.184.216.34", "127.0.0.1", "0.0.0.0", "not an address", "192.168.1.256"])
    assert.deepEqual(rememberAddress(list, bad), list, bad);
  // the hotspot address is asked anyway
  assert.deepEqual(rememberAddress(list, DEFAULT_ADDRESS), list);
});

test("the candidates start at the goggles' address and carry only private ones", () => {
  assert.deepEqual(candidates([]), [DEFAULT_ADDRESS]);
  assert.deepEqual(candidates(["192.168.68.70", "8.8.8.8", "10.0.0.2"]), [DEFAULT_ADDRESS, "192.168.68.70", "10.0.0.2"]);
  assert.deepEqual(candidates([DEFAULT_ADDRESS, DEFAULT_ADDRESS]), [DEFAULT_ADDRESS]);
  for (const a of ["10.1.2.3", "172.16.0.1", "172.31.255.254", "192.168.0.1", "169.254.9.9"]) assert.ok(isPrivateIpv4(a), a);
  for (const a of ["172.15.0.1", "172.32.0.1", "127.0.0.1", "8.8.8.8", "224.0.0.1", "192.167.0.1", "1.2.3"]) assert.ok(!isPrivateIpv4(a), a);
});
