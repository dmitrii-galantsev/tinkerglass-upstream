import assert from "node:assert/strict";
import { test } from "node:test";
import { browserFamily, embedSupport, lookup, resume, signIn } from "../src/lib/goggles-remote.ts";
import { NetworkRemote } from "../src/lib/network-remote.ts";
import { browserLabel, findRemembered, forgetGoggles, readRemembered, rememberGoggles, REMEMBER_KEY, REMEMBER_MAX } from "../src/lib/remembered.ts";

const TOKEN = "a".repeat(48);
const memory = (initial: Record<string, string> = {}) => {
  const data = { ...initial };
  return { getItem: (k: string) => data[k] ?? null, setItem: (k: string, v: string) => { data[k] = v; }, data };
};
const entry = (key: string, used = 1, token = TOKEN) => ({ key, base: "http://192.168.1.20", token, name: `tinkerglass-${key}`, used });

/** A portal as far as the connect page sees it: /api/services, login (PIN 1234), state, logout. */
function portal(o: { old?: boolean; known?: string[] } = {}) {
  const known = new Set(o.known ?? []);
  const calls: { url: string; body: string; token: string | null }[] = [];
  const fetchFn: typeof fetch = async (input, init) => {
    const url = String(input);
    const body = init?.body instanceof URLSearchParams ? init.body.toString() : "";
    const token = new Headers(init?.headers).get("X-Tinkerglass-Control-Token");
    calls.push({ url, body, token });
    if (url.endsWith("/api/services"))
      return Response.json({ name: "tinkerglass", id: "ab12", hostname: "tinkerglass-ab12.local", address: "192.168.1.20", mode: "join", services: [] });
    if (url.endsWith("/login")) {
      const f = new URLSearchParams(body);
      if (f.get("pin") !== "1234") return Response.json({ ok: false, error: "Not accepted" }, { status: 401 });
      if (f.get("remember") === "1" && !o.old) {
        known.add(TOKEN);
        return Response.json({ ok: true, token: TOKEN, remembered: true, days: 30 });
      }
      known.add("s".repeat(32));
      return Response.json({ ok: true, token: "s".repeat(32) });
    }
    if (url.endsWith("/logout")) {
      known.delete(token ?? "");
      return Response.json({ ok: true });
    }
    if (!token || !known.has(token)) return Response.json({ ok: false, error: "PIN required" }, { status: 401 });
    return Response.json({ ok: true, remembered: token === TOKEN, battery: null, apps: [], screencast: { running: false, network: false },
      network: { up: true, address: "192.168.1.20" } });
  };
  return { fetchFn, calls, known };
}

test("the remembered store keeps tokens by goggles id, newest first, at most eight, and ignores damaged entries", () => {
  const store = memory();
  for (let i = 0; i < REMEMBER_MAX + 2; i++) rememberGoggles(entry(`g${i}`, i), store);
  const list = readRemembered(store);
  assert.equal(list.length, REMEMBER_MAX);
  assert.equal(list[0].key, `g${REMEMBER_MAX + 1}`);
  rememberGoggles(entry("g5", 100), store);
  assert.equal(readRemembered(store)[0].key, "g5");
  assert.equal(readRemembered(store).filter((r) => r.key === "g5").length, 1);
  assert.equal(findRemembered("http://192.168.1.20", store)?.key, "g5");
  forgetGoggles("g5", store);
  assert.equal(findRemembered("g5", store), undefined);
  const bad = memory({ [REMEMBER_KEY]: JSON.stringify([entry("ok"), { ...entry("short"), token: "abc" }, { ...entry("evil"), base: "https://evil.example" }, 7, null]) });
  assert.deepEqual(readRemembered(bad).map((r) => r.key), ["ok"]);
  assert.deepEqual(readRemembered(memory({ [REMEMBER_KEY]: "{not json" })), []);
  assert.deepEqual(readRemembered(null), []);
});

test("sign in with the PIN once: a remembered token is stored, the PIN never is", async () => {
  const store = memory();
  const p = portal();
  const g = await lookup("http://192.168.1.20", p.fetchFn);
  assert.equal(g?.id, "ab12");
  const s = await signIn(g!, "1234", { remember: true, ua: "Mozilla/5.0 (X11; Linux x86_64) Chrome/157.0 Safari/537.36", fetchFn: p.fetchFn, store });
  assert.equal(s.entry?.token, TOKEN);
  assert.equal(s.state.remembered, true);
  const login = p.calls.find((c) => c.url.endsWith("/login"))!;
  assert.deepEqual([...new URLSearchParams(login.body).entries()], [["pin", "1234"], ["token", "1"], ["remember", "1"], ["label", "Chrome on Linux"]]);
  assert.ok(!store.data[REMEMBER_KEY].includes("1234"));
  assert.deepEqual(readRemembered(store).map((r) => [r.key, r.name]), [["ab12", "tinkerglass-ab12"]]);
  await assert.rejects(signIn(g!, "12", { remember: true, fetchFn: p.fetchFn, store }), /4-digit/);
  await assert.rejects(signIn(g!, "9999", { remember: true, fetchFn: p.fetchFn, store }), /Not accepted/);
});

test("sign in without remembering, or on an older portal that cannot, stores nothing", async () => {
  const g = (await lookup("http://192.168.1.20", portal().fetchFn))!;
  for (const [remember, old] of [[false, false], [true, true]] as const) {
    const store = memory();
    const p = portal({ old });
    const s = await signIn(g, "1234", { remember, fetchFn: p.fetchFn, store });
    assert.equal(s.entry, null);
    assert.deepEqual(readRemembered(store), []);
    assert.equal(s.remote.remembered, "");
  }
});

