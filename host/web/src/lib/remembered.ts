// The goggles this browser was signed in to on the Wi-Fi network, and the long-lived token each
// portal gave it (Network 0.5.9+). Only the token is kept, never the PIN; the portal keeps its hash
// and forgets it after 30 idle days, a PIN change or a revoke, and then the PIN is asked for once more.
import { normalizeGogglesBase } from "./network-discovery.ts";

export const REMEMBER_KEY = "tg.goggles.tokens";
export const REMEMBER_MAX = 8;

export interface RememberedGoggles {
  /** the goggles' short id; the base URL for goggles that did not tell one */
  key: string;
  /** http://<address> it answered on last time; the address may have moved since */
  base: string;
  token: string;
  /** what the portal knows this browser as, and what we show: "tinkerglass-ab12" or the address */
  name: string;
  /** when it was last connected, ms */
  used: number;
}

export type RememberStore = Pick<Storage, "getItem" | "setItem">;
type Store = RememberStore;

function browserStore(): Store | null {
  try { return typeof localStorage === "undefined" ? null : localStorage; } catch { return null; }
}

const isKey = (s: unknown): s is string => typeof s === "string" && (/^[a-z0-9]{1,16}$/.test(s) || /^http:\/\/[^\s/]{1,80}$/.test(s));

function valid(v: unknown): v is RememberedGoggles {
  if (!v || typeof v !== "object") return false;
  const r = v as Record<string, unknown>;
  return isKey(r.key) && typeof r.base === "string" && normalizeGogglesBase(r.base.replace(/^http:\/\//, "")) === r.base &&
    typeof r.token === "string" && /^[0-9a-f]{48}$/.test(r.token) && typeof r.name === "string" && r.name.length <= 40 &&
    typeof r.used === "number" && Number.isFinite(r.used);
}

/** Newest first. */
export function readRemembered(store: Store | null = browserStore()): RememberedGoggles[] {
  if (!store) return [];
  try {
    const raw: unknown = JSON.parse(store.getItem(REMEMBER_KEY) ?? "[]");
    return Array.isArray(raw) ? raw.filter(valid).sort((a, b) => b.used - a.used).slice(0, REMEMBER_MAX) : [];
  } catch {
    return [];
  }
}

function write(list: RememberedGoggles[], store: Store | null) {
  if (!store) return;
  try { store.setItem(REMEMBER_KEY, JSON.stringify(list.slice(0, REMEMBER_MAX))); } catch { /* private mode or full */ }
}

export function rememberGoggles(entry: RememberedGoggles, store: Store | null = browserStore()) {
  write([entry, ...readRemembered(store).filter((r) => r.key !== entry.key)], store);
}

export function forgetGoggles(key: string, store: Store | null = browserStore()) {
  write(readRemembered(store).filter((r) => r.key !== key), store);
}

/** The entry for a goggles id or a base URL. */
export function findRemembered(keyOrBase: string, store: Store | null = browserStore()): RememberedGoggles | undefined {
  return readRemembered(store).find((r) => r.key === keyOrBase || r.base === keyOrBase);
}

/** "Chrome on Linux": what the goggles list shows for this browser */
export function browserLabel(ua: string): string {
  const browser = /Edg\//.test(ua) ? "Edge" : /Firefox\//.test(ua) ? "Firefox" : /Chrome\/|CriOS\//.test(ua) ? "Chrome" : /Safari\//.test(ua) ? "Safari" : "Browser";
  const os = /iPhone|iPad|iPod/.test(ua) ? "iOS" : /Android/.test(ua) ? "Android" : /Windows/.test(ua) ? "Windows" : /Mac OS X/.test(ua) ? "macOS" : /Linux/.test(ua) ? "Linux" : "";
  return os ? `${browser} on ${os}` : browser;
}
