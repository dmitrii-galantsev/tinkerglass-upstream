import { createSocket } from "node:dgram";
import { isIPv4 } from "node:net";
import { networkInterfaces, type NetworkInterfaceInfo } from "node:os";

export const DISCOVERY_PORT = 47801;
export const AP_ADDRESS = "192.168.4.1";
const REQUEST = Buffer.from("TGD?");

export interface Found { host: string; port: number }

export function parseReply(msg: Uint8Array): Found | null {
  const m = /^TGD! (\d{1,3}(?:\.\d{1,3}){3}) (\d{1,5})\n$/.exec(Buffer.from(msg).toString("latin1"));
  if (!m || !isIPv4(m[1])) return null;
  const port = Number(m[2]);
  return port >= 1 && port <= 65535 ? { host: m[1], port } : null;
}

const toInt = (a: string) => a.split(".").reduce((n, p) => n * 256 + Number(p), 0);
const toDotted = (n: number) => [n / 2 ** 24, n / 2 ** 16, n / 256, n].map((x) => Math.floor(x) % 256).join(".");

export function broadcastAddresses(nets: Record<string, NetworkInterfaceInfo[] | undefined> = networkInterfaces()): string[] {
  const out = new Set<string>();
  for (const list of Object.values(nets)) {
    for (const a of list ?? []) {
      if (a.family !== "IPv4" || a.internal) continue;
      const ip = toInt(a.address), mask = toInt(a.netmask);
      if (mask === 0) continue;
      out.add(toDotted((ip | (~mask >>> 0)) >>> 0));
    }
  }
  return [...out];
}

export interface DiscoverOpts {
  port?: number;
  timeoutMs?: number;
  targets?: string[];
  stopAtFirst?: boolean;
}

export async function discoverAll(o: DiscoverOpts = {}): Promise<Found[]> {
  const port = o.port ?? DISCOVERY_PORT;
  const targets = o.targets ?? [...broadcastAddresses(), AP_ADDRESS];
  const sock = createSocket("udp4");
  const found = new Map<string, Found>();
  return new Promise<Found[]>((done) => {
    let timer: ReturnType<typeof setTimeout> | undefined;
    const finish = () => {
      clearTimeout(timer);
      try { sock.close(); } catch {}
      done([...found.values()]);
    };
    sock.on("error", finish);
    sock.on("message", (msg) => {
      const f = parseReply(msg);
      if (!f) return;
      found.set(`${f.host}:${f.port}`, f);
      if (o.stopAtFirst) finish();
    });
    sock.bind(0, () => {
      try { sock.setBroadcast(true); } catch { return finish(); }
      for (const t of targets) sock.send(REQUEST, port, t, () => {});
      timer = setTimeout(finish, o.timeoutMs ?? 700);
    });
  });
}

export async function discover(o: DiscoverOpts = {}): Promise<Found | null> {
  return (await discoverAll({ ...o, stopAtFirst: true }))[0] ?? null;
}
