// `tg clock`: the Clock mod's program from the command line. The program runs on the goggles
// (mods/clock/bin/clock) with the env a menu app gets; this module parses the flags and formats
// its key=value answer. Date and offset math is mods/clock/web/clock.ts, shared with the panel.
import { device } from "../../core/src/contract.ts";
import { shq, type Device } from "../../core/src/device.ts";
import contract from "../../../mods/clock/contract.json" with { type: "json" };
import {
  describeTime, formatLocal, formatOffset, formatUtc, ntpServerError, parseFields, parseLocal, parseOffset,
  parseUtc, weekday, type NtpServer
} from "../../../mods/clock/web/clock.ts";

export interface SetSpec {
  kind: "now" | "epoch" | "utc" | "local";
  /** epoch seconds for `epoch`, or the raw text for `utc` and `local` */
  value?: number | string;
  offsetMinutes?: number;
}

export interface NtpSpec {
  server?: string;
  offsetMinutes?: number;
}

export type ClockCommand =
  | { action: "status" }
  | { action: "set"; spec: SetSpec }
  | { action: "ntp"; spec: NtpSpec };

const GLOBAL = ["json", "serial"];

function checkFlags(flags: Map<string, string | true>, allowed: string[]): void {
  for (const key of flags.keys())
    if (!GLOBAL.includes(key) && !allowed.includes(key)) throw new Error(`unknown flag --${key}`);
}

function requiredString(flags: Map<string, string | true>, key: string): string | undefined {
  const v = flags.get(key);
  if (v === undefined) return undefined;
  if (typeof v !== "string" || !v.trim()) throw new Error(`--${key} needs a value`);
  return v.trim();
}

function offsetFlag(flags: Map<string, string | true>): number | undefined {
  if (!flags.has("offset")) return undefined;
  const v = flags.get("offset");
  if (typeof v !== "string" || !v.trim()) throw new Error("--offset needs ±HH:MM (for example --offset=-06:00)");
  const m = parseOffset(v);
  if (m === null) throw new Error(`--offset must be ±HH:MM or GMT±H[:MM] within 14 hours, not "${v}"`);
  return m;
}

/** Parse the flags and words after `tg clock` without touching a device. */
export function parseClockCommand(flags: Map<string, string | true>, pos: string[] = []): ClockCommand {
  const action = pos[0] ?? "status";
  const rest = pos.slice(1);
  if (action === "status") {
    checkFlags(flags, []);
    if (rest.length) throw new Error(`unexpected argument after status: ${rest[0]}`);
    return { action: "status" };
  }
  if (action === "set") {
    checkFlags(flags, ["epoch", "utc", "local", "offset", "now"]);
    const offsetMinutes = offsetFlag(flags);
    if (flags.has("now") && flags.get("now") !== true) throw new Error("--now takes no value");
    const now = flags.get("now") === true;
    const epochText = requiredString(flags, "epoch");
    const utcText = requiredString(flags, "utc");
    const localText = requiredString(flags, "local");
    let wordNow = false;
    for (const word of rest) {
      if (word === "now" && !wordNow) wordNow = true;
      else throw new Error(`unexpected argument after set: ${word}`);
    }
    const chosen = [now, `epoch=${epochText ?? ""}`, `utc=${utcText ?? ""}`, `local=${localText ?? ""}`, `word=${wordNow}`]
      .filter((s, i) => i === 1 ? epochText !== undefined : i === 2 ? utcText !== undefined : i === 3 ? localText !== undefined : s === true || s === "word=true");
    if (chosen.length > 1) throw new Error("use one of --now, --epoch, --utc or --local");
    if (epochText !== undefined) {
      if (!/^\d+$/.test(epochText) || !Number.isSafeInteger(Number(epochText)))
        throw new Error("--epoch must be non-negative seconds since 1970");
      return { action: "set", spec: { kind: "epoch", value: Number(epochText), offsetMinutes } };
    }
    if (utcText !== undefined) {
      const epoch = parseUtc(utcText);
      if (epoch === null) throw new Error("--utc needs YYYY-MM-DD[THH:MM[:SS]][Z|±HH:MM]");
      return { action: "set", spec: { kind: "utc", value: epoch, offsetMinutes } };
    }
    if (localText !== undefined) {
      // Validate the date too; only the offset may still need the goggles' current one.
      if (!/^\d{4}-\d{2}-\d{2}[T ]\d{2}:\d{2}(?::\d{2})?$/.test(localText) || parseLocal(localText, 0) === null)
        throw new Error("--local needs YYYY-MM-DD HH:MM[:SS]");
      return { action: "set", spec: { kind: "local", value: localText, offsetMinutes } };
    }
    return { action: "set", spec: { kind: "now", offsetMinutes } };
  }
  if (action === "ntp") {
    checkFlags(flags, ["server", "offset"]);
    if (rest.length) throw new Error(`unexpected argument after ntp: ${rest[0]}`);
    const server = requiredString(flags, "server");
    if (server !== undefined) {
      const err = ntpServerError(server);
      if (err) throw new Error(`--server: ${err}`);
    }
    const offsetMinutes = offsetFlag(flags);
    return { action: "ntp", spec: { server, offsetMinutes } };
  }
  throw new Error(`unknown clock command ${action} (use status, set or ntp)`);
}

