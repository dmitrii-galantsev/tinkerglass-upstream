import assert from "node:assert/strict";
import { test } from "node:test";
import { NetworkRemote } from "../src/lib/network-remote.ts";

test("network remote uses the selected portal without cookies, redirects or PIN in the URL", async () => {
  const calls: [string, RequestInit][] = [];
  const remote = new NetworkRemote("http://tinkerglass-ab12.local", async (url, init) => {
    calls.push([url instanceof Request ? url.url : String(url), init!]);
    return Response.json({
      ok: true,
      token: "example",
      battery: null,
      apps: [],
      screencast: { running: false, network: false },
    });
  });
  await remote.login("0123");
  await remote.state();
  await remote.key("UP");
  await remote.launch("demo.0");
  await remote.logout();
  assert.deepEqual(
    calls.map(([url]) => url),
    ["login", "state", "action", "action", "logout"].map((p) => `http://tinkerglass-ab12.local/control/api/${p}`),
  );
  assert.deepEqual(
    calls.map(([, init]) => (init.body instanceof URLSearchParams ? init.body.toString() : (init.body ?? ""))),
    ["pin=0123&token=1", "", "action=key&key=UP", "action=launch&entry=demo.0", ""],
  );
  for (const [i, [, init]] of calls.entries()) {
    assert.equal(init.credentials, "omit");
    assert.equal(init.redirect, "error");
    assert.equal(new Headers(init.headers).get("X-Tinkerglass-Control-Token"), i ? "example" : null);
  }
  await assert.rejects(remote.key("OK"), /PIN/);
  assert.equal(calls.length, 5);
});

test("network remote rejects malformed status instead of displaying it", async () => {
  const state = {
    ok: true,
    token: "example",
    battery: { soc: 65 },
    apps: [],
    screencast: { running: true, network: false },
  };
  let reply: unknown = state;
  const remote = new NetworkRemote("http://192.168.4.1", async () => Response.json(reply));
  await remote.login("0123");
  assert.equal((await remote.state()).battery?.soc, 65);
  const app = { id: "demo.0", label: "Demo" };
  for (const change of [
    { battery: {} },
    { screencast: { running: true, network: "false" } },
    { apps: [null] },
    { apps: [app, app] },
  ]) {
    reply = { ...state, ...change };
    await assert.rejects(remote.state(), /Unknown status/);
  }
});

test("network remote reports the link and Screen Cast port for the screen page", async () => {
  const reply = {
    ok: true,
    battery: { soc: 65 },
    apps: [{ id: "demo.0", label: "Demo" }],
    screencast: { running: true, network: true, value: "LAN 30 fps", detail: "", tone: "ok", http_port: 47802 },
    network: { up: true, mode: "hotspot", address: "192.168.4.1", ssid: "tinkerglass", portal: "1", band: "both", country: "US" },
  };
  let body: unknown = reply;
  const remote = new NetworkRemote("http://192.168.4.1", async (url) =>
    String(url).endsWith("/login") ? Response.json({ ok: true, token: "example" }) : Response.json(body));
  await remote.login("0123");
  const state = await remote.state();
  assert.deepEqual(state.network, { up: true, address: "192.168.4.1" });
  assert.deepEqual(state.screencast, { running: true, network: true, http_port: 47802 });
  for (const change of [
    { network: { up: "yes", address: "192.168.4.1" } },
    { network: [] },
    { screencast: { running: true, network: true, http_port: 0 } },
    { screencast: { running: true, network: true, http_port: "47802" } },
  ]) {
    body = { ...reply, ...change };
    await assert.rejects(remote.state(), /Unknown status/);
  }
});

