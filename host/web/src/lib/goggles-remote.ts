// What the connect page does with a goggles on the network: find it again, sign in once (the PIN) or
// with the token it remembered, and whether this browser may reach http goggles from this https page.
import { device } from "#core/contract.ts";
import { findNetworkGoggles, normalizeGogglesBase, type NetworkGoggles } from "./network-discovery.ts";
import { NetworkRemote, type RemoteState } from "./network-remote.ts";
import { browserLabel, forgetGoggles, rememberGoggles, type RememberedGoggles, type RememberStore } from "./remembered.ts";

export type BrowserFamily = "chromium" | "firefox" | "safari" | "other";

export function browserFamily(ua: string): BrowserFamily {
  // every browser on iOS is WebKit, Chrome's and Edge's included
  if (/iPhone|iPad|iPod/.test(ua)) return /FxiOS\//.test(ua) ? "firefox" : "safari";
  if (/Firefox\/|FxiOS\//.test(ua)) return "firefox";
  if (/Edg\/|Chrome\/|CriOS\/|Chromium\//.test(ua)) return "chromium";
  if (/Safari\//.test(ua)) return "safari";
  return "other";
}

export interface EmbedSupport {
  /** this browser lets an https page fetch and frame http goggles on the local network (with its permission) */
  ok: boolean;
  family: BrowserFamily;
  /** why not, in a line, for the fallback card */
  reason: string;
}

/** Chrome and Edge (142 and later) let an https page reach private IP literals and .local names over http once the
 * user grants "local network access"; Firefox asks for the permission but still blocks the mixed content, and Safari
 * and every browser on iOS block it (WebKit has not shipped the exemption). Measured in the connect page's tests. */
export function embedSupport(ua: string): EmbedSupport {
  const family = browserFamily(ua);
  if (family === "chromium") return { ok: true, family, reason: "" };
  const name = family === "firefox" ? "Firefox" : family === "safari" ? "Safari" : "This browser";
  return {
    ok: false,
    family,
    reason: `${name} blocks http goggles on this https page. Use Chrome or Edge or the goggle GUI below.`,
  };
}

export interface Signed {
  goggles: NetworkGoggles;
  remote: NetworkRemote;
  base: string;
  state: RemoteState;
  entry: RememberedGoggles | null;
}

const entryOf = (g: { id: string; address: string }, token: string): RememberedGoggles => ({
  key: g.id || `http://${g.address}`,
  base: `http://${g.address}`,
  token,
  name: g.id ? `tinkerglass-${g.id}` : g.address,
  used: Date.now(),
});

/** The goggles' own answer for a base URL: its id and current address. */
export async function lookup(base: string, fetchFn?: typeof fetch): Promise<NetworkGoggles | null> {
  const found = await findNetworkGoggles({ candidates: [base], fetchFn, timeoutMs: 2400 });
  return found[0] ?? null;
}

/** Sign in with a remembered token. null when the goggles do not answer or the portal no longer knows it (forgotten then). */
export async function resume(saved: RememberedGoggles, o: { fetchFn?: typeof fetch; store?: RememberStore } = {}): Promise<Signed | null> {
  const bases = [...new Set([saved.base, saved.key.startsWith("http://") ? "" : `http://tinkerglass-${saved.key}.local`].filter(Boolean))];
  for (const base of bases) {
    const g = await lookup(base, o.fetchFn);
    if (!g) continue;
    if (saved.key !== g.id && !saved.key.startsWith("http://")) continue;
    const remote = new NetworkRemote(`http://${g.address}`, o.fetchFn);
    remote.adopt(saved.token);
    try {
      const state = await remote.state();
      const entry = { ...saved, base: `http://${g.address}`, used: Date.now() };
      rememberGoggles(entry, o.store);
      return { goggles: g, remote, base: entry.base, state, entry };
    } catch (e) {
      if (!remote.connected) {
        forgetGoggles(saved.key, o.store);
        return null;
      }
      throw e;
    }
  }
  return null;
}

/** The first sign-in: the PIN, and a token for next time when remember is on and the portal is new enough. */
export async function signIn(g: NetworkGoggles, pin: string, o: { remember: boolean; ua?: string; fetchFn?: typeof fetch; store?: RememberStore }): Promise<Signed> {
  const digits = device.limits.settings_pin_digits;
  if (!new RegExp(`^\\d{${digits}}$`).test(pin)) throw new Error(`Enter the ${digits}-digit control PIN.`);
  const base = `http://${g.address}`;
  const remote = new NetworkRemote(base, o.fetchFn);
  const login = await remote.login(pin, { remember: o.remember, label: browserLabel(o.ua ?? "") });
  const state = await remote.state();
  if (!login.remembered) return { goggles: g, remote, base, state, entry: null };
  const entry = entryOf(g, login.token);
  rememberGoggles(entry, o.store);
  return { goggles: g, remote, base, state, entry };
}

export function parseBase(input: string): string | null {
  return normalizeGogglesBase(input);
}
