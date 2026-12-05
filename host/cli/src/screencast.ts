import { spawn } from "node:child_process";
import { createWriteStream } from "node:fs";
import { connect, createServer, type Socket } from "node:net";
import { Writable } from "node:stream";
import { device } from "../../core/src/contract.ts";
import { Role, type Pipe } from "../../core/src/link.ts";
import { discover, DISCOVERY_PORT } from "./discover.ts";
import { startCast, type Cast } from "../../../mods/screencast/web/cast.ts";
import { Health, healthLine } from "../../../mods/screencast/web/health.ts";
import { PIXFMT, type Info, type Want } from "../../../mods/screencast/web/wire.ts";

export interface ScreencastOpts {
  want: Want;
  sink: "ffplay" | "stdout" | "file" | "tcp";
  file?: string;
  port?: number;
  host?: string;
  discover?: boolean;
  log: (s: string) => void;
}

export const BRIDGE_PORT = 47800;
const CONNECT_MS = 5000;
const QUEUE_HIGH = 4 << 20;

export interface Endpoint { host: string; port: number }

export function parseEndpoint(s: string): Endpoint {
  const m = /^([^:\s]+)(?::(\d+))?$/.exec(s);
  const port = m?.[2] === undefined ? BRIDGE_PORT : Number(m[2]);
  if (!m || port < 1 || port > 65535) throw new Error(`--host must be HOST or HOST:PORT (port 1..65535), not "${s}"`);
  return { host: m[1], port };
}

export function socketPipe(sock: Socket): Pipe {
  const queue: Uint8Array[] = [];
  let queued = 0;
  let lost: Error | null = null;
  let pending: { ok: (b: Uint8Array) => void; fail: (e: Error) => void } | null = null;
  const lose = (e: Error) => {
    lost ??= e;
    const p = pending;
    pending = null;
    p?.fail(lost);
  };
  sock.on("data", (chunk: Buffer) => {
    const bytes = new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.length);
    if (pending) {
      const p = pending;
      pending = null;
      p.ok(bytes);
      return;
    }
    queue.push(bytes);
    queued += bytes.length;
    if (queued > QUEUE_HIGH) sock.pause();
  });
  sock.on("error", (e) => lose(e));
  sock.on("end", () => lose(new Error("the bridge closed the connection")));
  sock.on("close", () => lose(new Error("connection closed")));
  return {
    async send(data) {
      if (lost || sock.destroyed) throw lost ?? new Error("connection closed");
      if (!sock.write(data)) await new Promise<void>((ok, fail) => {
        const done = () => { sock.off("drain", done); sock.off("close", done); lost ? fail(lost) : ok(); };
        sock.once("drain", done);
        sock.once("close", done);
      });
    },
    recv() {
      const next = queue.shift();
      if (next) {
        queued -= next.length;
        if (queued <= QUEUE_HIGH / 2 && sock.isPaused()) sock.resume();
        return Promise.resolve(next);
      }
      if (lost) return Promise.reject(lost);
      return new Promise<Uint8Array>((ok, fail) => { pending = { ok, fail }; });
    },
    async close() {
      if (sock.destroyed) return;
      await new Promise<void>((ok) => {
        const t = setTimeout(() => { sock.destroy(); ok(); }, 500);
        sock.end(() => { clearTimeout(t); sock.destroy(); ok(); });
      });
    },
  };
}

async function connectBridge(e: Endpoint): Promise<Socket> {
  return new Promise<Socket>((ok, fail) => {
    const sock = connect({ host: e.host, port: e.port });
    const t = setTimeout(() => { sock.destroy(); fail(new Error(`${e.host}:${e.port}: no answer within ${CONNECT_MS / 1000} s`)); }, CONNECT_MS);
    sock.once("error", (err) => { clearTimeout(t); fail(new Error(`${e.host}:${e.port}: ${err.message}`)); });
    sock.once("connect", () => {
      clearTimeout(t);
      sock.removeAllListeners("error");
      sock.setNoDelay(true);
      sock.setKeepAlive(true, 5000);
      ok(sock);
    });
  });
}

async function endpoint(o: ScreencastOpts): Promise<Endpoint> {
  if (o.host) return parseEndpoint(o.host);
  const found = await discover();
  if (!found) throw new Error(`no Screen Cast bridge answered discovery on UDP ${DISCOVERY_PORT} (start Screen Cast on the goggles with Wi-Fi net=ap or net=join, and join the same network)`);
  return found;
}

/** What a sink may hold unwritten before frames are dropped. */
const BACKLOG_BYTES = 8 << 20;

interface Sink { stream: Writable; close: () => void }

/** How ffmpeg reads this stream. */
function input(info: Info): string[] {
  if (info.pixfmt === PIXFMT.NV12) return ["-f", "rawvideo", "-pixel_format", "nv12", "-video_size", `${info.w}x${info.h}`, "-framerate", String(info.fps)];
  return ["-f", "h264", "-framerate", String(info.fps)];
}

