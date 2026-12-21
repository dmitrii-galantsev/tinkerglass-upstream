// `tg mcp`: tg ui's commands and a few device commands as an MCP server on stdio (JSON-RPC 2.0, one
// message per line). What may change the goggles beyond the console is fixed when it starts: OK on a
// row marked dangerous (--allow=<label>), config writes (--allow-config) and raw keys (--allow-keys); a client
// cannot grant them.
import { createInterface } from "node:readline";
import { device } from "../../core/src/contract.ts";
import { retrying, type Device } from "../../core/src/device.ts";
import { pressKeys, isKey, type KeyName } from "../../core/src/input.ts";
import type { LinkGoggles } from "../../core/src/goggles.ts";
import { reloadSession } from "../../core/src/install.ts";
import { encodePng } from "../../core/src/png.ts";
import { screenshot } from "../../core/src/screen.ts";
import { deviceTransport, describeUi, runUiCommand, runUiScript, tokenize, UiDriver } from "../../core/src/ui.ts";
import { openGoggles } from "./commands.ts";
import { changeConfig } from "./config-cmd.ts";
import { act, csv, deviceOptions, type DeviceOpts, program } from "./registry.ts";

type Json = Record<string, unknown>;

/** Newest first; a client asking for another gets the newest. */
export const MCP_VERSIONS = ["2025-06-18", "2025-03-26", "2024-11-05"];

const str = { type: "string" };
const TOOLS: { name: string; description: string; props: Json; required?: string[] }[] = [
  { name: "ui_state", description: "What the goggles' console shows: path, focus, rows with values, the selected row, any modal.", props: {} },
  { name: "ui_open", description: "Open an app if it is not open: the console, or a menu entry's program (app: \"<run>\").", props: { app: str } },
  { name: "ui_close", description: "Back to the rail and close the console.", props: {} },
  { name: "ui_go", description: "Navigate by labels, e.g. \"Mods/Background\" (tab, then OK on each row that opens a page; a last row of another kind is only selected).", props: { path: str }, required: ["path"] },
  { name: "ui_select", description: "Select a row of the content, or an option of an open list or dialog.", props: { row: str }, required: ["row"] },
  { name: "ui_set", description: "Set a row (toggle, choice, slider, picker) to a value and check it.", props: { row: str, value: str }, required: ["row", "value"] },
  { name: "ui_press", description: `Press keys (${Object.keys(device.keys).join(", ")}), each acknowledged by the app.`, props: { keys: { type: "array", items: str } }, required: ["keys"] },
  { name: "ui_back", description: "Back: closes a modal, leaves a page (applying its edits) or returns to the rail.", props: {} },
  { name: "ui_expect", description: "Check a predicate, e.g. \"path=Settings/Background row:Screensaver=Background\".", props: { predicate: str }, required: ["predicate"] },
  { name: "ui_wait", description: "Wait until a predicate holds.", props: { predicate: str, timeout_ms: { type: "number" } }, required: ["predicate"] },
  { name: "ui_run", description: "Run a script: one tg ui command per line; stops at the first failure.", props: { script: str }, required: ["script"] },
  { name: "snap", description: "Screenshot of the goggles' UI (PNG).", props: { scale: { type: "number", description: "1, 2 or 4" } } },
  { name: "status", description: "What is installed and running (tgd status).", props: {} },
  { name: "logs", description: "The last lines of tinkerglass's log.", props: { lines: { type: "number" } } },
  { name: "config_get", description: "A mod's settings.", props: { mod: str }, required: ["mod"] },
  { name: "config_set", description: "Change a mod's settings and/or remove keys (unset: they read as their default); a change that is not live reloads the mods. Only when the server was started with --allow-config.", props: { mod: str, values: { type: "object" }, unset: { type: "array", items: str } }, required: ["mod"] },
  { name: "key_press", description: `Raw button presses (${Object.keys(device.keys).join(", ")}) for screens that are not the console (DJI's UI, a mod's own view), not acknowledged. gap_ms: from one release to the next press (default 250; 100 makes a double press). Only when the server was started with --allow-keys.`, props: { keys: { type: "array", items: str }, hold_ms: { type: "number" }, gap_ms: { type: "number" } }, required: ["keys"] },
];

export interface McpOptions {
  allow: string[];
  allowConfig: boolean;
  /** key_press: raw keys pass no dangerous-row check, so they are the server owner's choice */
  allowKeys?: boolean;
}