export interface ClockInfo {
  action: "status" | "set" | "ntp";
  epoch: number;
  offsetMinutes: number;
  source?: string;
  previousEpoch?: number;
  skewS?: number;
  server?: string;
  rttMs?: number;
  stratum?: number;
  ntpServer?: string;
}

const num = (v: string | undefined): number | undefined => {
  if (v === undefined || !/^-?\d+$/.test(v)) return undefined;
  const n = Number(v);
  return Number.isSafeInteger(n) ? n : undefined;
};

/** The typed answer of a clock action, from the program's key=value fields. */
export function clockInfo(fields: Record<string, string>): ClockInfo {
  if (fields.ok !== "1") throw new Error(fields.error || "clock: the mod refused the request");
  const action = fields.action;
  if (action !== "status" && action !== "set" && action !== "ntp") throw new Error("clock: the mod did not name the action");
  const epoch = num(fields.epoch), offsetMinutes = num(fields.offset_minutes);
  if (epoch === undefined || epoch < 0) throw new Error("clock: the mod returned no time");
  if (offsetMinutes === undefined) throw new Error("clock: the mod returned no timezone offset");
  const info: ClockInfo = { action, epoch, offsetMinutes };
  if (fields.source) info.source = fields.source;
  const prev = num(fields.previous_epoch);
  if (prev !== undefined) { info.previousEpoch = prev; info.skewS = epoch - prev; }
  if (fields.server) info.server = fields.server;
  const rtt = num(fields.rtt_ms);
  if (rtt !== undefined) info.rttMs = rtt;
  const stratum = num(fields.stratum);
  if (stratum !== undefined) info.stratum = stratum;
  if (fields.ntp_server !== undefined) info.ntpServer = fields.ntp_server;
  return info;
}

export function clockJson(info: ClockInfo): Record<string, unknown> {
  const base = {
    ok: true,
    action: info.action,
    epoch: info.epoch,
    offset_minutes: info.offsetMinutes,
    offset: formatOffset(info.offsetMinutes),
    timezone: describeTime(info.epoch, info.offsetMinutes).split(" ").at(-1),
    weekday: weekday(info.epoch, info.offsetMinutes),
    local: formatLocal(info.epoch, info.offsetMinutes),
    utc: formatUtc(info.epoch),
  };
  return {
    ...base,
    ...(info.source !== undefined ? { source: info.source } : {}),
    ...(info.previousEpoch !== undefined ? { previous_epoch: info.previousEpoch, skew_s: info.skewS } : {}),
    ...(info.server !== undefined ? { server: info.server } : {}),
    ...(info.rttMs !== undefined ? { rtt_ms: info.rttMs } : {}),
    ...(info.stratum !== undefined ? { stratum: info.stratum } : {}),
    ...(info.ntpServer !== undefined ? { ntp_server: info.ntpServer } : {}),
  };
}

