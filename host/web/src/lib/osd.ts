// Small formatting and reading helpers shared by the OSD pages.
import type { TgdStatus } from "#core/tgd.ts";
import { pairHistory } from "./goggles-picker.ts";
import { normalizeGogglesBase } from "./network-discovery.ts";

/** "loaded/expected" from tgd's health line, or null while it has not reported */
export function modules(s: TgdStatus | null): { loaded: number; expected: number } | null {
  const h = s?.session.health ?? "";
  const loaded = /loaded=(\d+)/.exec(h), expected = /expected=(\d+)/.exec(h);
  return loaded && expected ? { loaded: Number(loaded[1]), expected: Number(expected[1]) } : null;
}

export const kb = (n: number | null | undefined) =>
  n == null ? "--" : n >= 1024 * 1024 ? `${(n / 1024 / 1024).toFixed(2)} MB` : `${Math.max(1, Math.round(n / 1024))} KB`;

/** "12-16 16:20" in the reader's time zone */
export function stamp(iso: string | null | undefined): string {
  if (!iso) return "--";
  const d = new Date(iso);
  if (Number.isNaN(d.getTime())) return "--";
  const p = (n: number) => String(n).padStart(2, "0");
  return `${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`;
}

/** "3 h", "2 d": how long ago, coarse */
export function ago(iso: string | null | undefined, now = Date.now()): string {
  if (!iso) return "";
  const s = Math.max(0, (now - new Date(iso).getTime()) / 1000);
  if (!Number.isFinite(s)) return "";
  return s < 90 ? `${Math.round(s)} s` : s < 5400 ? `${Math.round(s / 60)} min` : s < 129600 ? `${Math.round(s / 3600)} h` : `${Math.round(s / 86400)} d`;
}

export const shortName = (name: string) => name.replace(/^tinkerglass-/, "");

export interface KnownPair { name: string; usb: boolean; host: string | null; version: string }
const HOSTS = "tg.goggles.hosts";

/** every pair this browser knows: USB pairs it connected to, network addresses it saved */
export function knownPairs(): KnownPair[] {
  if (typeof localStorage === "undefined") return [];
  const out: KnownPair[] = pairHistory().filter((p) => p.name).map((p) => ({ name: p.name, usb: true, host: null, version: p.version }));
  let hosts: string[] = [];
  try {
    const v: unknown = JSON.parse(localStorage.getItem(HOSTS) ?? "[]");
    if (Array.isArray(v)) hosts = v.filter((h): h is string => typeof h === "string" && normalizeGogglesBase(h.replace(/^http:\/\//, "")) === h);
  } catch { hosts = []; }
  for (const h of hosts) {
    const host = h.slice(7);
    const named = /^(tinkerglass-[0-9a-f]{4})\.local$/.exec(host)?.[1];
    const known = named ? out.find((p) => p.name === named) : undefined;
    if (known) known.host = host;
    else out.push({ name: named ?? host, usb: false, host, version: "" });
  }
  return out;
}
