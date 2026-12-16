// The network mod's settings (mod.json `config`, contract.json `wifi`), checked as the program
// checks them (src/net_config.c). Copied here so the platform CLI has no import of mod source;
// keep in step with mods/network/web/settings.ts and mods/network/{mod,contract}.json.
/** Which link the switch brings up; there is no off: the switch is the only on/off. */
export type Mode = "hotspot" | "join";
export const MODES: readonly Mode[] = ["hotspot", "join"];
/** Where the radio may scan, join and host (src/wifi_band.c). `5low` is the setting for flying a DJI O3. */
export type Band = "both" | "5low" | "5" | "24";
export const BANDS: readonly Band[] = ["both", "5low", "5", "24"];
export const bandOf = (v: string): Band | undefined => (v === "auto" ? "both" : BANDS.includes(v as Band) ? (v as Band) : undefined);

export const FIELDS = ["mode", "ssid", "psk", "ap_ssid", "ap_psk", "hotspot_5g", "channel", "channel_5g", "band", "country", "portal", "control_pin"] as const;
export type Field = (typeof FIELDS)[number];

export interface Network {
  mode: Mode; ssid: string; psk: string; ap_ssid: string; ap_psk: string; hotspot_5g: boolean;
  channel: number; channel_5g: string; band: Band; country: string; portal: boolean; control_pin: string;
}

export const CHANNELS_5G: readonly string[] = ["36", "40", "44", "48"];
export const DEFAULTS: Network = {"hotspot_5g": true, "mode": "hotspot", "ssid": "", "psk": "", "ap_ssid": "tinkerglass", "ap_psk": "tinkerglass", "channel": 6, "channel_5g": "36", "band": "both", "country": "US", "portal": true, "control_pin": "0000"};
export const AP_ADDRESS = "192.168.4.1";
export const FALLBACK_COUNTRY = "US";
const countries = new Set("AD AE AF AG AI AL AM AO AQ AR AS AT AU AW AX AZ BA BB BD BE BF BG BH BI BJ BL BM BN BO BQ BR BS BT BV BW BY BZ CA CC CD CF CG CH CI CK CL CM CN CO CR CU CV CW CX CY CZ DE DJ DK DM DO DZ EC EE EG EH ER ES ET FI FJ FK FM FO FR GA GB GD GE GF GG GH GI GL GM GN GP GQ GR GS GT GU GW GY HK HM HN HR HT HU ID IE IL IM IN IO IQ IR IS IT JE JM JO JP KE KG KH KI KM KN KP KR KW KY KZ LA LB LC LI LK LR LS LT LU LV LY MA MC MD ME MF MG MH MK ML MM MN MO MP MQ MR MS MT MU MV MW MX MY MZ NA NC NE NF NG NI NL NO NP NR NU NZ OM PA PE PF PG PH PK PL PM PN PR PS PT PW PY QA RE RO RS RU RW SA SB SC SD SE SG SH SI SJ SK SL SM SN SO SR SS ST SV SX SY SZ TC TD TF TG TH TJ TK TL TM TN TO TR TT TV TW TZ UA UG UM US UY UZ VA VC VE VG VI VN VU WF WS YE YT ZA ZM ZW".split(" "));
export const LIMITS = {
  ssidMax: 32, pskMin: 8, pskMax: 63,
  channelMin: 1, channelMax: 13,
  pinDigits: DEFAULTS.control_pin.length,
};

export const apChannel = (n: Pick<Network, "hotspot_5g" | "channel" | "channel_5g">): number => (n.hotspot_5g ? Number(n.channel_5g) : n.channel);

export function bandChannels(band: Band): number[] | null {
  const span = (a: number, b: number, step: number) => Array.from({ length: (b - a) / step + 1 }, (_, i) => a + i * step);
  switch (band) {
    case "both": return null;
    case "5low": return span(36, 48, 4);
    case "5": return [...span(36, 64, 4), ...span(100, 140, 4)];
    case "24": return span(1, 13, 1);
  }
}

const utf8 = new TextEncoder();

function badText(s: string, ascii: boolean): boolean {
  for (const ch of s) {
    const u = ch.codePointAt(0)!;
    if (u < 0x20 || u === 0x7f || ch === '"' || ch === "\\" || (ascii && u > 0x7e)) return true;
  }
  return false;
}