test("network remote reads and saves validated settings and starts or stops Screen Cast", async () => {
  const calls: { url: string; method: string; body: string; headers: Headers }[] = [];
  const configReply = {
    ok: true,
    pin_digits: 4,
    mods: [
      { id: "analog", name: "Analog FPV", fields: [
        { key: "enabled", type: "bool", label: "Picture tuning", live: true, value: "1" },
        { key: "mode", type: "enum", label: "Mode", live: true, value: "fast", options: ["fast", "slow"] },
        { key: "level", type: "int", label: "Level", live: true, value: "3", min: 1, max: 10, step: 1, unit: "%" },
        { key: "mode_note", type: "string", label: "Note", live: false, value: "hello", when: { mode: ["fast"] } },
        { key: "token", type: "string", label: "Token", live: true, secret: true, set: true },
        { key: "pin", type: "pin", label: "PIN", live: true, secret: true, digits: 4 },
      ] },
      { id: "network", name: "Network", fields: [
        { key: "mode", type: "enum", label: "Mode", live: true, value: "hotspot", options: ["hotspot", "join"] },
      ] },
    ],
  };
  const remote = new NetworkRemote("http://192.168.4.1", async (url, init) => {
    const target = url instanceof Request ? url.url : String(url);
    const u = new URL(target);
    calls.push({ url: u.pathname, method: init?.method ?? "GET", body: String(init?.body ?? ""), headers: new Headers(init?.headers) });
    if (u.pathname.endsWith("/login")) return Response.json({ ok: true, token: "example" });
    if (u.pathname.endsWith("/state")) return Response.json({
      ok: true, battery: null, apps: [],
      screencast: { running: false, network: false, http_port: 47802 },
      network: { up: true, address: "192.168.4.1" },
    });
    if (u.pathname.endsWith("/action")) return Response.json({ ok: true });
    if (u.pathname.endsWith("/config") && init?.method === "POST")
      return Response.json({ ok: true, reload_needed: false, reloading: false, changed: ["enabled"] });
    if (u.pathname.endsWith("/config")) return Response.json(configReply);
    return Response.json({ ok: false, error: "nope" }, { status: 404 });
  });
  await remote.login("0123");
  const cfg = await remote.config();
  assert.equal(cfg.pin_digits, 4);
  assert.deepEqual(cfg.mods.map((m) => m.id), ["analog", "network"]);
  const token = cfg.mods[0].fields.find((f) => f.key === "token")!;
  assert.equal(token.secret, true);
  assert.equal(token.set, true);
  assert.equal(token.value, undefined);
  const pin = cfg.mods[0].fields.find((f) => f.key === "pin")!;
  assert.equal(pin.secret, true);
  assert.equal(pin.digits, 4);
  const saved = await remote.setConfig("analog", { enabled: "0" });
  assert.deepEqual(saved, { reload_needed: false, reloading: false, changed: ["enabled"] });
  await remote.screencast("on");
  await remote.screencast("off");
  assert.deepEqual(calls.map((c) => [c.method, c.url]), [
    ["POST", "/control/api/login"],
    ["GET", "/control/api/config"],
    ["POST", "/control/api/config"],
    ["POST", "/control/api/action"],
    ["POST", "/control/api/action"],
  ]);
  assert.equal(calls[2].body, "enabled=0&mod=analog&apply=1");
  assert.equal(calls[2].headers.get("X-Tinkerglass-Control"), "1");
  assert.equal(calls[2].headers.get("X-Tinkerglass-Control-Token"), "example");
  assert.equal(calls[3].body, "action=screencast&state=on");
  assert.equal(calls[4].body, "action=screencast&state=off");
  const withoutApply = await remote.setConfig("analog", { enabled: "1" }, false);
  assert.equal(withoutApply.reloading, false);
  assert.equal(calls.at(-1)!.body, "enabled=1&mod=analog&apply=0");
  await assert.rejects(remote.setConfig("analog", {}), /No settings/);
  await assert.rejects(remote.setConfig("../bad", { enabled: "1" }), /Invalid mod/);
});

test("network remote rejects malformed settings responses and save results", async () => {
  let reply: unknown = {
    ok: true, pin_digits: 4,
    mods: [{ id: "demo", name: "Demo", fields: [{ key: "name", type: "string", label: "Name", live: true, value: "ok" }] }],
  };
  let setReply: unknown = { ok: true, reload_needed: false, reloading: false, changed: ["name"] };
  const remote = new NetworkRemote("http://192.168.4.1", async (url, init) => {
    const target = url instanceof Request ? url.url : String(url);
    if (target.endsWith("/login")) return Response.json({ ok: true, token: "example" });
    if (target.endsWith("/config") && init?.method === "POST") return Response.json(setReply);
    return Response.json(reply);
  });
  await remote.login("0123");
  const good = (): Record<string, unknown> => ({
    ok: true, pin_digits: 4,
    mods: [{ id: "demo", name: "Demo", fields: [
      { key: "name", type: "string", label: "Name", live: true, value: "ok" },
      { key: "token", type: "string", label: "Token", live: true, secret: true, set: false },
      { key: "pin", type: "pin", label: "PIN", live: true, secret: true, digits: 4 },
    ] }],
  });
  await remote.config();
  for (const change of [
    { mods: "no" },
    { pin_digits: 0 },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "weird", label: "X", live: true, value: "1" }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "string", label: "X", live: true }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "string", label: "X", live: true, secret: true, value: "leaked", set: true }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "string", label: "X", live: true, secret: true }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "pin", label: "X", live: true, secret: true }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "enum", label: "X", live: true, value: "fast", options: ["slow"] }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "enum", label: "X", live: true, value: "fast" }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "int", label: "X", live: true, value: "1" }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [{ key: "x", type: "string", label: "X", live: true, value: "1", when: { a: "no" } }] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [] }, { id: "demo", name: "Demo", fields: [] }] },
    { mods: [{ id: "demo", name: "Demo", fields: [
      { key: "x", type: "string", label: "X", live: true, value: "1" },
      { key: "x", type: "string", label: "X", live: true, value: "2" },
    ] }] },
  ]) {
    reply = { ...good(), ...change };
    await assert.rejects(remote.config(), /Unknown settings response/);
  }
  // `good` itself is accepted after the mutations
  reply = good();
  assert.equal((await remote.config()).mods.length, 1);
  for (const change of [
    { reload_needed: "no" },
    { reloading: undefined },
    { changed: [1] },
    { changed: "name" },
  ]) {
    setReply = { ok: true, reload_needed: false, reloading: false, changed: ["name"], ...change };
    await assert.rejects(remote.setConfig("demo", { name: "ok" }), /Unknown settings response/);
  }
});

test("network remote forgets expired sessions and never replays a key", async () => {
  let calls = 0;
  const remote = new NetworkRemote("http://192.168.4.1", async () =>
    ++calls === 1
      ? Response.json({ ok: true, token: "example" })
      : Response.json({ ok: false, error: "PIN required" }, { status: 401 }),
  );
  await remote.login("0123");
  await assert.rejects(remote.key("BACK"), /PIN/);
  await assert.rejects(remote.state(), /PIN/);
  assert.equal(calls, 2);
});
