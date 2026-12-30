// The /screen page's codec and frame-rate picks: what is kept, what is asked of the bridge.
import assert from "node:assert/strict";
import { test } from "node:test";
import { CODEC_KEY, FPS_KEY, loadPicks, savePicks, streamRequest } from "#web/screen-picks.ts";

function memory(init: Record<string, string> = {}) {
  const m = new Map(Object.entries(init));
  return {
    getItem: (k: string) => m.get(k) ?? null,
    setItem: (k: string, v: string) => void m.set(k, v),
    removeItem: (k: string) => void m.delete(k),
    keys: () => [...m.keys()].sort(),
  };
}

test("nothing kept means Auto and an unpicked rate", () => {
  assert.deepEqual(loadPicks(memory()), { codec: "auto", fps: null });
  assert.deepEqual(loadPicks(null), { codec: "auto", fps: null });
});

test("picks are kept per page under the viewer's keys and read back; junk is ignored", () => {
  const s = memory();
  savePicks(s, { codec: "jpeg", fps: 30 });
  assert.deepEqual(s.keys(), [CODEC_KEY, FPS_KEY]);
  assert.deepEqual(loadPicks(s), { codec: "jpeg", fps: 30 });
  savePicks(s, { codec: "auto", fps: null });
  assert.deepEqual(s.keys(), []);
  assert.deepEqual(loadPicks(memory({ [CODEC_KEY]: "vp9", [FPS_KEY]: "24" })), { codec: "auto", fps: null });
});

test("Auto asks for the page's own codec without a pick, 60 fps unless picked", () => {
  assert.deepEqual(streamRequest({ codec: "auto", fps: null }, true), { codec: "h264", pick: false, fps: 60 });
  assert.deepEqual(streamRequest({ codec: "auto", fps: null }, false), { codec: "jpeg", pick: false, fps: 60 });
  assert.deepEqual(streamRequest({ codec: "auto", fps: 30 }, true), { codec: "h264", pick: false, fps: 30 });
});

test("a picked codec is sent with pick, whatever the decoder", () => {
  assert.deepEqual(streamRequest({ codec: "jpeg", fps: null }, true), { codec: "jpeg", pick: true, fps: 60 });
  assert.deepEqual(streamRequest({ codec: "h264", fps: 30 }, false), { codec: "h264", pick: true, fps: 30 });
});
