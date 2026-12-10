// What the page can know about a cast while it is not connected: a silent look at goggles the
// browser was once given over USB (no requestDevice, no ADB), and the LAN half of the card.
// Readings only; nothing here starts or stops anything on the goggles.
import { device, devPath } from "#core/contract.ts";
import { LinkGoggles } from "#core/goggles.ts";
import { connectControl, Role, USB_CLASS, USB_PROTOCOL, USB_SUBCLASS, type ControlLink } from "#core/link.ts";
import { candidates, DEFAULT_ADDRESS, isPrivateIpv4, localNetworkPermission, probeCast, rememberAddress,
  type LanPermission, type Service } from "./lan.ts";

/** The bridge's own status file: a pid while it runs, and the pill's count of viewers. */
export interface CastRun { pid: number; start: number; viewers: number; value: string; detail: string }

/** `run/screencast/status` (tg_status.h): `key=value` lines. Null when there is no run (or it
 *  died: a page cannot check the pid, so a stale file reads as live until the next look). */
export function parseScreencastStatus(text: string | null): CastRun | null {
  if (!text) return null;
  const kv: Record<string, string> = {};
  for (const line of text.split("\n")) {
    const at = line.indexOf("=");
    if (at > 0) kv[line.slice(0, at)] = line.slice(at + 1);
  }
  const pid = Number(kv.pid);
  if (!Number.isFinite(pid) || pid <= 0) return null;
  // pill=cast <tone> <count|->: the count of viewers, "-" when none
  const count = Number(/^cast\s+\w+\s+(\S+)/.exec(kv.pill ?? "")?.[1]);
  const start = Number(kv.start);
  return { pid, start: Number.isFinite(start) ? start : 0, viewers: Number.isFinite(count) && count > 0 ? count : 0,
    value: kv.value ?? "", detail: kv.detail ?? "" };
}

/** Field 22 of /proc/<pid>/stat (after the command, which may hold spaces and parentheses). */
export function procStart(stat: string | null): number {
  const tail = stat?.slice(stat.lastIndexOf(")") + 2).split(" ");
  return tail && tail.length > 19 ? Number(tail[19]) : 0;
}

/** The writer is still the process the status file names: its start time (tg_status.h) is the pin
 *  against a reused pid. A file without `start=` is trusted, as the status readers do. */
export type ReadText = (path: string) => Promise<string | null>;

/** The bridge's status file, null when there is none or its writer is gone. */
export async function readCastRun(read: ReadText): Promise<CastRun | null> {
  const run = parseScreencastStatus(await read(devPath("run", "screencast/status")));
  if (!run) return null;
  if (!run.start) return run;
  return procStart(await read(`/proc/${run.pid}/stat`)) === run.start ? run : null;
}

/** Screen Cast can be started from the goggles' menu: its entry is in the running version's menu file
 *  (`<dir>/menu`, entry ids `<mod>` or `<mod>.<name>`). Falls back to "the mod is installed and a
 *  session runs" where the status does not name its directory. */
async function launchable(link: ControlLink, status: { dir?: string; mods?: { id: string }[] }): Promise<boolean> {
  const menu = status.dir ? await readText(link, `${status.dir}/${device.files.menu}`) : null;
  if (menu !== null) return menu.split("\n").some((l) => /^screencast(\.[^\t]*)?\t/.test(l));
  return (status.mods ?? []).some((m) => m.id === "screencast");
}

/** `run/network/network.state`: the goggles' address while their link is up, null otherwise. A holder
 *  that is gone leaves a stale file (network README): `alive` says whether pid and start still match. */
export function parseNetworkAddress(text: string | null): { address: string; pid: number; start: number } | null {
  if (!text) return null;
  const kv: Record<string, string> = {};
  for (const line of text.split("\n")) {
    const at = line.indexOf("=");
    if (at > 0) kv[line.slice(0, at)] = line.slice(at + 1);
  }
  const address = (kv.address ?? "").trim();
  if (kv.state !== "up" || !isPrivateIpv4(address)) return null;
  return { address, pid: Number(kv.pid) || 0, start: Number(kv.start) || 0 };
}

/** The Network link's address when its holder still runs, else null. */
export async function readNetworkAddress(read: ReadText): Promise<string | null> {
  const n = parseNetworkAddress(await read(devPath("run", "network/network.state")));
  if (!n) return null;
  if (n.pid && n.start && procStart(await read(`/proc/${n.pid}/stat`)) !== n.start) return null;
  return n.address;
}

export type UsbCast =
  /** nothing permitted, or nothing plugged in */
  | { kind: "none" }
  /** a permitted device, but its link does not answer (DJI's USB mode, or the mods stopped) */
  | { kind: "plugged"; device: USBDevice }
  /** the mods run, Screen Cast is installed, nothing casts */
  | { kind: "ready"; device: USBDevice }
  /** a bridge runs (its pid is in the status file): Watch joins it */
  | { kind: "live"; device: USBDevice; viewers: number };

export interface PeekOptions {
  /** the app's busy label while an operation runs: the look is skipped then */
  busy?: string | null;
  /** the app already holds the goggles: its own status says more */
  connected?: boolean;
  devices?: () => Promise<USBDevice[]>;
  control?: (d: USBDevice) => Promise<ControlLink>;
  client?: string;
}