export function clockText(info: ClockInfo): string {
  const when = describeTime(info.epoch, info.offsetMinutes);
  const utc = formatUtc(info.epoch);
  if (info.action === "status") {
    const lines = [`time:       ${when}`, `utc:        ${utc}`, `offset:     ${formatOffset(info.offsetMinutes)} (${info.offsetMinutes} minutes east of UTC)`];
    if (info.ntpServer !== undefined) lines.push(`ntp server: ${info.ntpServer}`);
    return lines.join("\n");
  }
  if (info.action === "set") {
    const skew = info.skewS === undefined ? "" : `; moved ${info.skewS >= 0 ? "+" : ""}${info.skewS} s`;
    return `clock set to ${when} (UTC ${utc}${skew})`;
  }
  const parts = [`clock synced over NTP from ${info.server ?? "the configured server"} to ${when} (UTC ${utc}`];
  if (info.rttMs !== undefined) parts.push(`${info.rttMs} ms`);
  if (info.stratum !== undefined) parts.push(`stratum ${info.stratum}`);
  return `${parts[0]}; ${parts.slice(1).join(", ")})`;
}

/** The mod's program path on the goggles and the env a menu app gets. */
function clockShell(args: string[]): string {
  const id = contract.clock.id;
  const bin = `${device.paths.current}/mods/${id}/bin/${contract.clock.bin}`;
  const env = [
    `TG_MOD_ID=${shq(id)}`,
    "TG_LAUNCHED_BY='request'",
    `TG_RUN_ROOT=${shq(device.paths.run)}`,
    `TG_RUN_DIR=${shq(`${device.paths.run}/${id}`)}`,
    `TG_DATA_DIR=${shq(`${device.paths.data}/${id}`)}`,
    `TG_CONFIG_FILE=${shq(`${device.paths.config}/${id}.conf`)}`,
  ].join(" ");
  return `if [ ! -x ${shq(bin)} ]; then echo 'the tinkerglass on the goggles has no clock mod: install a build with it'; (exit 127); else ${env} ${shq(bin)} ${args.map(shq).join(" ")} 2>&1; fi`;
}

/** Run one action on the goggles and return its fields (also when ok=0). */
export async function runClock(dev: Device, args: string[]): Promise<Record<string, string>> {
  const r = await dev.sh(clockShell(args));
  const fields = parseFields(r.out);
  if (fields.ok === undefined) {
    if (/no clock mod/.test(r.out)) throw new Error(r.out.trim().split("\n").at(-1) ?? "the tinkerglass on the goggles has no clock mod: install a build with it");
    throw new Error(`clock: no answer from the mod${r.out.trim() ? `: ${r.out.trim().slice(-300)}` : ` (exit ${r.code})`}`);
  }
  return fields;
}

/** Run one parsed command; resolves typed info, throws the mod's reason on failure. */
export async function clockCommand(dev: Device, command: ClockCommand): Promise<ClockInfo> {
  if (command.action === "status") return clockInfo(await runClock(dev, ["status"]));
  if (command.action === "set") {
    const { spec } = command;
    let epoch: number;
    if (spec.kind === "now") epoch = Math.floor(Date.now() / 1000);
    else if (spec.kind === "epoch") epoch = spec.value as number;
    else if (spec.kind === "utc") epoch = spec.value as number;
    else {
      let offset = spec.offsetMinutes;
      if (offset === undefined) {
        const status = clockInfo(await runClock(dev, ["status"]));
        offset = status.offsetMinutes;
      }
      const parsed = parseLocal(spec.value as string, offset);
      if (parsed === null) throw new Error("--local needs a real date and time: YYYY-MM-DD HH:MM[:SS]");
      epoch = parsed;
    }
    const args = ["set", `--epoch=${epoch}`];
    if (spec.offsetMinutes !== undefined) args.push(`--offset=${spec.offsetMinutes}`);
    return clockInfo(await runClock(dev, args));
  }
  const args = ["ntp"];
  if (command.spec.server !== undefined) args.push(`--server=${command.spec.server}`);
  if (command.spec.offsetMinutes !== undefined) args.push(`--offset=${command.spec.offsetMinutes}`);
  return clockInfo(await runClock(dev, args));
}

export { parseOffset, describeTime, type NtpServer };