export function invalid(field: Field, value: string): string | null {
  switch (field) {
    case "mode":
      return MODES.includes(value as Mode) ? null : "must be hotspot or join (use the Network switch to stop the link)";
    case "ssid":
    case "ap_ssid": {
      const n = utf8.encode(value).length;
      if (field === "ssid" && n === 0) return null;
      if (n < 1 || n > LIMITS.ssidMax) return `must be 1 to ${LIMITS.ssidMax} bytes${n ? ` (this is ${n})` : ""}`;
      return badText(value, false) ? "cannot contain quotes, backslashes or control characters" : null;
    }
    case "psk":
    case "ap_psk":
      if (badText(value, true)) return "cannot contain quotes, backslashes, control or non-ASCII characters";
      return value.length && (value.length < LIMITS.pskMin || value.length > LIMITS.pskMax)
        ? `must be empty (an open network) or ${LIMITS.pskMin} to ${LIMITS.pskMax} characters (this is ${value.length})` : null;
    case "channel":
      return /^\d{1,3}$/.test(value) && Number(value) >= LIMITS.channelMin && Number(value) <= LIMITS.channelMax
        ? null : `must be ${LIMITS.channelMin} to ${LIMITS.channelMax}`;
    case "channel_5g":
      return CHANNELS_5G.includes(value) ? null : `must be ${CHANNELS_5G.join(", ")}`;
    case "hotspot_5g":
      return ["0", "1", "false", "true", "off", "on"].includes(value) ? null : "must be on or off";
    case "band":
      return bandOf(value) ? null : `must be ${BANDS.join(", ")}`;
    case "country":
      return value === "" || countries.has(value) ? null : "must be a two-letter country code in capitals (US, DE, JP …), or empty";
    case "portal":
      return ["0", "1", "false", "true", "off", "on"].includes(value) ? null : "must be on or off";
    case "control_pin":
      return new RegExp(`^\\d{${LIMITS.pinDigits}}$`).test(value) ? null : `must be ${LIMITS.pinDigits} digits (0 to 9)`;
  }
}

export function fromConfig(cfg: Record<string, string>): Network {
  const ch = /^\d+$/.test(cfg.channel ?? "") ? Number(cfg.channel) : DEFAULTS.channel;
  return {
    hotspot_5g: cfg.hotspot_5g === undefined ? cfg.channel_5g !== "off" : !["false", "off", "0"].includes(cfg.hotspot_5g),
    mode: MODES.includes(cfg.mode as Mode) ? (cfg.mode as Mode) : DEFAULTS.mode,
    ssid: cfg.ssid ?? DEFAULTS.ssid,
    psk: cfg.psk ?? DEFAULTS.psk,
    ap_ssid: cfg.ap_ssid ?? DEFAULTS.ap_ssid,
    ap_psk: cfg.ap_psk ?? DEFAULTS.ap_psk,
    channel: Math.min(Math.max(ch, LIMITS.channelMin), LIMITS.channelMax),
    channel_5g: CHANNELS_5G.includes(cfg.channel_5g ?? "") ? cfg.channel_5g! : DEFAULTS.channel_5g,
    band: bandOf(cfg.band ?? "") ?? DEFAULTS.band,
    country: cfg.country || FALLBACK_COUNTRY,
    portal: cfg.portal === undefined ? DEFAULTS.portal : !["false", "off", "0"].includes(cfg.portal),
    control_pin: invalid("control_pin", cfg.control_pin ?? DEFAULTS.control_pin) ? DEFAULTS.control_pin : (cfg.control_pin ?? DEFAULTS.control_pin),
  };
}

export function toConfig(n: Partial<Network>): Record<string, string> {
  return Object.fromEntries(Object.entries(n).map(([f, v]) => [f, typeof v === "boolean" ? String(Number(v)) : String(v)]));
}

export function problems(n: Partial<Network>): Partial<Record<Field, string>> {
  const out: Partial<Record<Field, string>> = {};
  for (const [f, v] of Object.entries(n) as [Field, Network[Field]][]) {
    const why = invalid(f, String(v));
    if (why) out[f] = why;
  }
  if (n.mode === "join" && n.ssid === "") out.ssid = "is needed to join a network";
  return out;
}

export type PskState = "default" | "open" | "set";
export const pskState = (psk: string): PskState => (psk === DEFAULTS.ap_psk ? "default" : psk ? "set" : "open");
