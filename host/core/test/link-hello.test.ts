// The control link's hello and every request are bounded as a whole: with the USB mode on but
// nothing serving the interface (mods stopped or uninstalled) the bulk write itself never
// completes, and a page that waited for it hung at "Reading what's on the goggles" or kept its
// last status because the health poll never counted a failure.
import assert from "node:assert/strict";
import { test } from "node:test";
import { ControlLink, OutdatedGoggles, PROTOCOL, ROLE, frame, type Pipe } from "../src/link.ts";

const never = () => new Promise<never>(() => {});

test("hello gives up when the write never completes", async () => {
  const pipe: Pipe = { send: never, recv: never, close: async () => {} };
  const t0 = Date.now();
  await assert.rejects(new ControlLink(pipe).hello(ROLE.WEB_APP, "test", 200), /write to the control interface never completed/);
  assert.ok(Date.now() - t0 < 1500, "within the timeout, not after it");
});

test("hello gives up when nothing answers after the write", async () => {
  const pipe: Pipe = { send: async () => {}, recv: never, close: async () => {} };
  await assert.rejects(new ControlLink(pipe).hello(ROLE.WEB_APP, "test", 200), /took the hello but did not answer/);
});

test("a status request gives up when the write never completes", async () => {
  const pipe: Pipe = { send: never, recv: never, close: async () => {} };
  const t0 = Date.now();
  await assert.rejects(new ControlLink(pipe).status(200), /did not answer the request in time/);
  assert.ok(Date.now() - t0 < 1500, "within the timeout, not after it");
});

test("a status request gives up when nothing answers after the write", async () => {
  const pipe: Pipe = { send: async () => {}, recv: never, close: async () => {} };
  await assert.rejects(new ControlLink(pipe).status(200), /did not answer the request in time/);
});

test("goggles with an older control protocol are refused: they need an update first", async () => {
  // ServerMessage { welcome { protocol: 1, version: "0.1.1" } }, as tinkerglass 0.1.1 answers
  const welcome = new Uint8Array([0x0a, 9, 0x08, 1, 0x12, 5, ...new TextEncoder().encode("0.1.1")]);
  let sent = false;
  const pipe: Pipe = {
    send: async () => {},
    recv: async () => { if (sent) return never(); sent = true; return frame(welcome); },
    close: async () => {},
  };
  assert.ok(PROTOCOL > 1);
  await assert.rejects(new ControlLink(pipe).hello(ROLE.WEB_APP, "test", 1000),
    (e: OutdatedGoggles) => e instanceof OutdatedGoggles && e.version === "0.1.1" && e.protocol === 1 && /update the goggles first/.test(e.message));
});