/** One server; `connect` opens the control link on the first tool call and again after the link went. */
export function mcpServer(connect: () => Promise<LinkGoggles>, opts: McpOptions) {
  let g: LinkGoggles | null = null;
  let dev: Device | null = null;
  let ui: UiDriver | null = null;
  const goggles = async () => (g ??= await connect());
  const conn = async () => (dev ??= (await goggles()).device(async () => (g = await connect())));
  const text = (s: string, isError = false): Json => ({ content: [{ type: "text", text: s }], ...(isError ? { isError } : {}) });
  const onDev = async <T>(fn: (d: Device) => Promise<T>) => { const d = await conn(); return retrying(d, () => fn(d), 4); };

  async function call(name: string, p: Json): Promise<Json> {
    if (name === "config_set" && !opts.allowConfig) return text("refused: config writes need the server started with --allow-config", true);
    if (name === "key_press" && !opts.allowKeys) return text("refused: raw keys need the server started with --allow-keys", true);
    if (name === "key_press") {
      const keys = ((p.keys as string[]) ?? []).map((k) => String(k).toUpperCase());
      const bad = keys.filter((k) => !isKey(k));
      if (!keys.length || bad.length) return text(`keys: ${Object.keys(device.keys).join(", ")}${bad.length ? `; unknown: ${bad.join(", ")}` : ""}`, true);
      await onDev((x) => pressKeys(x, keys as KeyName[], { holdMs: p.hold_ms === undefined ? undefined : Number(p.hold_ms), gapMs: p.gap_ms === undefined ? undefined : Number(p.gap_ms), oneProcess: true }));
      return text(`pressed ${keys.join(" ")}`);
    }
    const d = await conn();
    ui ??= new UiDriver(deviceTransport(d), { allow: opts.allow });
    ui.state = null;   // the goggles may have changed between calls (keys by hand, a timeout)
    const cmd = async (argv: string[]) => text(await runUiCommand(ui!, argv));
    switch (name) {
      case "ui_state": return cmd(["state"]);
      case "ui_open": return cmd(["open", ...(p.app ? [String(p.app)] : [])]);
      case "ui_close": return cmd(["close"]);
      case "ui_back": return cmd(["back"]);
      case "ui_go": return cmd(["go", String(p.path)]);
      case "ui_select": return cmd(["select", String(p.row)]);
      case "ui_set": return cmd(["set", String(p.row), String(p.value)]);
      case "ui_press": return cmd(["press", ...((p.keys as string[]) ?? []).map(String)]);
      case "ui_expect": return cmd(["expect", ...tokenize(String(p.predicate))]);
      case "ui_wait": return cmd(["wait", ...tokenize(String(p.predicate)), ...(p.timeout_ms ? [`--timeout=${Number(p.timeout_ms)}`] : [])]);
      case "ui_run": {
        const lines: string[] = [];
        const steps = await runUiScript(ui, String(p.script), (s) => lines.push(s));
        return text(`${lines.join("\n")}\n${describeUi(ui.state)}`, !steps.every((s) => s.ok));
      }
      case "snap": {
        const shot = await onDev((x) => screenshot(x, { scale: Number(p.scale ?? 2) }));
        return { content: [{ type: "image", mimeType: "image/png", data: Buffer.from(encodePng(shot.w, shot.h, shot.rgba)).toString("base64") }] };
      }
      case "status": return text(JSON.stringify(await (await goggles()).status(), null, 1));
      case "logs": return text(await (await goggles()).log(Number(p.lines ?? 100)));
      case "config_get": return text(JSON.stringify(await (await goggles()).getConfig(String(p.mod))));
      case "config_set": {
        const values = Object.fromEntries(Object.entries((p.values ?? {}) as Json).map(([k, v]) => [k, String(v)]));
        const unset = ((p.unset as string[]) ?? []).map(String);
        if (!Object.keys(values).length && !unset.length) return text("nothing to change: give values and/or unset", true);
        const link = await goggles();
        const r = await changeConfig(link, String(p.mod), values, unset, (c) => link.link.shellExec(c, 30_000));
        const notLive = r.reload ? [...Object.keys(values), ...r.removed].filter((k) => !r.schema?.[k]?.live) : [];
        if (r.reload) {
          const s = await reloadSession(link, { log: () => {} });
          if (!s.ok) return text("the settings are saved, but the mods did not come back after the reload (tg logs)", true);
        }
        return text(JSON.stringify({ config: r.config, reload: r.reload, removed: r.removed, notLive }));
      }
    }
    throw new Error(`unknown tool ${name}`);
  }

  return {
    async handle(m: Json): Promise<Json | null> {
      const id = m.id, params = (m.params ?? {}) as Json;
      if (id === undefined) return null;   // notifications
      const ok = (result: Json) => ({ jsonrpc: "2.0", id, result });
      switch (m.method) {
        case "initialize": {
          const want = String(params.protocolVersion ?? "");
          return ok({ protocolVersion: MCP_VERSIONS.includes(want) ? want : MCP_VERSIONS[0], capabilities: { tools: {} },
            serverInfo: { name: "tinkerglass", version: "1" } });
        }
        case "ping": return ok({});
        case "tools/list":
          return ok({ tools: TOOLS.map((t) => ({ name: t.name, description: t.description, inputSchema: { type: "object", properties: t.props, required: t.required ?? [] } })) });
        case "tools/call":
          try { return ok(await call(String(params.name), (params.arguments ?? {}) as Json)); }
          catch (e) { return ok(text(e instanceof Error ? e.message : String(e), true)); }
      }
      return { jsonrpc: "2.0", id, error: { code: -32601, message: `unknown method ${String(m.method)}` } };
    },
    /** withdraw the UI state request */
    async close() { await ui?.end().catch(() => {}); await g?.link.close().catch(() => {}); },
  };
}

deviceOptions(program.command("mcp").description("an MCP server on stdio with tg ui's commands, snap, status, logs and config for agents"))
  .option("--allow <labels>", "dangerous rows or dialogs OK may press (comma-separated)", csv)
  .option("--allow-config", "let config_set write")
  .option("--allow-keys", "let key_press send raw keys")
  .action(act<DeviceOpts & { allow?: string[]; allowConfig?: boolean; allowKeys?: boolean }>(async ({ opts }) => {
    const server = mcpServer(() => openGoggles(opts), { allow: opts.allow ?? [], allowConfig: !!opts.allowConfig, allowKeys: !!opts.allowKeys });
    const send = (m: Json) => process.stdout.write(JSON.stringify(m) + "\n");
    for await (const line of createInterface({ input: process.stdin })) {
      if (!line.trim()) continue;
      let m: unknown;
      try { m = JSON.parse(line); } catch { send({ jsonrpc: "2.0", id: null, error: { code: -32700, message: "parse error" } }); continue; }
      if (typeof m !== "object" || m === null || Array.isArray(m)) { send({ jsonrpc: "2.0", id: null, error: { code: -32600, message: "not a request object" } }); continue; }
      const r = await server.handle(m as Json);
      if (r) send(r);
    }
    await server.close();
  }));
