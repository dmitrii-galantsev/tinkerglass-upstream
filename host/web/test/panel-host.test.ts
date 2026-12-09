import assert from "node:assert/strict";
import { test } from "node:test";
import { validateManifest } from "../../core/src/mod/manifest.ts";
import { isDeclaredPanelAsset, PanelHost, type PanelOperations, type PanelVideo } from "../src/lib/panel-host.ts";

function fixture(openVideo?: () => Promise<PanelVideo>) {
  const manifest = validateManifest({
    schema: 3, id: "alpha", name: "Alpha", version: "1.0.0", summary: "test",
    platforms: { zv902: "1.0.1600" },
    sdk: "^1.0.0", build: { bins: { tool: { src: ["main.c"] } } },
    menu: [{ label: "Tool", run: "tool" }],
    config: { value: { type: "string", label: "Value", default: "" } },
    data: { image: { label: "Image", accept: "image/*", file: "image.jpg", max_kb: 1 } },
    web: { panel: "web/Panel.svelte" },
  });
  const calls: string[] = [];
  let releaseRead: ((bytes: Uint8Array) => void) | undefined;
  const ops: PanelOperations = {
    readAsset: async () => new Uint8Array([3]),
    getStatus: async () => ({ installed: true, version: "1.0.0", running: true }),
    getConfig: async () => ({ value: "saved" }),
    setConfig: async (values) => { calls.push(`config:${values.value}`); },
    readData: async () => new Uint8Array([1, 2]),
    writeData: async (slot) => { calls.push(`write:${slot}`); },
    removeData: async (slot) => { calls.push(`remove:${slot}`); },
    requestRestart: async () => { calls.push("restart"); },
    launch: async (index, args) => { calls.push(`launch:${index}:${args.join(",")}`); },
    openVideo: openVideo ?? (async () => ({
      send: async () => { calls.push("send"); },
      recv: async () => new Promise<Uint8Array>((resolve) => { releaseRead = resolve; }),
      close: async () => { calls.push("close"); },
    })),
  };
  const channel = new MessageChannel();
  const host = new PanelHost(channel.port1, manifest, ops);
  let next = 1;
  const request = (method: string, params: object = {}) => new Promise<Record<string, unknown>>((resolve, reject) => {
    const id = next++;
    const timer = setTimeout(() => {
      channel.port2.removeEventListener("message", listener);
      channel.port2.close();
      reject(new Error(`panel request timed out: ${method}`));
    }, 5000);
    const listener = (event: MessageEvent<Record<string, unknown>>) => {
      if (event.data.id === id) { clearTimeout(timer); channel.port2.removeEventListener("message", listener); resolve(event.data); }
    };
    channel.port2.addEventListener("message", listener);
    channel.port2.start();
    channel.port2.postMessage({ version: 1, id, method, params });
  });

  return { host, port: channel.port2, calls, request, releaseRead: () => releaseRead?.(new Uint8Array([7])) };
}

test("video opened after panel teardown is immediately released", async () => {
  let resolveOpen!: (video: PanelVideo) => void;
  let opened!: () => void;
  const started = new Promise<void>((resolve) => { opened = resolve; });
  const f = fixture(() => {
    opened();
    return new Promise((resolve) => { resolveOpen = resolve; });
  });

  let closed!: () => void;
  const released = new Promise<void>((resolve) => { closed = resolve; });
  try {
    f.port.postMessage({ version: 1, id: 100, method: "video.open", params: {} });
    await started;
    let finished = false;
    const closing = f.host.close().then(() => { finished = true; });
    let finishedAgain = false;
    const closingAgain = f.host.close().then(() => { finishedAgain = true; });
    await new Promise((resolve) => setTimeout(resolve, 5));
    assert.equal(finished, false);
    assert.equal(finishedAgain, false);
    resolveOpen({ send: async () => {}, recv: async () => new Uint8Array(), close: async () => { closed(); } });
    await released;
    await closing;
    await closingAgain;
  } finally { await f.host.close(); f.port.close(); }
});

