// The card's network half against the viewer package's real client and server side: lan.ts's probe
// and CastView's request sequence, run through the final httpcast.ts against the viewer test
// server (the one that speaks the bridge's HTTP endpoints). Only the address is rewritten to loopback.
import assert from "node:assert/strict";
import { test } from "node:test";
import { probeCast, BRIDGE_PORT, type LocalRequestInit } from "#web/lan.ts";
import { accessUnit } from "#mods/screencast/web/h264.ts";
import { Health } from "#mods/screencast/web/health.ts";
import { openHttpCast, castState, pingDevice } from "#mods/screencast/web/httpcast.ts";
import { PIXFMT } from "#mods/screencast/web/wire.ts";
import { startViewerServer } from "../../../mods/screencast/test/viewer_server.ts";

const sleep = (ms: number) => new Promise((ok) => setTimeout(ok, ms));

/** The page's fetch: `http://<address>:<bridge port>` goes to the test server, the portal's port 80 to nothing. */
const toServer = (url: string, port: number, seen: { url: string; init?: LocalRequestInit }[] = []) =>
  (async (input: string | URL | Request, init?: LocalRequestInit) => {
    const u = String(input);
    seen.push({ url: u, init });
    const m = new URL(u);
    if (m.port === String(BRIDGE_PORT)) return fetch(`${url}${m.pathname}${m.search}`, init);
    throw new TypeError("fetch failed: nothing on this port");
  }) as typeof fetch;

test("the card finds the viewer server's cast: live, its viewer count and cap, every request local", async () => {
  const server = await startViewerServer({ w: 1280, h: 720 });
  try {
    const seen: { url: string; init?: LocalRequestInit }[] = [];
    const found = await probeCast("192.168.4.1", { fetch: toServer(server.url, server.port, seen), timeoutMs: 2000 });
    assert.ok(found, JSON.stringify(seen));
    assert.equal(found.state, "live");
    assert.equal(found.viewers, 1);
    assert.equal(found.viewersMax, 4);
    assert.equal(found.base, `http://192.168.4.1:${BRIDGE_PORT}`);
    assert.ok(seen.length >= 2 && seen.every((s) => s.init?.targetAddressSpace === "local"), JSON.stringify(seen));
    assert.deepEqual(server.requests, ["GET /api/cast"]);
  } finally { await server.close(); }
});

test("CastView's sequence: openHttpCast with the card's options plays, the health goes live, an abort ends it", async () => {
  const server = await startViewerServer({ fps: 30 });
  const abort = new AbortController();
  try {
    const h = new Health(true);
    h.reset();
    let frames = 0, keys = 0, stats = 0;
    const cast = await openHttpCast({
      base: server.url, init: { targetAddressSpace: "local" }, signal: abort.signal,
      onFrame: (data, ptsUs) => { frames++; const au = accessUnit(data); if (au.key) keys++; h.rx(data.length); h.frame(data.length, au.key, ptsUs); h.shown(ptsUs); },
      onStat: (stat) => { stats++; h.stat(stat); },
    });
    h.start(cast.info);
    assert.equal(cast.info.pixfmt, PIXFMT.H264);
    assert.equal(cast.info.w, 1920);
    await sleep(1500);
    assert.ok(frames > 20, `${frames} frames`);
    assert.ok(keys >= 1);
    assert.ok(stats >= 1, "the bridge's STAT reached the health");
    assert.equal(h.snapshot().state, "live");
    const why = cast.ended;
    abort.abort();
    assert.ok(typeof (await Promise.race([why, sleep(2000).then(() => "late")])) === "string");
  } finally { abort.abort(); await server.close(); }
});

test("CastView's failure texts: a refused stream, a dropped one, an unreachable base and a stop before the first byte", async () => {
  const refusing = await startViewerServer({ refuse: "the cast runs the drone source for 1 viewers: ask for that, or stop them" });
  try {
    const cast = await openHttpCast({ base: refusing.url, init: { targetAddressSpace: "local" } });
    assert.match(await cast.ended, /^the goggles ended the cast: the cast runs the drone source/);
  } finally { await refusing.close(); }

  const dropping = await startViewerServer({ dropAfter: 5 });
  try {
    const cast = await openHttpCast({ base: dropping.url });
    const why = await cast.ended;
    assert.match(why, /./);
    assert.equal(dropping.drops, 1);
  } finally { await dropping.close(); }

  const dead = await startViewerServer();
  const base = dead.url;
  await dead.close();
  await assert.rejects(openHttpCast({ base }), /the stream did not open: /);
});

test("the ping and state calls carry no header of their own (no preflight from an https page) and agree with the server", async () => {
  const server = await startViewerServer();
  try {
    const seen: (RequestInit | undefined)[] = [];
    const spy = (async (url: string, init?: RequestInit) => { seen.push(init); return fetch(url, init); }) as unknown as typeof fetch;
    const ping = await pingDevice(server.url, { fetch: spy, init: { targetAddressSpace: "local" } as LocalRequestInit });
    assert.ok(ping.rttMs >= 0 && ping.deviceUs > 0);
    const state = await castState(server.url, { fetch: spy });
    assert.equal(state.app, "screencast");
    assert.ok(seen.every((i) => !i?.headers), "no headers on the requests");
  } finally { await server.close(); }
});

test("the viewer test server closes while a stream is still open", async () => {
  const server = await startViewerServer();
  const abort = new AbortController();
  const cast = await openHttpCast({ base: server.url, signal: abort.signal });
  try {
    const closed = await Promise.race([server.close().then(() => "closed"), sleep(3000).then(() => "hung")]);
    assert.equal(closed, "closed");
  } finally { abort.abort(); void cast.ended; }
});
