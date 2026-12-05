// Screen Cast's Wi-Fi settings (mod.json `config`), checked as the bridge checks them
// (bridge/wifi.c: check_cfg, wifi_config). Shared by the panel and `tg screencast wifi`.
import { device } from "#core/contract.ts";
import manifest from "../mod.json" with { type: "json" };

export type NetMode = "off" | "ap" | "join";
export const NET_MODES: readonly NetMode[] = ["off", "ap", "join"];

/** The config key of each setting. */
export const KEY = {
  net: "net", ssid: "wifi_ssid", psk: "wifi_psk", channel: "wifi_channel",
  port: "wifi_port", discovery: "wifi_discovery", discoveryPort: "wifi_discovery_port",
} as const;
export type Field = keyof typeof KEY;

export interface Wifi {
  net: NetMode;
  ssid: string;
  psk: string;
  channel: number;
  port: number;
  discovery: boolean;
  discoveryPort: number;
}

const c = manifest.config;
export const DEFAULTS: Wifi = {
  net: c.net.default as NetMode, ssid: c.wifi_ssid.default, psk: c.wifi_psk.default, channel: c.wifi_channel.default,
  port: Number(c.wifi_port.default), discovery: c.wifi_discovery.default, discoveryPort: Number(c.wifi_discovery_port.default),
};
/** The goggles' address on their own hotspot. */
export const AP_ADDRESS = device.wifi.ap_address;
export const LIMITS = {
  ssidMax: device.wifi.ssid_max, pskMin: device.wifi.psk_min, pskMax: device.wifi.psk_max,
  channelMin: device.wifi.channel_min, channelMax: device.wifi.channel_max,
};

const utf8 = new TextEncoder();

/** Quotes, backslashes and control characters go into hostapd's and wpa_supplicant's files
 *  unescaped, so the bridge refuses them; `ascii`: anything outside printable ASCII too. */
function badText(s: string, ascii: boolean): boolean {
  for (const ch of s) {
    const u = ch.codePointAt(0)!;
    if (u < 0x20 || u === 0x7f || ch === '"' || ch === "\\" || (ascii && u > 0x7e)) return true;
  }
  return false;
}

const integer = (s: string, min: number, max: number) => /^\d{1,6}$/.test(s) && Number(s) >= min && Number(s) <= max;

/** Why the bridge would refuse `value` (as stored: bool "1"/"0", numbers in decimal) for `field`, or null. */
export function invalid(field: Field, value: string): string | null {
  switch (field) {
    case "net":
      return NET_MODES.includes(value as NetMode) ? null : "must be off, ap or join";
    case "ssid": {
      const n = utf8.encode(value).length;
      if (n < 1 || n > LIMITS.ssidMax) return `must be 1 to ${LIMITS.ssidMax} bytes${n ? ` (this is ${n})` : ""}`;
      return badText(value, false) ? "cannot contain quotes, backslashes or control characters" : null;
    }
    case "psk":
      if (badText(value, true)) return "cannot contain quotes, backslashes, control or non-ASCII characters";
      return value.length && (value.length < LIMITS.pskMin || value.length > LIMITS.pskMax)
        ? `must be empty (an open network) or ${LIMITS.pskMin} to ${LIMITS.pskMax} characters (this is ${value.length})` : null;
    case "channel":
      return integer(value, LIMITS.channelMin, LIMITS.channelMax) ? null : `must be ${LIMITS.channelMin} to ${LIMITS.channelMax}`;
    case "port":
    case "discoveryPort":
      return integer(value, 1, 65535) ? null : "must be a port, 1 to 65535";
    case "discovery":
      return value === "1" || value === "0" ? null : "must be 1 or 0";
  }
}

/** The settings as the bridge uses them: a missing or unusable value is its default, a channel out of range the nearest one. */
export function fromConfig(cfg: Record<string, string>): Wifi {
  const v = (f: Field) => cfg[KEY[f]];
  const port = (f: "port" | "discoveryPort") => (invalid(f, v(f) ?? "") ? DEFAULTS[f] : Number(v(f)));
  const ch = /^\d+$/.test(v("channel") ?? "") ? Number(v("channel")) : DEFAULTS.channel;
  return {
    net: NET_MODES.includes(v("net") as NetMode) ? (v("net") as NetMode) : DEFAULTS.net,
    ssid: v("ssid") ?? DEFAULTS.ssid,
    psk: v("psk") ?? DEFAULTS.psk,
    channel: Math.min(Math.max(ch, LIMITS.channelMin), LIMITS.channelMax),
    port: port("port"),
    discovery: !["0", "false", "off"].includes(v("discovery") ?? ""),
    discoveryPort: port("discoveryPort"),
  };
}

/** A value as the goggles store it: bool "1"/"0", numbers in decimal. */
const stored = (v: Wifi[Field]) => (typeof v === "boolean" ? (v ? "1" : "0") : String(v));

/** Values as the goggles store them, keyed by config key. */
export function toConfig(w: Partial<Wifi>): Record<string, string> {
  return Object.fromEntries((Object.entries(w) as [Field, Wifi[Field]][]).map(([f, v]) => [KEY[f], stored(v)]));
}

/** What the bridge refuses of these settings, by field. */
export function problems(w: Partial<Wifi>): Partial<Record<Field, string>> {
  const out: Partial<Record<Field, string>> = {};
  for (const [f, v] of Object.entries(w) as [Field, Wifi[Field]][]) {
    const why = invalid(f, stored(v));
    if (why) out[f] = why;
  }
  return out;
}

export type PskState = "default" | "open" | "set";
/** The password without showing it: the public default, none (an open network), or one of the user's. */
export const pskState = (psk: string): PskState => (psk === DEFAULTS.psk ? "default" : psk ? "set" : "open");

/** Whether `tg screencast --discover` finds the bridge: it asks the default discovery port only. */
export const discoverable = (w: Wifi) => w.discovery && w.discoveryPort === DEFAULTS.discoveryPort;

/** Where a PC reaches the bridge: its address when it is known here (the hotspot's), and the
 *  `tg screencast` lines that connect to it. */
export function reach(w: Wifi): { address: string | null; commands: string[] } {
  if (w.net === "off") return { address: null, commands: ["tg screencast"] };
  const port = w.port === DEFAULTS.port ? "" : `:${w.port}`;
  const commands: string[] = [];
  if (w.net === "ap") commands.push(`tg screencast --host=${AP_ADDRESS}${port}`);
  if (discoverable(w)) commands.push("tg screencast --discover");
  else if (w.net === "join") commands.push(`tg screencast --host=ADDRESS${port}`);
  return { address: w.net === "ap" ? AP_ADDRESS : null, commands };
}
