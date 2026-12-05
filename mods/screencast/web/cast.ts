import { devPath } from "#core/contract.ts";
import { connectControl, openInterface, Role, USB_PROTOCOL, type ControlLink, type Pipe, type UsbInterface } from "#core/link.ts";
import { accessUnit, type AccessUnit } from "./h264.ts";
import type { Health } from "./health.ts";
import { hello, newNonce, PIXFMT, ping, quit, Reader, type Info, type Want } from "./wire.ts";

export interface CastOptions {
  usb?: USBDevice;
  pipe?: Pipe;
  launchArgs?: string[];
  control?: ControlLink | null;
  role: Role;
  client: string;
  want: Want;
  health: Health;
  onFrame: (data: Uint8Array, info: Info, ptsUs: number, au: AccessUnit | null) => void;
  onLog?: (line: string) => void;
}

/** A liveview source that gives no frame within this long is taken as unavailable. */
const FIRST_FRAME_MS = 4000;
/** Stopping waits this long for QUIT to go out, and again for the interface to close. */
const STOP_WAIT_MS = 1000;

export interface Cast {
  info: Info;
  /** resolves with why the session ended */
  ended: Promise<string>;
  stop: (why?: string) => Promise<void>;
}

/** Replaces the USB video interface: the demo page and the host tests play a recorded stream. */
export const seam: { video?: () => Promise<UsbInterface> } = {};

const LOG = devPath("run", "screencast/bridge.log");

async function launch(control: ControlLink, args: string[]): Promise<number> {
  try {
    return (await control.launch({ entry: "screencast", args, replace: true, readyTimeoutMs: 10000 })).pid;
  } catch (e) {
    const log = await control.readWhole(LOG).catch(() => null);
    const last = log ? new TextDecoder().decode(log).trim().split("\n").pop()?.replace(/^\d+ /, "") : undefined;
    throw new Error(last ? `${(e as Error).message}: ${last}` : (e as Error).message);
  }
}

export async function startCast(o: CastOptions): Promise<Cast> {
  if (!o.usb && !o.pipe) throw new Error("startCast needs a USB device or a pipe");
  const link = o.pipe ? "network" : "USB";
  let video: Pipe;
  if (o.pipe) video = o.pipe;
  else {
    const usb = o.usb!;
    const own = !o.control;
    const control = o.control ?? await connectControl(usb, 0, o.role, o.client);
    try {
      const pid = await launch(control, o.launchArgs ?? ["usb"]);
      o.onLog?.(`bridge started (pid ${pid})`);
    } finally {
      if (own) await control.close();
    }
    const iface: UsbInterface = await (seam.video ?? (() => openInterface(usb, USB_PROTOCOL.video, "video interface")))();
    video = iface;
  }
  const nonce = newNonce();
  const reader = new Reader(nonce);
  let info: Info | null = null;
  let running = true;
  let finish!: (why: string) => void;
  const ended = new Promise<string>((ok) => { finish = ok; });
  let gotInfo!: (i: Info) => void;
  const infoSeen = new Promise<Info>((ok) => { gotInfo = ok; });
  let tail: Promise<void> = Promise.resolve();
  const send = (b: Uint8Array) => (tail = tail.then(() => video.send(b)).catch(() => {}));
  const pinger = setInterval(() => send(ping(performance.now() * 1000)), 1000);
  const h = o.health;
  let gotFrame!: () => void;
  const firstFrame = new Promise<void>((ok) => { gotFrame = ok; });

  const stop = async (why = "stopped") => {
    if (!running) return;
    running = false;
    clearInterval(pinger);
    send(quit());
    // the bridge may be gone or not reading: QUIT and the close are best-effort, bounded
    await Promise.race([tail, new Promise((ok) => setTimeout(ok, STOP_WAIT_MS))]);
    await Promise.race([video.close().catch(() => {}), new Promise((ok) => setTimeout(ok, STOP_WAIT_MS))]);
    h.end(why);
    finish(why);
  };
  (async () => {
    try {
      while (running) {
        const chunk = await video.recv();
        h.rx(chunk.length);
        for (const m of reader.push(chunk)) {
          if (m.type === "info") { info = m.info; h.start(m.info); gotInfo(m.info); }
          else if (m.type === "frame" && info) {
            const au = info.pixfmt === PIXFMT.H264 ? accessUnit(m.data) : null;
            h.frame(m.data.length, au ? au.key : true, m.ptsUs);
            o.onFrame(m.data, info, m.ptsUs, au);
            gotFrame();
          }
          else if (m.type === "stat") h.stat(m.stat);
          else if (m.type === "pong") h.clock.sample(m.pcUs, m.deviceUs, performance.now() * 1000);
          else if (m.type === "done") { await stop(`the goggles ended the cast: ${m.reason}`); return; }
        }
      }
    } catch (e) {
      await stop(running ? `${link}: ${(e as Error).message}` : "stopped");
    }
  })();
  send(ping(performance.now() * 1000));
  send(hello(nonce, o.want));
  let timedOut!: (why: string) => void;
  const timeout = new Promise<string>((ok) => { timedOut = ok; });
  const timer = setTimeout(() => timedOut(`the Screen Cast bridge did not answer on the ${o.pipe ? "network connection" : "USB video interface"}`), o.want.format === "nv12" ? 12000 : 5000);
  const first = await Promise.race([infoSeen, ended, timeout]);
  clearTimeout(timer);
  if (typeof first === "string") {
    await stop(first);
    throw new Error(first);
  }
  if (first.pixfmt === PIXFMT.H264) {
    let late!: (why: string) => void;
    const lateness = new Promise<string>((ok) => { late = ok; });
    const t = setTimeout(() => late(`liveview: no frame within ${FIRST_FRAME_MS / 1000} s`), FIRST_FRAME_MS);
    const r = await Promise.race([firstFrame, ended, lateness]);
    clearTimeout(t);
    if (typeof r === "string") {
      await stop(r);
      throw new Error(r);
    }
  }
  if (reader.skipped) o.onLog?.(`skipped ${reader.skipped} bytes of an earlier session`);
  return { info: first, ended, stop };
}