function tcpSink(port: number, info: Info, log: (s: string) => void, fail: (why: string) => void): Sink {
  const clients = new Set<Socket>();
  const SLOW = 8 << 20;                 // a client this far behind is dropped
  const server = createServer((s) => {
    s.setNoDelay(true);
    clients.add(s);
    s.on("error", () => clients.delete(s));
    s.on("close", () => clients.delete(s));
  });
  server.on("error", (e) => fail(`TCP port ${port}: ${e.message}`));
  server.listen(port, "127.0.0.1", () => log(`listening on 127.0.0.1:${port}; watch with: ffplay ${input(info).join(" ")} tcp://127.0.0.1:${port}`));
  const stream = new Writable({
    write(chunk: Uint8Array, _enc: string, done: () => void) {
      for (const s of clients) {
        if (s.writableLength > SLOW) { log("dropping a slow TCP client"); s.destroy(); clients.delete(s); }
        else s.write(chunk);
      }
      done();
    },
  });
  return { stream, close: () => { for (const s of clients) s.destroy(); server.close(); } };
}

function makeSink(o: ScreencastOpts, info: Info, fail: (why: string) => void): Sink {
  if (o.sink === "stdout") {
    process.stdout.on("error", (e) => fail(`stdout: ${e.message}`));
    return { stream: process.stdout, close: () => {} };
  }
  if (o.sink === "file") {
    const ws = createWriteStream(o.file!);
    ws.on("error", (e) => fail(`${o.file}: ${e.message}`));
    o.log(`writing to ${o.file}; play it with: ffplay ${input(info).join(" ")} ${o.file}`);
    return { stream: ws, close: () => ws.end() };
  }
  if (o.sink === "tcp") return tcpSink(o.port ?? 7878, info, o.log, fail);
  // a live source: no probing delay, no buffering
  const live = info.pixfmt === PIXFMT.H264 ? ["-fflags", "nobuffer", "-flags", "low_delay", "-probesize", "32768"] : [];
  const child = spawn("ffplay", ["-loglevel", "warning", ...live, ...input(info), "-i", "-", "-window_title", `goggles ${info.w}x${info.h}`],
    { stdio: ["pipe", "inherit", "inherit"] });
  child.on("error", (e) => fail(`ffplay: ${e.message} (install ffmpeg, or use --out)`));
  child.on("exit", () => fail("ffplay closed"));
  child.stdin.on("error", () => {});
  return { stream: child.stdin, close: () => child.kill("SIGTERM") };
}

async function goggles(): Promise<USBDevice> {
  let mod: { WebUSB: new (o: { allowAllDevices: boolean }) => USB };
  try { mod = await import("usb"); }    // native (libusb): loaded only when a cast starts
  catch { throw new Error("the 'usb' package is missing (pnpm install; on Linux it needs libusb)"); }
  const dev = (await new mod.WebUSB({ allowAllDevices: true }).getDevices()).find((d) => d.vendorId === device.usb.vid);
  if (!dev) throw new Error("no goggles on USB");
  return dev;
}

export async function screencast(o: ScreencastOpts): Promise<string> {
  const networked = !!o.host || !!o.discover;
  const usb = networked ? null : await goggles();
  let pipe: Pipe | undefined;
  if (networked) {
    const ep = await endpoint(o);
    o.log(`connecting to ${ep.host}:${ep.port}`);
    pipe = socketPipe(await connectBridge(ep));
  }
  let sink: Sink | null = null;
  const health = new Health(false);
  let cast: Cast | undefined;
  let failure = "";
  const fail = (why: string) => { failure ||= why; void cast?.stop(failure); };
  // a sink this far behind drops frames (an H.264 stream resumes at a key frame) instead of buffering without bound
  let dropping = false;
  try {
    cast = await startCast({
      usb: usb ?? undefined, pipe, role: Role.CLI, client: "tg screencast", want: o.want, onLog: o.log, health,
      onFrame: (data, info, _pts, au) => {
        const s = (sink ??= makeSink(o, info, fail)).stream;
        if (dropping && s.writableLength <= BACKLOG_BYTES / 2 && (!au || au.key)) dropping = false;
        if (!dropping && s.writableLength > BACKLOG_BYTES) { dropping = true; o.log("the sink is too slow: dropping frames"); }
        if (!dropping) s.write(data);
      },
    });
  } catch (e) {
    await usb?.close().catch(() => {});
    await pipe?.close().catch(() => {});
    throw e;
  }
  if (failure) void cast.stop(failure);
  const report = setInterval(() => { if (o.sink !== "stdout") o.log(healthLine(health.snapshot())); }, 5000);
  const { info } = cast;
  o.log(info.pixfmt === PIXFMT.NV12 ? `casting the drone's picture, NV12 ${info.w}x${info.h} at up to ${info.fps} fps`
    : `casting the liveview stream, H.264 ${info.w}x${info.h}`);
  const interrupt = () => void cast.stop("stopped here");
  process.once("SIGINT", interrupt);
  process.once("SIGTERM", interrupt);
  const why = await cast.ended;
  clearInterval(report);
  process.off("SIGINT", interrupt);
  process.off("SIGTERM", interrupt);
  (sink as Sink | null)?.close();
  await usb?.close().catch(() => {});
  return why;
}
