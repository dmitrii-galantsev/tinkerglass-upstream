// Finding a Screen Cast bridge on the PC's networks: a UDP `TGD?` to each interface's directed
// broadcast and to the hotspot's address; a bridge answers `TGD! <ipv4> <port>\n`.
import { createSocket } from "node:dgram";
import { isIPv4 } from "node:net";
import { networkInterfaces, type NetworkInterfaceInfo } from "node:os";
import { AP_ADDRESS, DEFAULTS } from "../../../mods/screencast/web/settings.ts";

export const DISCOVERY_PORT = DEFAULTS.discoveryPort;
const REQUEST = Buffer.from("TGD?");
/** How long answers are collected. */
const LISTEN_MS = 700;

export interface Endpoint { host: string; port: number }

export function parseReply(msg: Uint8Array): Endpoint | null {
  const m = /^TGD! (\d{1,3}(?:\.\d{1,3}){3}) (\d{1,5})\n$/.exec(Buffer.from(msg).toString("latin1"));
  if (!m || !isIPv4(m[1])) return null;
  const port = Number(m[2]);
  return port >= 1 && port <= 65535 ? { host: m[1], port } : null;
}

const toInt = (a: string) => a.split(".").reduce((n, p) => n * 256 + Number(p), 0);
const toDotted = (n: number) => [24, 16, 8, 0].map((s) => (n >>> s) & 255).join(".");

/** The directed broadcast address of every external IPv4 interface. */
export function broadcastAddresses(nets: Record<string, NetworkInterfaceInfo[] | undefined> = networkInterfaces()): string[] {
  const out = new Set<string>();
  for (const a of Object.values(nets).flat()) {
    if (!a || a.family !== "IPv4" || a.internal) continue;
    const mask = toInt(a.netmask);
    if (mask) out.add(toDotted((toInt(a.address) | ~mask) >>> 0));
  }
  return [...out];
}

export interface DiscoverOpts {
  port?: number;
  timeoutMs?: number;
  targets?: string[];
  stopAtFirst?: boolean;
}

/** Every bridge that answers within the timeout (or the first one, with `stopAtFirst`). */
export async function discoverAll(o: DiscoverOpts = {}): Promise<Endpoint[]> {
  const targets = o.targets ?? [...broadcastAddresses(), AP_ADDRESS];
  const sock = createSocket("udp4");
  const found = new Map<string, Endpoint>();
  return new Promise<Endpoint[]>((done) => {
    let timer: ReturnType<typeof setTimeout> | undefined;
    const finish = () => {
      clearTimeout(timer);
      try { sock.close(); } catch {}
      done([...found.values()]);
    };
    sock.on("error", finish);
    sock.on("message", (msg) => {
      const e = parseReply(msg);
      if (!e) return;
      found.set(`${e.host}:${e.port}`, e);
      if (o.stopAtFirst) finish();
    });
    sock.bind(0, () => {
      try { sock.setBroadcast(true); } catch { return finish(); }
      for (const t of targets) sock.send(REQUEST, o.port ?? DISCOVERY_PORT, t, () => {});
      timer = setTimeout(finish, o.timeoutMs ?? LISTEN_MS);
    });
  });
}

export async function discover(o: DiscoverOpts = {}): Promise<Endpoint | null> {
  return (await discoverAll({ ...o, stopAtFirst: true }))[0] ?? null;
}