test("video close waits for a pending open and releases its claim", async () => {
  let resolveOpen!: (video: PanelVideo) => void;
  let opened!: () => void;
  const started = new Promise<void>((resolve) => { opened = resolve; });
  let count = 0;
  const f = fixture(() => {
    if (count++) return Promise.resolve({ send: async () => {}, recv: async () => new Uint8Array(), close: async () => {} });
    opened();
    return new Promise((resolve) => { resolveOpen = resolve; });
  });
  let released = false;
  try {
    const opening = f.request("video.open");
    await started;
    let finished = false;
    const closing = f.request("video.close").then((response) => { finished = true; return response; });
    await new Promise((resolve) => setTimeout(resolve, 5));
    assert.equal(finished, false);
    resolveOpen({ send: async () => {}, recv: async () => new Uint8Array(), close: async () => { released = true; } });
    assert.equal((await opening).ok, false);
    assert.equal((await closing).ok, true);
    assert.equal(released, true);
    assert.equal((await f.request("video.open")).ok, true);
    assert.equal((await f.request("video.close")).ok, true);
  } finally { await f.host.close(); f.port.close(); }
});

test("panel close notification releases video", async () => {
  let closed!: () => void;
  const released = new Promise<void>((resolve) => { closed = resolve; });
  const f = fixture(async () => ({
    send: async () => {}, recv: async () => new Uint8Array(), close: async () => { closed(); },
  }));
  try {
    assert.equal((await f.request("video.open")).ok, true);
    f.port.postMessage({ version: 1, id: 100, method: "panel.close", params: {} });
    await released;
  } finally { await f.host.close(); f.port.close(); }
});

test("panel operations are scoped to declared settings and slots", async () => {
  const f = fixture();
  try {
    assert.deepEqual((await f.request("config.get")).result, { value: "saved" });
    assert.equal((await f.request("config.set", { values: { other: "x" } })).ok, false);
    assert.equal((await f.request("config.set", { values: { value: "new" } })).ok, true);
    assert.equal((await f.request("data.set", { slot: "image", bytes: new Uint8Array(1025) })).ok, false);
    assert.equal((await f.request("data.set", { slot: "../other", bytes: new Uint8Array(1) })).ok, false);
    assert.equal((await f.request("data.set", { slot: "image", bytes: new Uint8Array(1024) })).ok, true);
    assert.equal((await f.request("launch", { index: 1, args: [] })).ok, false);
    assert.equal((await f.request("launch", { index: 0, args: [] })).ok, true);
    assert.equal((await f.request("restart.request")).ok, true);
    assert.deepEqual(f.calls, ["config:new", "write:image", "launch:0:", "restart"]);
  } finally { await f.host.close(); f.port.close(); }
});

test("panel asset access requires a safe path matching manifest globs", () => {
  const manifest = validateManifest({
    schema: 3, id: "alpha", name: "Alpha", version: "1.0.0", summary: "test",
    platforms: { zv902: "1.0.1600" },
    sdk: "^1.0.0", build: { bins: { tool: { src: ["main.c"] } } },
    assets: ["assets/*.dpf", "assets/**/goggles-?.ofa"],
  });
  assert.equal(isDeclaredPanelAsset(manifest, "assets/text-inav.dpf"), true);
  assert.equal(isDeclaredPanelAsset(manifest, "assets/goggles-atkinson.ofa"), false);
  assert.equal(isDeclaredPanelAsset(manifest, "assets/nested/goggles-a.ofa"), true);
  for (const path of ["../secret", "assets/../secret.dpf", "/assets/file.dpf", "assets/file.ofa"])
    assert.equal(isDeclaredPanelAsset(manifest, path), false, path);
});

test("video uses one bounded read and closes on panel teardown", async () => {
  const f = fixture();
  try {
    assert.equal((await f.request("launch", { index: 0, args: ["-1"] })).ok, true);
    assert.equal((await f.request("video.open")).ok, true);
    assert.equal((await f.request("video.open")).ok, false);
    assert.equal((await f.request("video.send", { bytes: new Uint8Array(4 * 1024 * 1024 + 1) })).ok, false);
    const read = f.request("video.recv");
    await new Promise((resolve) => setTimeout(resolve, 10));
    assert.equal((await f.request("video.recv")).ok, false);
    f.releaseRead();
    assert.deepEqual((await read).result, new Uint8Array([7]));
    await f.host.close();
    assert.deepEqual(f.calls, ["launch:0:-1", "close"]);
  } finally { await f.host.close(); f.port.close(); }
});
