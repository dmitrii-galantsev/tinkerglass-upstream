// The goggles on the local network, as far as an https page can know: the addresses to ask, the
// browser's local-network permission, and one probe of the portal's /api/services. A page cannot
// scan a network, so this only ever asks known private addresses, and nothing here throws: an
// unreachable goggles is a reading, not an error on the page.

/** The goggles' own hotspot address, always a candidate. */
export const DEFAULT_ADDRESS = "192.168.4.1";
/** Remembered join-mode addresses, newest first. */
export const MAX_REMEMBERED = 4;
const PROBE_MS = 1500;

/** The portal's answer to `GET /api/services` (section 3 of the multi-viewer plan). */
export interface Service { id: string; title: string; port: number; path: string }
export interface Services { name: string; address: string; mode: string; services: Service[] }

/** A reachable goggles: its address and what it serves. */
export interface LanGoggles { address: string; services: Services; cast: Service | null }

export type LanPermission = "granted" | "prompt" | "denied" | "unsupported";

/** A request that names the private address space: Local Network Access (Chrome and Edge 142+,
 *  Firefox 153+) needs it from an https page, and ignores it elsewhere. */
export type LocalRequestInit = RequestInit & { targetAddressSpace?: "local" | "private" | "public" };

/** Addresses the page may ask: IPv4 inside a private or link-local range. Anything else could
 *  point the page outside the LAN (a tampered remembered address, a typo), so it is refused
 *  before a request leaves. */
export function isPrivateIpv4(s: string): boolean {
  const m = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/.exec(s.trim());
  if (!m) return false;
  const [a, b, c, d] = m.slice(1).map(Number);
  if ([a, b, c, d].some((n) => n > 255)) return false;
  if (a === 10) return true;
  if (a === 172 && b >= 16 && b <= 31) return true;
  if (a === 192 && b === 168) return true;
  if (a === 169 && b === 254) return true;
  return false;
}

/** The remembered list with `address` newest first, at most MAX_REMEMBERED, private IPv4 only.
 *  The default address is not kept: the card asks it anyway. */
export function rememberAddress(remembered: string[], address: string): string[] {
  const a = address.trim();
  if (!isPrivateIpv4(a) || a === DEFAULT_ADDRESS) return remembered;
  return [a, ...remembered.filter((x) => x !== a)].slice(0, MAX_REMEMBERED);
}

/** Every address the card asks: the goggles' own hotspot first, then the remembered ones. */
export function candidates(remembered: string[]): string[] {
  const all = [DEFAULT_ADDRESS, ...remembered.filter(isPrivateIpv4)];
  return [...new Set(all)].slice(0, MAX_REMEMBERED + 1);
}

/** The `local-network` permission: a click may ask for it only while it is "prompt". A browser
 *  without the permission (or without permissions at all) cannot detect anything. */
export async function localNetworkPermission(nav: Navigator = navigator): Promise<LanPermission> {
  const query = nav.permissions?.query?.bind(nav.permissions);
  if (!query) return "unsupported";
  try {
    const p = await query({ name: "local-network" } as unknown as PermissionDescriptor);
    return p.state === "granted" || p.state === "prompt" || p.state === "denied" ? p.state : "unsupported";
  } catch {
    return "unsupported";
  }
}

export interface ProbeOptions {
  fetch?: typeof fetch;
  /** how long one address may take to answer (the plan's 1.5 s) */
  timeoutMs?: number;
}

const asServices = (v: unknown): Services | null => {
  const o = v as Partial<Services> | null;
  if (!o || typeof o.name !== "string" || !Array.isArray(o.services)) return null;
  const services = o.services.filter((s): s is Service => !!s && typeof s.id === "string"
    && typeof s.port === "number" && typeof s.path === "string");
  return { name: o.name, address: typeof o.address === "string" ? o.address : "", mode: typeof o.mode === "string" ? o.mode : "", services };
};

/** Ask one address for its services. Null when it does not answer, answers something else, or
 *  takes longer than `timeoutMs`; never an exception. */
export async function probe(address: string, o: ProbeOptions = {}): Promise<LanGoggles | null> {
  const a = address.trim();
  if (!isPrivateIpv4(a)) return null;
  const f = o.fetch ?? fetch;
  const stop = new AbortController();
  const timer = setTimeout(() => stop.abort(), o.timeoutMs ?? PROBE_MS);
  try {
    const r = await f(`http://${a}/api/services`, {
      mode: "cors", cache: "no-store", signal: stop.signal, targetAddressSpace: "local",
    } as LocalRequestInit);
    if (!r.ok) return null;
    const services = asServices(await r.json());
    if (!services || services.name !== "tinkerglass") return null;
    return { address: a, services, cast: services.services.find((s) => s.id === "screencast") ?? null };
  } catch {
    return null;
  } finally {
    clearTimeout(timer);
  }
}

/** Where the bridge's HTTP answers for this goggles (`http://<address>:47802`). */
export function castBase(lan: LanGoggles): string {
  return `http://${lan.address.replace(/:\d+$/, "")}:${lan.cast?.port ?? 47802}`;
}
