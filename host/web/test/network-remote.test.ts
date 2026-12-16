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