const hasControl0 = (d: USBDevice) =>
  d.configurations.some((c) => c.interfaces.some((i) => i.alternates.some((a) =>
    a.interfaceClass === USB_CLASS && a.interfaceSubclass === USB_SUBCLASS && a.interfaceProtocol === USB_PROTOCOL.control0)));

/** The silent look: permitted devices only (`getDevices`, never `requestDevice`), the link opened
 *  and closed again, no ADB. Skipped while the app is busy or holds the goggles itself. */
export async function peek(o: PeekOptions = {}): Promise<UsbCast> {
  if (o.busy || o.connected) return { kind: "none" };
  const usb = typeof navigator !== "undefined" ? navigator.usb : undefined;
  if (!usb) return { kind: "none" };
  let devices: USBDevice[];
  try { devices = await (o.devices ? o.devices() : usb.getDevices()); } catch { return { kind: "none" }; }
  if (!devices.length) return { kind: "none" };
  const device = devices.find(hasControl0);
  if (!device) return { kind: "plugged", device: devices[0] };
  let link: ControlLink | null = null;
  try {
    link = await (o.control ? o.control(device) : connectControl(device, 0, Role.WEB_APP, o.client ?? "tinkerglass web app"));
    const status = await new LinkGoggles(link).status();
    if (!status) return { kind: "plugged", device };
    if (!status.session.running) return { kind: "plugged", device };
    const open = link;
    const run = await readCastRun((p) => readText(open, p));
    if (run) return { kind: "live", device, viewers: run.viewers };
    return await launchable(open, status) ? { kind: "ready", device } : { kind: "plugged", device };
  } catch {
    // the link is held by another tab, or the mods do not answer: still plugged in
    return { kind: "plugged", device };
  } finally {
    await link?.close().catch(() => {});
  }
}

async function readText(link: ControlLink, path: string): Promise<string | null> {
  const data = await link.readWhole(path).catch(() => null);
  return data ? new TextDecoder().decode(data) : null;
}

export type LanCast =
  | { kind: "none" }
  | { kind: "found"; address: string; base: string; cast: Service; state: "idle" | "live"; viewers: number; viewersMax: number }
  /** detection is impossible in this browser: the card says so once */
  | { kind: "impossible" };

export interface LanLookOptions {
  permission: LanPermission;
  /** the permission is asked for by a click: only then may "prompt" probe */
  clicked?: boolean;
  remembered?: string[];
  fetch?: typeof fetch;
  timeoutMs?: number;
}

/** Ask the known addresses together, the first in candidate order that answers wins. No request at
 *  all without the permission (or without a click while it is still "prompt"). */
export async function lookForGoggles(o: LanLookOptions): Promise<LanCast> {
  if (o.permission === "denied" || o.permission === "unsupported") return { kind: "impossible" };
  if (o.permission === "prompt" && !o.clicked) return { kind: "none" };
  const found = await Promise.all(candidates(o.remembered ?? []).map((a) => probeCast(a, { fetch: o.fetch, timeoutMs: o.timeoutMs })));
  const first = found.find((f) => f !== null);
  return first ? { kind: "found", ...first } : { kind: "none" };
}

/** The page remembers the goggles' addresses it saw while connected (LAN only). */
const KEEP_KEY = "tinkerglass.cast.addresses";

function loadRemembered(): string[] {
  try {
    if (typeof localStorage === "undefined") return [];
    const raw = localStorage.getItem(KEEP_KEY);
    const list = raw ? JSON.parse(raw) as unknown : [];
    return Array.isArray(list) ? list.filter((x): x is string => typeof x === "string") : [];
  } catch { return []; }
}

/** The card's state for the three pages; one instance for the page. */
class Presence {
  usb = $state<UsbCast>({ kind: "none" });
  lan = $state<LanCast>({ kind: "none" });
  permission = $state<LanPermission>("unsupported");
  /** the goggles the page is playing here, when Watch was pressed */
  watching = $state<{ via: "usb"; device: USBDevice } | { via: "lan"; base: string; address: string } | null>(null);
  remembered = $state<string[]>(loadRemembered());
  /** viewers of the cast while the app holds the goggles (null: not read, or no cast runs) */
  viewers = $state<number | null>(null);
  /** the Wi-Fi join code's text, shown on request only (it carries the password) */
  joinCode = $state<string | null>(null);

  /** The address the card offers (the found one, else the remembered, else the hotspot one). */
  get address(): string {
    return this.lan.kind === "found" ? this.lan.address : this.remembered[0] ?? DEFAULT_ADDRESS;
  }

  async readPermission() { this.permission = await localNetworkPermission(); }

  /** Look on the LAN; `clicked` for the button (the permission prompt needs that gesture). */
  async look(clicked = false) { this.lan = await lookForGoggles({ permission: this.permission, clicked, remembered: this.remembered }); }

  /** An address typed into the card: kept when it is a private IPv4, then looked for. False when refused. */
  async add(address: string): Promise<boolean> {
    const a = address.trim();
    if (!isPrivateIpv4(a)) return false;
    this.remember(a);
    if (this.permission === "granted") await this.look();
    return true;
  }

  /** Remember an address seen while connected over USB with the Network link up. */
  remember(address: string) {
    const next = rememberAddress(this.remembered, address);
    if (next === this.remembered) return;
    this.remembered = next;
    try { if (typeof localStorage !== "undefined") localStorage.setItem(KEEP_KEY, JSON.stringify(next)); } catch { /* private window */ }
  }
}

export const presence = new Presence();
