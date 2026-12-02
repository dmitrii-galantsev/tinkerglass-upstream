// The control link's hello and every request are bounded as a whole: with the USB mode on but
// nothing serving the interface (mods stopped or uninstalled) the bulk write itself never
// completes, and a page that waited for it hung at "Reading what's on the goggles" or kept its
// last status because the health poll never counted a failure.
import assert from "node:assert/strict";
import { test } from "node:test";
import { ControlLink, ROLE, type Pipe } from "../src/link.ts";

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
