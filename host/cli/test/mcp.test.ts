// tg mcp speaks MCP on stdio before any goggles are involved: initialize, versions and the tool list.
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { dirname, join, resolve } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");

test("tg mcp answers initialize and tools/list, one JSON message per line", () => {
  const input = [
    { jsonrpc: "2.0", id: 1, method: "initialize", params: { protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "t", version: "1" } } },
    { jsonrpc: "2.0", method: "notifications/initialized" },
    { jsonrpc: "2.0", id: 2, method: "tools/list" },
    { jsonrpc: "2.0", id: 3, method: "nope" },
    { jsonrpc: "2.0", id: 4, method: "initialize", params: { protocolVersion: "1999-01-01" } },
  ].map((m) => JSON.stringify(m)).join("\n") + "\nnull\n[1]\n{broken\n" + JSON.stringify({ jsonrpc: "2.0", id: 5, method: "ping" }) + "\n";
  const r = spawnSync(process.execPath, ["--import", "tsx", join(ROOT, "host/cli/src/main.ts"), "mcp"], { input, encoding: "utf8", cwd: ROOT, timeout: 30000 });
  assert.equal(r.status, 0, r.stderr);
  const msgs = r.stdout.trim().split("\n").map((l) => JSON.parse(l));
  assert.deepEqual(msgs.map((m) => m.id), [1, 2, 3, 4, null, null, null, 5], "a line that is no request gets an error and the server goes on");
  assert.deepEqual(msgs.slice(4, 7).map((m) => m.error.code), [-32600, -32600, -32700]);
  assert.equal(msgs[0].result.protocolVersion, "2025-06-18");
  assert.ok(msgs[0].result.capabilities.tools);
  const names = msgs[1].result.tools.map((t: { name: string }) => t.name);
  for (const n of ["ui_state", "ui_go", "ui_set", "ui_press", "ui_expect", "snap", "status", "logs", "config_get", "config_set"]) assert.ok(names.includes(n), n);
  assert.equal(msgs[2].error.code, -32601);
  assert.equal(msgs[3].result.protocolVersion, "2025-06-18", "a version it does not speak is not echoed");
  for (const t of msgs[1].result.tools) assert.ok(!("allow" in t.inputSchema.properties), `${t.name}: no per-call allow`);
});

test("key_press needs --allow-keys; every press goes in one command, with no sendevent", async () => {
  const { mcpServer } = await import("../src/mcp.ts");
  const commands: string[] = [];
  const dev = { label: "stub", sh: async (c: string) => { commands.push(c); return { out: "", code: 0 }; } };
  const call = (s: ReturnType<typeof mcpServer>, args: object) => s.handle({ jsonrpc: "2.0", id: 1, method: "tools/call", params: { name: "key_press", arguments: args } });
  const link = { g: { device: () => dev, link: { close: async () => {} } } };
  const closed = mcpServer(async () => link as never, { allow: [], allowConfig: false });
  const refused = await call(closed, { keys: ["BACK"] }) as { result: { isError?: boolean; content: { text: string }[] } };
  assert.ok(refused.result.isError); assert.match(refused.result.content[0].text, /--allow-keys/);
  assert.deepEqual(commands, []);
  const open = mcpServer(async () => link as never, { allow: [], allowConfig: false, allowKeys: true });
  await call(open, { keys: ["back", "BACK"], gap_ms: 100 });
  assert.equal(commands.length, 1); assert.doesNotMatch(commands[0], /sendevent/); assert.match(commands[0], /zz 0\.100/);
  await call(open, { keys: ["OK"] });
  assert.doesNotMatch(commands[1], /sendevent/); assert.match(commands[1], /k_OK_1 && zz 0\.100 && k_OK_0/);
  const bad = await call(open, { keys: ["NOPE"] }) as { result: { isError?: boolean } };
  assert.ok(bad.result.isError);
});

test("config_set uses the connected session's reload only for non-live settings", async () => {
  const { mcpServer } = await import("../src/mcp.ts");
  let reloads = 0;
  const g = {
    device: () => ({}), readFile: async () => null,
    setConfig: async (_mod: string, config: Record<string, string>) => ({ config, reload: "restart" in config }),
  };
  const server = mcpServer(async () => ({ g: g as never, reload: async () => {
    reloads++;
    return { ok: true, status: null };
  } }), { allow: [], allowConfig: true });
  for (const key of ["live", "restart"]) {
    const reply = await server.handle({ id: 1, method: "tools/call", params: {
      name: "config_set", arguments: { mod: "example", values: { [key]: "1" } },
    } });
    assert.ok(reply && !(reply.result as { isError?: boolean }).isError);
    assert.equal(reloads, key === "restart" ? 1 : 0);
  }
});

test("--goggles without its name is refused, and a name in the command's place says where it goes", () => {
  const run = (...args: string[]) => spawnSync(process.execPath, ["--import", "tsx", join(ROOT, "host/cli/src/main.ts"), "--json", ...args], { encoding: "utf8", cwd: ROOT, timeout: 30000 });
  const lost = JSON.parse(run("--goggles", "--json", "c0de", "nosuch").stdout);
  assert.match(lost.error, /option '--goggles <name>' argument missing/);
  const placed = JSON.parse(run("c0de", "status").stdout);
  assert.match(placed.error, /--goggles=c0de/);
});
