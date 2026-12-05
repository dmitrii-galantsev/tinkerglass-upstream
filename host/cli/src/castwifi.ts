// `tg screencast wifi`: Screen Cast's Wi-Fi settings from the command line. The values are checked
// here as the bridge checks them (mods/screencast/web/settings.ts); the password is shown only
// when asked for.
import {
  DEFAULTS, discoverable, invalid, NET_MODES, problems, pskState, reach, type Field, type NetMode, type Wifi,
} from "../../../mods/screencast/web/settings.ts";

/** The flag of each setting. */
const FLAG: Record<Field, string> = {
  net: "mode", ssid: "ssid", psk: "psk", channel: "channel", port: "port", discovery: "discovery", discoveryPort: "discovery-port",
};
/** Flags the command takes besides the settings. */
const OTHER = ["show-psk", "json", "serial", "permissive"];

/** The settings the flags change, checked; an unknown flag is refused rather than ignored (a
 *  mistyped password flag must not look like it worked). */
export function wifiChanges(flags: Map<string, string | true>): Partial<Wifi> {
  const known = Object.values(FLAG);
  for (const k of flags.keys()) if (!known.includes(k) && !OTHER.includes(k)) throw new Error(`unknown flag --${k}`);
  const out: Partial<Wifi> = {};
  for (const [field, flag] of Object.entries(FLAG) as [Field, string][]) {
    const v = flags.get(flag);
    if (v === undefined) continue;
    if (v === true) throw new Error(field === "psk" ? "--psk needs a value: --psk=PASSWORD, or --psk= for an open network" : `--${flag} needs a value`);
    if (field === "discovery") {
      if (v !== "on" && v !== "off") throw new Error("--discovery must be on or off");
      out.discovery = v === "on";
      continue;
    }
    const why = invalid(field, v);
    if (why) throw new Error(`--${flag} ${why}`);
    if (field === "net") out.net = v as NetMode;
    else if (field === "ssid" || field === "psk") out[field] = v;
    else out[field] = Number(v);
  }
  return out;
}

const MODE: Record<NetMode, string> = {
  off: "off: USB only",
  ap: "ap: the goggles' own hotspot",
  join: "join: the goggles join a network",
};
const PSK = { default: "the public default: change it (--psk=)", open: "none: an open network", set: "set (--show-psk shows it)" };

/** Human lines; the password only with `showPsk`. */
export function wifiText(w: Wifi, showPsk: boolean): string {
  const r = reach(w);
  const lines = [
    `network:   ${MODE[w.net]}`,
    `name:      ${w.ssid}`,
    `password:  ${showPsk ? (w.psk || "(none: an open network)") : PSK[pskState(w.psk)]}`,
    `channel:   ${w.channel} (2.4 GHz, hotspot only)`,
    `stream:    TCP ${w.port}; discovery ${w.discovery ? `on UDP ${w.discoveryPort}` : "off"}`,
  ];
  if (r.address) lines.push(`address:   ${r.address}`);
  else if (w.net === "join") lines.push(`address:   given by the network's DHCP${discoverable(w) ? "; --discover finds it" : ""}`);
  if (w.discovery && !discoverable(w)) lines.push(`note: tg screencast --discover asks UDP ${DEFAULTS.discoveryPort} only: use --host`);
  for (const [f, why] of Object.entries(problems(w))) lines.push(`warning: the bridge refuses the stored --${FLAG[f as Field]}: it ${why}`);
  lines.push(
    w.net === "off" ? "watch:     tg screencast (USB)" : `watch:     ${r.commands.join("   or   ")}`,
    "The More menu's Screen Cast entry reads this when it starts; tg screencast without --host or --discover always uses USB.",
  );
  return lines.join("\n");
}

/** For --json: the password's state, its value only with `showPsk`. */
export function wifiJson(w: Wifi, showPsk: boolean) {
  const { psk, ...rest } = w;
  const r = reach(w);
  return { ...rest, pskState: pskState(psk), ...(showPsk ? { psk } : {}), address: r.address, commands: r.commands, problems: problems(w) };
}

export const WIFI_USAGE = `tg screencast wifi [--mode=${NET_MODES.join("|")}] [--ssid=NAME] [--psk=PASSWORD] [--channel=1..13] [--port=N] [--discovery=on|off] [--discovery-port=N] [--show-psk]`;