test("the next visit signs in with the token: no PIN, the address may have moved, a refused token is forgotten", async () => {
  const store = memory();
  const p = portal({ known: [TOKEN] });
  rememberGoggles({ ...entry("ab12"), base: "http://192.168.1.99" }, store);
  const moved: typeof fetch = async (input, init) => String(input).startsWith("http://192.168.1.99") ? Promise.reject(new TypeError("unreachable")) : p.fetchFn(input, init);
  const s = await resume(readRemembered(store)[0], { fetchFn: moved, store });
  assert.equal(s?.base, "http://192.168.1.20", "found again by its own name");
  assert.equal(readRemembered(store)[0].base, "http://192.168.1.20");
  assert.ok(!p.calls.some((c) => c.url.endsWith("/login")), "no login, no PIN");
  assert.equal(p.calls.find((c) => c.url.endsWith("/state"))?.token, TOKEN);
  const refused = portal({ known: [] });
  assert.equal(await resume(readRemembered(store)[0], { fetchFn: refused.fetchFn, store }), null);
  assert.deepEqual(readRemembered(store), [], "forgotten here once the goggles do not know it");
  const gone: typeof fetch = () => Promise.reject(new TypeError("unreachable"));
  rememberGoggles(entry("ab12"), store);
  assert.equal(await resume(readRemembered(store)[0], { fetchFn: gone, store }), null);
  assert.equal(readRemembered(store).length, 1, "kept while the goggles are only out of reach");
});

test("leaving keeps a remembered token valid, signing out or leaving a plain session ends it", async () => {
  const p = portal();
  const a = new NetworkRemote("http://192.168.1.20", p.fetchFn);
  await a.login("1234", { remember: true });
  assert.equal(a.remembered, TOKEN);
  await a.release();
  assert.ok(p.known.has(TOKEN), "release does not tell the goggles to forget");
  assert.equal(a.connected, false);
  const b = new NetworkRemote("http://192.168.1.20", p.fetchFn);
  b.adopt(TOKEN);
  assert.equal((await b.state()).remembered, true);
  await b.logout();
  assert.ok(!p.known.has(TOKEN), "logout forgets it");
  const c = new NetworkRemote("http://192.168.1.20", p.fetchFn);
  await c.login("1234");
  await c.release();
  assert.ok(!p.known.has("s".repeat(32)), "a plain session ends when the page leaves");
});

test("a failed revocation keeps the token so Forget can be retried", async () => {
  const p = portal();
  const failLogout: typeof fetch = async (input, init) => String(input).endsWith("/logout")
    ? Response.json({ ok: false, error: "Cannot forget" }, { status: 503 })
    : p.fetchFn(input, init);
  const remote = new NetworkRemote("http://192.168.1.20", failLogout);
  await remote.login("1234", { remember: true });
  await assert.rejects(remote.logout(), /Cannot forget/);
  assert.equal(remote.connected, true);
  assert.equal(remote.remembered, TOKEN, "the browser did not erase its only way to retry");
  const retry = new NetworkRemote("http://192.168.1.20", p.fetchFn);
  retry.adopt(TOKEN);
  await retry.logout();
  assert.ok(!p.known.has(TOKEN));
});

test("a refused token ends the remote's session at once", async () => {
  const remote = new NetworkRemote("http://192.168.1.20", portal().fetchFn);
  remote.adopt("f".repeat(48));
  await assert.rejects(remote.state(), /PIN required/);
  assert.equal(remote.connected, false);
  assert.equal(remote.remembered, "");
});

test("which browsers can show http goggles on an https page: Chrome and Edge, not Firefox, Safari or anything on iOS", () => {
  const ua = {
    chrome: "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/157.0.0.0 Safari/537.36",
    edge: "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/157.0.0.0 Safari/537.36 Edg/157.0.0.0",
    android: "Mozilla/5.0 (Linux; Android 15; Pixel 9) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/157.0.0.0 Mobile Safari/537.36",
    firefox: "Mozilla/5.0 (X11; Linux x86_64; rv:162.0) Gecko/20100101 Firefox/162.0",
    safari: "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15",
    ios: "Mozilla/5.0 (iPhone; CPU iPhone OS 18_0 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) CriOS/157.0.0.0 Mobile/15E148 Safari/604.1",
  };
  assert.deepEqual(Object.entries(ua).map(([k, v]) => [k, browserFamily(v), embedSupport(v).ok]), [
    ["chrome", "chromium", true], ["edge", "chromium", true], ["android", "chromium", true],
    ["firefox", "firefox", false], ["safari", "safari", false], ["ios", "safari", false],
  ]);
  assert.match(embedSupport(ua.firefox).reason, /Firefox blocks http goggles/);
  assert.ok(embedSupport(ua.firefox).reason.length < 100, "the fallback stays terse");
  assert.doesNotMatch(embedSupport(ua.firefox).reason, /[\u2014\u2190\u2192]/, "no em dash or arrows");
  assert.equal(embedSupport(ua.chrome).reason, "");
  assert.equal(browserLabel(ua.android), "Chrome on Android");
  assert.equal(browserLabel(ua.firefox), "Firefox on Linux");
  assert.equal(browserLabel(ua.edge), "Edge on Windows");
});
