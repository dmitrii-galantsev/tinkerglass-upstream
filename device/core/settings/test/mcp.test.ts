// tg mcp against the console built for the host (rig.ts): what a client may not grant itself, and a
// device that drops off USB mid-session.
import assert from "node:assert/strict";
import { existsSync, rmSync } from "node:fs";
import { join } from "node:path";
import { linuxC } from "../../../../host/testing.ts";
import { device } from "../../../../host/core/src/contract.ts";
import { UiDriver } from "../../../../host/core/src/ui.ts";
import { mcpServer } from "../../../../host/cli/src/mcp.ts";
import { tmpDir } from "../../../../host/leftovers.ts";
import { buildConsole, Rig } from "./rig.ts";

const { after, before, test } = linuxC;

const TMP = tmpDir("uimcp-");
const BIN = join(TMP, "tinkerglass_settings");
before(() => buildConsole(BIN));
after(() => rmSync(TMP, { recursive: true, force: true }));

type Reply = { result: { content: { type: string; text: string }[]; isError?: boolean } };
let id = 0;
const call = async (s: ReturnType<typeof mcpServer>, name: string, args: Record<string, unknown> = {}) =>
  ((await s.handle({ jsonrpc: "2.0", id: ++id, method: "tools/call", params: { name, arguments: args } })) as Reply).result;

async function withServer(fn: (rig: Rig, s: ReturnType<typeof mcpServer>) => Promise<void>, opts = { allow: [] as string[], allowConfig: false }) {
  const rig = new Rig(TMP, BIN);
  let connects = 0;
  // the control link as tg mcp gets it: the rig's device behind it
  const s = mcpServer(async () => { connects++; return { g: { device: () => rig.dev, link: { close: async () => {} } } } as never; }, opts);
  try {
    await new UiDriver(rig.transport).open("core.settings");
    await fn(rig, s);
    assert.ok(connects <= 1, "one connection for the whole session");
  } finally {
    await s.close();
    await rig.stop();
  }
}

test("a client cannot allow itself a dangerous row: allow is a start flag only", async () => {
  await withServer(async (rig, s) => {
    const go = await call(s, "ui_go", { path: "System" });
    assert.notEqual(go.isError, true, go.content[0].text);
    const select = await call(s, "ui_select", { row: "Reboot" });
    assert.notEqual(select.isError, true, select.content[0].text);
    const r = await call(s, "ui_press", { keys: ["OK"], allow: ["Reboot"] });
    assert.equal(r.isError, true);
    assert.match(r.content[0].text, /refused: "Reboot" is marked dangerous/);
    assert.ok(!existsSync(rig.run(device.files.power_req)));
  });
  await withServer(async (_rig, s) => {
    await call(s, "ui_go", { path: "System/Reboot" });
    await call(s, "ui_press", { keys: ["OK"] });
    assert.match((await call(s, "ui_state")).content[0].text, /modal dialog: Reboot the goggles\?/);
  }, { allow: ["Reboot"], allowConfig: false });
});

test("config_set is refused unless the server was started with --allow-config", async () => {
  await withServer(async (rig, s) => {
    const r = await call(s, "config_set", { mod: "level", values: { volume: 50 } });
    assert.equal(r.isError, true);
    assert.match(r.content[0].text, /--allow-config/);
    assert.equal(rig.conf("level"), "");
  });
});

test("the session survives the goggles dropping off USB: the cached device reconnects", async () => {
  await withServer(async (rig, s) => {
    await call(s, "ui_go", { path: "Mods/Level" });
    rig.lose = { match: /done=0/ };
    const r = await call(s, "ui_set", { row: "Volume", value: "50" });
    assert.notEqual(r.isError, true, r.content[0].text);
    assert.match(rig.conf("level"), /volume=50/);
    rig.lose = { match: /@@state/, before: true };
    assert.match((await call(s, "ui_expect", { predicate: "row:Volume=50" })).content[0].text, /^ok/);
    assert.ok(rig.reconnects >= 2);
  });
});

test("closing the server withdraws the state request", async () => {
  const rig = new Rig(TMP, BIN);
  const s = mcpServer(async () => ({ g: { device: () => rig.dev, link: { close: async () => {} } } }) as never, { allow: [], allowConfig: false });
  try {
    await rig.transport.launch("core.settings");
    await call(s, "ui_state");
    assert.ok(existsSync(rig.run(device.files.ui_state_req)));
    await s.close();
    assert.ok(!existsSync(rig.run(device.files.ui_state_req)));
  } finally { await rig.stop(); }
});
