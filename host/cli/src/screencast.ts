// `tg screencast`: the goggles' liveview or the drone's picture on this computer, from the Screen Cast mod over the USB
// video interface (the session itself: mods/screencast/web/cast.ts). Frames go to ffplay, a
// file, stdout, or TCP clients on 127.0.0.1.
import { spawn } from "node:child_process";
import { createWriteStream } from "node:fs";
import { createServer, type Socket } from "node:net";
import { Writable } from "node:stream";
import { device } from "../../core/src/contract.ts";
import { Role } from "../../core/src/link.ts";
import { startCast } from "../../../mods/screencast/web/cast.ts";
import { Health, healthLine } from "../../../mods/screencast/web/health.ts";
import { PIXFMT, type Info, type Want } from "../../../mods/screencast/web/wire.ts";

export interface ScreencastOpts {
  want: Want;
  sink: "ffplay" | "stdout" | "file" | "tcp";
  file?: string;
  port?: number;
  log: (s: string) => void;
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

/** Cast until the goggles end it or the user presses Ctrl-C. Resolves with why it ended. */
export async function screencast(o: ScreencastOpts): Promise<string> {
  const usb = await goggles();
  let sink: Sink | null = null;
  const health = new Health(false);
  let cast: Awaited<ReturnType<typeof startCast>> | undefined;
  let failure = "";
  const fail = (why: string) => { failure ||= why; void cast?.stop(failure); };
  // a sink this far behind drops frames (an H.264 stream resumes at a key frame) instead of buffering without bound
  let dropping = false;
  try {
    cast = await startCast({
      usb, role: Role.CLI, client: "tg screencast", want: o.want, onLog: o.log, health,
      onFrame: (data, info, _pts, au) => {
        const s = (sink ??= makeSink(o, info, fail)).stream;
        if (dropping && s.writableLength <= BACKLOG_BYTES / 2 && (!au || au.key)) dropping = false;
        if (!dropping && s.writableLength > BACKLOG_BYTES) { dropping = true; o.log("the sink is too slow: dropping frames"); }
        if (!dropping) s.write(data);
      },
    });
  } catch (e) {
    await usb.close().catch(() => {});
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
  await usb.close().catch(() => {});
  return why;
}
