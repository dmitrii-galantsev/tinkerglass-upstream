// Find goggles on the local network from the web app: the hotspot's fixed address and the mDNS
// name the Network mod answers on a joined network. Chrome asks for local network access the first
// time a public site fetches a local address; the portal answers the CORS preflight for that.
interface NetworkService { id: string; title: string; port: number; path: string }
export interface NetworkGoggles {
  id: string;
  hostname: string;
  address: string;
  mode: "hotspot" | "joined";
  services: NetworkService[];
  guiUrl: string;
  foundVia: string;
}

export const NETWORK_CANDIDATES = ["http://192.168.4.1", "http://tinkerglass.local"];

const isId = (s: unknown): s is string => typeof s === "string" && /^[a-z0-9]{1,16}$/.test(s);
const isHostname = (s: unknown): s is string =>
  typeof s === "string" && s.length <= 63 && /^[a-z0-9](?:[a-z0-9.-]*[a-z0-9])?$/.test(s);

/** A base URL for a goggles host name or IPv4 address the user typed, or null. */
export function normalizeGogglesBase(input: string): string | null {
  const s = input.trim().replace(/\.$/, "");
  if (!s || /[^a-zA-Z0-9.:-]/.test(s)) return null;
  const m = /^((?:\d{1,3}\.){3}\d{1,3}|[a-zA-Z0-9.-]+)(?::(\d{1,5}))?$/.exec(s);
  if (!m) return null;
  const host = m[1].toLowerCase();
  if (host.includes(".") && /^\d/.test(host) && !isAddress(host)) return null;
  if (!isAddress(host) && !isHostname(host)) return null;
  const port = m[2] ? Number(m[2]) : 80;
  if (port < 1 || port > 65535) return null;
  return `http://${host}${m[2] && port !== 80 ? `:${port}` : ""}`;
}

const isAddress = (s: unknown): s is string =>
  typeof s === "string" && /^(?:\d{1,3}\.){3}\d{1,3}$/.test(s) && s.split(".").every((p) => Number(p) <= 255);

export function parseServices(data: unknown, via: string): NetworkGoggles | null {
  if (!data || typeof data !== "object" || Array.isArray(data)) return null;
  const d = data as Record<string, unknown>;
  if (d.name !== "tinkerglass" || !isAddress(d.address)) return null;
  const services: NetworkService[] = Array.isArray(d.services)
    ? d.services.filter((x): x is NetworkService => !!x && typeof x === "object" &&
        typeof (x as NetworkService).id === "string" && typeof (x as NetworkService).title === "string" &&
        typeof (x as NetworkService).port === "number" && typeof (x as NetworkService).path === "string")
    : [];
  const id = isId(d.id) ? d.id : "";
  const hostname = isHostname(d.hostname) ? d.hostname : id ? `tinkerglass-${id}.local` : "tinkerglass.local";
  return {
    id,
    hostname,
    address: d.address,
    mode: d.mode === "ap" ? "hotspot" : "joined",
    services,
    guiUrl: `http://${d.address}/gui`,
    foundVia: via,
  };
}

export async function findNetworkGoggles(opts: {
  candidates?: string[];
  fetchFn?: typeof fetch;
  timeoutMs?: number;
} = {}): Promise<NetworkGoggles[]> {
  const fetcher = opts.fetchFn ?? ((input: RequestInfo | URL, init?: RequestInit) => fetch(input, init));
  const timeoutMs = opts.timeoutMs ?? 1800;
  const candidates = [...new Set(opts.candidates ?? NETWORK_CANDIDATES)];
  const results = await Promise.all(candidates.map(async (base) => {
    const ctrl = new AbortController();
    const timer = setTimeout(() => ctrl.abort(), timeoutMs);
    try {
      const init: RequestInit & { targetAddressSpace: "local" } = {
        targetAddressSpace: "local",
        signal: ctrl.signal, mode: "cors", credentials: "omit", cache: "no-store", redirect: "error",
        headers: { Accept: "application/json" },
      };
      const r = await fetcher(`${base}/api/services`, init);
      if (!r.ok) return null;
      return parseServices(await r.json(), base);
    } catch {
      return null;
    } finally {
      clearTimeout(timer);
    }
  }));
  const seen = new Set<string>();
  return results.filter((g): g is NetworkGoggles => {
    if (!g || seen.has(g.address)) return false;
    seen.add(g.address);
    return true;
  });
}

export type LocalNetworkPermission = "granted" | "prompt" | "denied" | "unsupported";

export async function localNetworkPermission(): Promise<LocalNetworkPermission> {
  if (typeof navigator === "undefined" || !("permissions" in navigator)) return "unsupported";
  try {
    const p = await navigator.permissions.query({ name: "local-network-access" as PermissionName });
    return p.state === "granted" || p.state === "denied" ? p.state : "prompt";
  } catch {
    return "unsupported";
  }
}
