// tg dev stack gui: the stack commands as one page on 127.0.0.1. The server holds no logic of its
// own: every read and every operation is a `tg` command it starts (`--json` where it needs the
// result), one operation at a time, its output kept for the page to poll. Only this machine's
// browser on this origin may call it: the Host and Origin headers are checked and every /api call
// carries the token the page was served with. The goggles are touched only by an operation the
// page asked for.
import { spawn, type ChildProcess } from "node:child_process";
import { randomBytes, timingSafeEqual } from "node:crypto";
import { readFileSync } from "node:fs";
import { createServer, type IncomingMessage, type Server, type ServerResponse } from "node:http";
import type { AddressInfo } from "node:net";
import { join } from "node:path";

export interface GuiOptions {
  port?: number;
  /** how to start tg (tests: a stand-in) */
  tg?: string[];
}

interface Op {
  id: number; kind: string; title: string; lines: string[]; running: boolean; code: number | null; cancelled: boolean; result?: unknown; started: number; ended?: number;
}
interface Run { code: number; out: string; json: Record<string, unknown> | null }
type Body = Record<string, unknown>;

const ID = /^[a-z][a-z0-9_]{1,31}$/, SHA = /^[0-9a-f]{40}$/, GOGGLES = /^(?:[a-f0-9]{4}|t:[1-9]\d*)$/;
const MAX_LINES = 4000;

