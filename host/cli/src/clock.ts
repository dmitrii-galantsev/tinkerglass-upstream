// `tg clock`: the goggles' time. The command line, answer fields and wording follow the Clock mod's
// `tg clock` (users/dgalants/clock), so one command reads the same with or without that mod; here
// the call is made from the host (core/src/clock.ts) and needs no mod on the goggles. `ntp` is the
// mod's alone.
import {
  describeTime, formatLocal, formatOffset, formatUtc, hostOffsetMinutes, parseLocal, parseOffset, parseUtc,
  readClock, setClock, weekday,
} from "../../core/src/clock.ts";
import type { Device } from "../../core/src/device.ts";
import { requirePermissive } from "../../core/src/selinux.ts";

export interface SetSpec {
  kind: "now" | "epoch" | "utc" | "local";
  /** epoch seconds for `epoch` and `utc`, or the raw text for `local` */
  value?: number | string;
  offsetMinutes?: number;
}

export type ClockCommand =
  | { action: "status" }
  | { action: "set"; spec: SetSpec };

const GLOBAL = ["json", "serial", "goggles"];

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
    const epochText = requiredString(flags, "epoch");
    const utcText = requiredString(flags, "utc");
    const localText = requiredString(flags, "local");
    let wordNow = false;
    for (const word of rest) {
      if (word === "now" && !wordNow) wordNow = true;
      else throw new Error(`unexpected argument after set: ${word}`);
    }
    const chosen = [flags.get("now") === true, epochText !== undefined, utcText !== undefined, localText !== undefined, wordNow].filter(Boolean);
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
      // the date is checked here; only the offset may still come from the goggles
      if (!/^\d{4}-\d{2}-\d{2}[T ]\d{2}:\d{2}(?::\d{2})?$/.test(localText) || parseLocal(localText, 0) === null)
        throw new Error("--local needs YYYY-MM-DD HH:MM[:SS]");
      return { action: "set", spec: { kind: "local", value: localText, offsetMinutes } };
    }
    return { action: "set", spec: { kind: "now", offsetMinutes } };
  }
  if (action === "ntp") throw new Error("tg clock ntp needs the Clock mod (users/dgalants/clock); here use status or set");
  throw new Error(`unknown clock command ${action} (use status or set)`);
}

export interface ClockInfo {
  action: "status" | "set";
  epoch: number;
  offsetMinutes: number;
  source?: string;
  previousEpoch?: number;
  skewS?: number;
  /** status: this computer's time and how far the goggles are from it (goggles minus host) */
  hostEpoch?: number;
  driftS?: number;
  /** the goggles did not report their timezone: the offset shown is UTC */
  offsetUnknown?: boolean;
}

export function clockJson(info: ClockInfo): Record<string, unknown> {
  return {
    ok: true,
    action: info.action,
    epoch: info.epoch,
    offset_minutes: info.offsetMinutes,
    offset: formatOffset(info.offsetMinutes),
    timezone: describeTime(info.epoch, info.offsetMinutes).split(" ").at(-1),
    weekday: weekday(info.epoch, info.offsetMinutes),
    local: formatLocal(info.epoch, info.offsetMinutes),
    utc: formatUtc(info.epoch),
    ...(info.source !== undefined ? { source: info.source } : {}),
    ...(info.previousEpoch !== undefined ? { previous_epoch: info.previousEpoch, skew_s: info.skewS } : {}),
    ...(info.hostEpoch !== undefined ? { host_epoch: info.hostEpoch, drift_s: info.driftS } : {}),
    ...(info.offsetUnknown ? { offset_known: false } : {}),
  };
}

/** `90 d 3 h 2 min 5 s` of a time difference in seconds. */
function spanText(seconds: number): string {
  let rest = Math.abs(seconds);
  const parts: string[] = [];
  for (const [unit, name] of [[86400, "d"], [3600, "h"], [60, "min"], [1, "s"]] as const) {
    const n = Math.floor(rest / unit);
    rest -= n * unit;
    if (n) parts.push(`${n} ${name}`);
  }
  return parts.join(" ") || "0 s";
}

export function clockText(info: ClockInfo): string {
  const when = describeTime(info.epoch, info.offsetMinutes);
  const utc = formatUtc(info.epoch);
  if (info.action === "set") {
    const skew = info.skewS === undefined ? "" : `; moved ${info.skewS >= 0 ? "+" : ""}${info.skewS} s`;
    return `clock set to ${when} (UTC ${utc}${skew}); the RTC is written, so it survives a reboot`;
  }
  const lines = [`time:       ${when}`, `utc:        ${utc}`, `offset:     ${formatOffset(info.offsetMinutes)} (${info.offsetMinutes} minutes east of UTC)${info.offsetUnknown ? ", not reported by the goggles" : ""}`];
  if (info.hostEpoch !== undefined && info.driftS !== undefined)
    lines.push(`this host:  ${describeTime(info.hostEpoch, hostOffsetMinutes(info.hostEpoch))}`,
      `difference: ${Math.abs(info.driftS) < 2 ? "none" : `goggles ${spanText(info.driftS)} ${info.driftS < 0 ? "behind" : "ahead"}`}`);
  return lines.join("\n");
}

async function status(dev: Device): Promise<ClockInfo> {
  const g = await readClock(dev);
  const hostEpoch = Math.floor(Date.now() / 1000);
  return {
    action: "status", epoch: g.epoch, offsetMinutes: g.offsetMinutes ?? 0, ...(g.offsetMinutes === null ? { offsetUnknown: true } : {}),
    hostEpoch, driftS: g.epoch - hostEpoch,
  };
}

/** Run one parsed command; throws the reason on failure. */
export async function clockCommand(dev: Device, command: ClockCommand, log?: (s: string) => void): Promise<ClockInfo> {
  if (command.action === "status") return status(dev);
  const { spec } = command;
  const before = await readClock(dev);
  // like the mod: the goggles' own zone stays unless --offset says otherwise (this computer's when they report none)
  const offset = spec.offsetMinutes ?? before.offsetMinutes ?? hostOffsetMinutes(Math.floor(Date.now() / 1000));
  let time: number | (() => number);
  if (spec.kind === "epoch" || spec.kind === "utc") time = spec.value as number;
  else if (spec.kind === "local") {
    const parsed = parseLocal(spec.value as string, offset);
    if (parsed === null) throw new Error("--local needs a real date and time: YYYY-MM-DD HH:MM[:SS]");
    time = parsed;
  } else time = () => Math.floor(Date.now() / 1000);   // read when the call is sent, after duss_shell's setup
  requirePermissive(dev);
  const { epoch } = await setClock(dev, time, offset, { log });
  return { action: "set", epoch, offsetMinutes: offset, source: "manual", previousEpoch: before.epoch, skewS: epoch - before.epoch };
}
