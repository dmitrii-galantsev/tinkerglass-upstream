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