export function gui(root: string, opts: GuiOptions = {}): Server {
  const tg = opts.tg ?? [process.execPath, join(root, "bin/tg.js")];
  const token = randomBytes(24).toString("hex"), nonce = randomBytes(12).toString("base64");
  const page = readFileSync(join(import.meta.dirname, "stack-gui.html"), "utf8").replaceAll("__TOKEN__", token).replaceAll("__NONCE__", nonce);
  let op: Op | null = null, child: ChildProcess | null = null, seq = 0;
  let check: { at: number; steps: unknown } | null = null, goggles: Body[] | null = null;
  const pending: { try?: Body; install?: Body } = {};
  const cache = new Map<string, { at: number; value: Promise<Run> }>();

  /** One tg command to its end. `sink`: its lines as they come ({"log": ...} lines of --json commands become plain lines). */
  const run = (args: string[], sink?: (line: string) => void, hold?: (c: ChildProcess | null) => void): Promise<Run> => new Promise((done) => {
    const c = spawn(tg[0], [...tg.slice(1), ...args], { cwd: root, stdio: ["ignore", "pipe", "pipe"] });
    hold?.(c);
    let out = "", rest = "", last: Record<string, unknown> | null = null;
    const feed = (chunk: Buffer) => {
      out += chunk;
      const lines = (rest + chunk).split("\n");
      rest = lines.pop()!;
      for (const line of lines) {
        let j: Record<string, unknown> | null = null;
        if (line.startsWith("{")) try { j = JSON.parse(line) as Record<string, unknown>; } catch { j = null; }
        if (j && typeof j.log === "string" && Object.keys(j).length === 1) sink?.(j.log);
        else if (j) last = j;
        else if (line) sink?.(line);
      }
    };
    c.stdout.on("data", feed);
    c.stderr.on("data", feed);
    c.on("error", (e) => { hold?.(null); done({ code: 127, out: String(e), json: { ok: false, error: `cannot start ${tg[0]}: ${e.message}` } }); });
    c.on("close", (code) => { hold?.(null); if (rest) feed(Buffer.from("\n")); done({ code: code ?? 1, out, json: last }); });
  });
  const read = (key: string, ttlMs: number, args: string[]) => {
    const hit = cache.get(key);
    if (hit && Date.now() - hit.at < ttlMs) return hit.value;
    const value = run(args);
    cache.set(key, { at: Date.now(), value });
    return value;
  };

  type Step = (say: (s: string) => void) => Promise<unknown>;
  function start(kind: string, title: string, steps: Step): Op {
    const o: Op = { id: ++seq, kind, title, lines: [], running: true, code: null, cancelled: false, started: Date.now() };
    op = o;
    const say = (s: string) => { o.lines.push(...s.split("\n")); if (o.lines.length > MAX_LINES) o.lines.splice(0, o.lines.length - MAX_LINES); };
    steps(say).then((result) => { o.result = result; o.code = 0; }, (e: Error) => { say(o.cancelled ? "cancelled" : `error: ${e.message}`); o.code = 1; })
      .finally(() => { o.running = false; o.ended = Date.now(); cache.clear(); if (/^(refresh|bump|bump-all|undo)$/.test(kind)) check = null; });
    return o;
  }
  /** One command of an operation: its line is shown, a failure ends the operation with tg's own error. */
  const step = async (say: (s: string) => void, args: string[]): Promise<Record<string, unknown>> => {
    say(`$ tg ${args.join(" ")}`);
    const r = await run(args, say, (c) => { child = c; });
    if (op?.cancelled) throw new Error("cancelled");
    if (r.code !== 0 && !(r.json && Array.isArray(r.json.steps))) throw new Error(typeof r.json?.error === "string" ? r.json.error : `tg exited ${r.code}`);
    return r.json ?? {};
  };

  const str = (b: Body, k: string, re: RegExp) => { const v = b[k]; if (typeof v !== "string" || !re.test(v)) throw new Error(`bad ${k}`); return v; };
  const pair = (b: Body) => {
    const g = str(b, "goggles", GOGGLES);
    if (!goggles?.some((x) => x.id === g || `t:${x.transportId}` === g)) throw new Error("find the goggles first");
    return ["--goggles", g];
  };
  /** platform | {id, local: path} | {id, fork: branch} as the bump and push commands name it */
  const target = (b: Body): string[] => {
    if (b.target === "platform") return ["platform"];
    const t = b.target as Body, id = str(t, "id", ID);
    if (typeof t.local === "string" && t.local.startsWith("/")) return [id, "local", t.local];
    if (typeof t.fork === "string" && /^[\w./-]+$/.test(t.fork)) return [id, "fork", t.fork];
    throw new Error("bad target");
  };
  const ids = async () => ((await run(["dev", "stack", "--json"])).json?.mods as { id: string; off: boolean }[]).filter((m) => !m.off).map((m) => m.id);

  const ops: Record<string, (b: Body) => [string, Step]> = {
    check: () => ["Check for updates", async (say) => { const r = await step(say, ["dev", "stack", "refresh", "--dry-run", "--json"]); check = { at: Date.now(), steps: r.steps }; return r; }],
    refresh: () => ["Refresh", (say) => step(say, ["dev", "stack", "refresh", "--json"])],
    build: () => ["Build", (say) => step(say, ["dev", "build", "--experimental"])],
    goggles: () => ["Find goggles", async (say) => { const r = await step(say, ["goggles", "--json"]); goggles = (r.goggles as Body[]) ?? []; say(`${goggles.length} pair(s)`); return r; }],
    "try-preview": (b) => { const g = pair(b); return ["Preview a try in RAM", async (say) => {
      const mods = await ids(), r = await step(say, [...g, "dev", "push", ...mods, "--preview", "--json"]);
      pending.try = { goggles: g[1], mods, confirm: r.confirm, changes: r.changes, warnings: r.warnings };
      return r;
    }]; },
    try: (b) => {
      const p = pending.try;
      if (!p || p.confirm !== str(b, "confirm", /^[0-9a-f]{64}$/)) throw new Error("preview first: the confirmation does not match the last preview");
      return ["Try in RAM", async (say) => { delete pending.try; return step(say, ["--goggles", p.goggles as string, "dev", "push", ...(p.mods as string[]), `--confirm=${p.confirm}`]); }];
    },
    "install-plan": (b) => { const g = pair(b); return ["Plan an install", async (say) => {
      const packed = await step(say, ["dev", "stack", "pack", "--json"]);
      const files = ["--bundle=" + packed.core, ...(packed.mods as { zip: string }[]).map((m) => m.zip)];
      const r = await step(say, [...g, "mod", "plan", ...files, "--json"]);
      pending.install = { goggles: g[1], files, confirm: r.confirm, changes: r.changes, warnings: r.warnings, platform: r.platform, bootStart: r.bootStart };
      return r;
    }]; },
    install: (b) => {
      const p = pending.install;
      if (!p || p.confirm !== str(b, "confirm", /^[0-9a-f]{64}$/)) throw new Error("plan first: the confirmation does not match the last plan");
      return ["Install", async (say) => { delete pending.install; return step(say, ["--goggles", p.goggles as string, "mod", "apply", ...(p.files as string[]), `--confirm=${p.confirm}`]); }];
    },
    "end-try": (b) => { const g = pair(b); return ["End the try", (say) => step(say, [...g, "dev", "push", "--undo"])]; },
    rollback: (b) => { const g = pair(b); return ["Roll back the install", (say) => step(say, [...g, "rollback"])]; },
    bump: (b) => { const t = target(b); return [`Bump ${t.slice(0, 2).join(" ")}`, (say) => step(say, ["dev", "stack", "bump", ...t, "--json"])]; },
    "bump-all": () => ["Bump all", (say) => step(say, ["dev", "stack", "bump", "all", "--json"])],
    push: (b) => { const t = target(b), c = str(b, "confirm", SHA); return [`Push ${t.slice(0, 2).join(" ")}`, (say) => step(say, ["dev", "stack", "push", ...t, `--confirm=${c}`, "--json"])]; },
    undo: (b) => {
      const n = Number(b.n), c = typeof b.confirm === "string" && SHA.test(b.confirm) ? [`--confirm=${b.confirm}`] : [];
      if (!Number.isInteger(n) || n < 1) throw new Error("bad n");
      return [`Undo bump ${n}`, (say) => step(say, ["dev", "stack", "undo", String(n), ...c, "--json"])];
    },
  };
  /** Quick changes of this machine's choices: not while an operation runs, which may be building from them. */
  const edits: Record<string, (b: Body) => string[]> = {
    pick: (b) => {
      const id = str(b, "id", ID), c = b.choice as Body, kind = str(c, "kind", /^(release|tree|tag|pr|branch|local)$/);
      return ["dev", "stack", "pick", id, kind, ...(kind === "tag" ? [str(c, "ref", /^v\d+\.\d+\.\d+$/)] : kind === "pr" ? [String(Number(c.number))]
        : kind === "branch" ? [str(c, "url", /^[\w./:@-]+$/), str(c, "ref", /^[\w./-]+$/)] : kind === "local" ? [str(c, "path", /^\//)] : []), "--json"];
    },
    off: (b) => ["dev", "stack", "off", str(b, "id", ID), ...(b.off ? [] : ["--undo"]), "--json"],
    merge: (b) => ["dev", "stack", "bump", "--merge", str(b, "id", ID), b.on ? "on" : "off", "--json"],
  };

  const send = (res: ServerResponse, status: number, body: unknown) => {
    res.writeHead(status, { "content-type": "application/json", "cache-control": "no-store" });
    res.end(JSON.stringify(body));
  };
  const answer = async (res: ServerResponse, r: Promise<Run>) => {
    const { code, json, out } = await r;
    send(res, json ? 200 : 502, json ?? { ok: false, error: out.trim().split("\n").at(-1) || `tg exited ${code}` });
  };
  const snapshot = (since: number) => op && { id: op.id, kind: op.kind, title: op.title, running: op.running, code: op.code, cancelled: op.cancelled,
    started: op.started, ended: op.ended, total: op.lines.length, lines: op.lines.slice(since), ...(op.running ? {} : { result: op.result }) };

  async function api(req: IncomingMessage, res: ServerResponse, url: URL): Promise<void> {
    const q = url.searchParams, path = url.pathname;
    if (req.method === "GET") {
      if (path === "/api/state") {
        const s = await run(["dev", "stack", "--json"]);
        return send(res, 200, { stack: s.json ?? { ok: false, error: s.out.trim().split("\n").at(-1) }, op: snapshot(Number(q.get("since")) || 0), check, goggles, pending });
      }
      if (path === "/api/op") return send(res, 200, { op: snapshot(Number(q.get("since")) || 0) });
      if (path === "/api/sources" && ID.test(q.get("id") ?? ""))
        return answer(res, q.has("hint") ? run(["dev", "stack", "sources", q.get("id")!, "--hint", "--json"]) : read(`sources ${q.get("id")}`, 120_000, ["dev", "stack", "sources", q.get("id")!, "--json"]));
      if (path === "/api/platform") return answer(res, read("platform", 120_000, ["dev", "stack", "platform", "--json"]));
      if ((path === "/api/diff" || path === "/api/hint") && (q.get("key") === "platform" || ID.test(q.get("key") ?? "")) && SHA.test(q.get("ours") ?? "") && SHA.test(q.get("theirs") ?? ""))
        return answer(res, read(`${path} ${q.get("key")} ${q.get("ours")} ${q.get("theirs")}`, 3_600_000, ["dev", "stack", path.slice(5), q.get("key")!, q.get("ours")!, q.get("theirs")!, "--json"]));
      return send(res, 404, { ok: false, error: "no such thing" });
    }
    if (req.method !== "POST") return send(res, 405, { ok: false, error: "GET or POST" });
    let text = "";
    for await (const chunk of req) { text += chunk; if (text.length > 65536) return send(res, 413, { ok: false, error: "too long" }); }
    const body = JSON.parse(text || "{}") as Body;
    if (path === "/api/cancel") {
      if (op?.running) { op.cancelled = true; child?.kill("SIGTERM"); }
      return send(res, 200, { ok: true });
    }
    if (op?.running) return send(res, 409, { ok: false, error: `${op.title} is running` });
    if (path === "/api/op") {
      const make = ops[String(body.kind)];
      if (!make) return send(res, 400, { ok: false, error: "no such operation" });
      const [title, steps] = make(body);
      return send(res, 200, { ok: true, op: { id: start(String(body.kind), title, steps).id } });
    }
    const edit = edits[path.slice(5)];
    if (!edit) return send(res, 404, { ok: false, error: "no such thing" });
    const r = await run(edit(body));
    cache.clear();
    return send(res, r.json?.ok ? 200 : 400, r.json ?? { ok: false, error: r.out.trim().split("\n").at(-1) });
  }

  return createServer((req, res) => {
    const port = (req.socket.address() as AddressInfo).port;
    const hosts = [`127.0.0.1:${port}`, `localhost:${port}`];
    const url = new URL(req.url ?? "/", `http://127.0.0.1:${port}`);
    // a page of another site reaches this port only under another Host (DNS rebinding) or with an Origin of its own
    if (!hosts.includes(req.headers.host ?? "") || (req.headers.origin !== undefined && !hosts.map((h) => `http://${h}`).includes(req.headers.origin)))
      return send(res, 403, { ok: false, error: "this page is for this machine only" });
    if (!url.pathname.startsWith("/api/")) {
      if (url.pathname !== "/") return send(res, 404, { ok: false, error: "no such thing" });
      res.writeHead(200, { "content-type": "text/html; charset=utf-8", "cache-control": "no-store", "referrer-policy": "no-referrer", "x-frame-options": "DENY", "x-content-type-options": "nosniff",
        "content-security-policy": `default-src 'none'; script-src 'nonce-${nonce}'; style-src 'nonce-${nonce}'; connect-src 'self'; img-src data:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'` });
      return res.end(page);
    }
    const given = Buffer.from(String(req.headers["x-tg-token"] ?? "")), want = Buffer.from(token);
    if (given.length !== want.length || !timingSafeEqual(given, want)) return send(res, 403, { ok: false, error: "reload the page" });
    api(req, res, url).catch((e: Error) => send(res, 400, { ok: false, error: e.message }));
  });
}

export function serve(root: string, opts: GuiOptions = {}): Promise<string> {
  const server = gui(root, opts);
  return new Promise((done, failed) => {
    server.on("error", failed);
    server.listen(opts.port ?? 0, "127.0.0.1", () => done(`http://127.0.0.1:${(server.address() as AddressInfo).port}/`));
  });
}
