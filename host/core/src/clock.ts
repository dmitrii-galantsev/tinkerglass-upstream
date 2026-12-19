// The goggles' clock. It lives in the GFSK RTC (there is no /dev/rtc), which only DJI's DUSS
// sys_event_set_date writes; a bare `date` changes system time but not the RTC, so the next boot
// restores the old time. contract/clock.json has the call and why it is routed so.
import clockContract from "../../../contract/clock.json" with { type: "json" };
import { retrying, shq, sleep, type Device } from "./device.ts";

const C = clockContract.clock;

export interface GogglesClock {
  /** seconds since the epoch (UTC) */
  epoch: number;
  /** minutes east of UTC, as the goggles' `date` reports it; null when unreadable */
  offsetMinutes: number | null;
  timezone: string | null;
}

/** Local-time offset of this computer at `epoch`, in minutes east of UTC (DST included). */
export const hostOffsetMinutes = (epoch: number): number => -new Date(epoch * 1000).getTimezoneOffset();

// Date and offset math below follows mods/clock/web/clock.ts of the Clock mod (the same words and
// forms), so `tg clock` reads the same with or without that mod.

export interface DateParts { year: number; month: number; day: number; hour: number; minute: number; second: number }

const pad = (n: number, width = 2) => String(n).padStart(width, "0");

/** Minutes east from a UTC offset: "+05:30", "-06:00", "-0600", "GMT-6", "UTC", "Z"; null when not one. */
export function parseOffset(value: string): number | null {
  const s = value.trim();
  if (!s) return null;
  if (/^(?:GMT|UTC|Z)$/i.test(s)) return 0;
  const m = /^(?:GMT|UTC)?([+-])(\d{1,2})(?::?(\d{2}))?$/i.exec(s);
  if (!m) return null;
  const hours = Number(m[2]), minutes = m[3] === undefined ? 0 : Number(m[3]);
  if (minutes > 59) return null;
  const total = (hours * 60 + minutes) * (m[1] === "-" ? -1 : 1);
  return Math.abs(total) <= C.offset_limit_minutes ? total : null;
}

export function formatOffset(minutes: number): string {
  const abs = Math.abs(minutes);
  return `${minutes < 0 ? "-" : "+"}${pad(Math.floor(abs / 60))}:${pad(abs % 60)}`;
}

/** "GMT-6", "GMT+5:30" */
export function formatOffsetLabel(minutes: number): string {
  const abs = Math.abs(minutes);
  const h = Math.floor(abs / 60), m = abs % 60;
  return `GMT${minutes < 0 ? "-" : "+"}${h}${m ? `:${pad(m)}` : ""}`;
}

export function partsOf(epoch: number, offsetMinutes: number): DateParts {
  const d = new Date((epoch + offsetMinutes * 60) * 1000);
  return { year: d.getUTCFullYear(), month: d.getUTCMonth() + 1, day: d.getUTCDate(), hour: d.getUTCHours(), minute: d.getUTCMinutes(), second: d.getUTCSeconds() };
}

function validDay(year: number, month: number, day: number): boolean {
  if (month < 1 || month > 12 || day < 1) return false;
  const leap = year % 4 === 0 && (year % 100 !== 0 || year % 400 === 0);
  return day <= [31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][month - 1];
}

export function validateParts(p: DateParts): string | null {
  if (!Number.isInteger(p.year) || p.year < C.year_min || p.year > C.year_max) return `year must be ${C.year_min} to ${C.year_max}`;
  if (!Number.isInteger(p.month) || p.month < 1 || p.month > 12) return "month must be 1 to 12";
  if (!Number.isInteger(p.day) || !validDay(p.year, p.month, p.day)) return "day is not in that month";
  if (!Number.isInteger(p.hour) || p.hour < 0 || p.hour > 23) return "hour must be 0 to 23";
  if (!Number.isInteger(p.minute) || p.minute < 0 || p.minute > 59) return "minute must be 0 to 59";
  if (!Number.isInteger(p.second) || p.second < 0 || p.second > 59) return "second must be 0 to 59";
  return null;
}

/** `YYYY-MM-DD HH:MM:SS` of `epoch` in a zone `offsetMinutes` east of UTC. */
export function formatLocal(epoch: number, offsetMinutes: number): string {
  const p = partsOf(epoch, offsetMinutes);
  return `${pad(p.year, 4)}-${pad(p.month)}-${pad(p.day)} ${pad(p.hour)}:${pad(p.minute)}:${pad(p.second)}`;
}

export const formatUtc = (epoch: number): string => formatLocal(epoch, 0);

const WEEKDAYS = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"];
export const weekday = (epoch: number, offsetMinutes: number): string => WEEKDAYS[new Date((epoch + offsetMinutes * 60) * 1000).getUTCDay()] ?? "?";

/** "Wed 2026-12-16 13:59:20 GMT-6" */
export const describeTime = (epoch: number, offsetMinutes: number): string =>
  `${weekday(epoch, offsetMinutes)} ${formatLocal(epoch, offsetMinutes)} ${formatOffsetLabel(offsetMinutes)}`;

/** "YYYY-MM-DD[ T]HH:MM[:SS][Z|±HH:MM]" (a date alone is midnight). */
export function parseDateTime(value: string): { parts: DateParts; offsetMinutes?: number } | null {
  const m = /^(\d{4})-(\d{2})-(\d{2})(?:[T ](\d{2}):(\d{2})(?::(\d{2}))?)?(Z|[+-]\d{2}:?\d{2})?$/.exec(value.trim());
  if (!m) return null;
  const parts: DateParts = {
    year: Number(m[1]), month: Number(m[2]), day: Number(m[3]),
    hour: m[4] === undefined ? 0 : Number(m[4]), minute: m[5] === undefined ? 0 : Number(m[5]), second: m[6] === undefined ? 0 : Number(m[6]),
  };
  if (validateParts(parts)) return null;
  let offsetMinutes: number | undefined;
  if (m[7] === "Z") offsetMinutes = 0;
  else if (m[7] !== undefined) {
    const parsed = parseOffset(m[7]);
    if (parsed === null) return null;
    offsetMinutes = parsed;
  }
  return { parts, offsetMinutes };
}

const partsEpoch = (p: DateParts, offsetMinutes: number): number =>
  Math.floor(Date.UTC(p.year, p.month - 1, p.day, p.hour, p.minute, p.second) / 1000) - offsetMinutes * 60;

/** `--utc`: a timestamp without a zone is UTC; Z or an explicit offset is honoured. */
export function parseUtc(value: string): number | null {
  const d = parseDateTime(value);
  return d ? partsEpoch(d.parts, d.offsetMinutes ?? 0) : null;
}

/** `--local`: a local time in the given zone; the value itself carries none. */
export function parseLocal(value: string, offsetMinutes: number): number | null {
  const d = parseDateTime(value);
  return !d || d.offsetMinutes !== undefined ? null : partsEpoch(d.parts, offsetMinutes);
}

/** The 9 bytes of sys_event_set_date: local time (year u16 LE, month, day, hour, min, sec) and
 *  the UTC offset as int16 LE minutes east. */
export function clockPayload(epoch: number, offsetMinutes: number): Uint8Array {
  if (!Number.isInteger(epoch) || epoch < 0) throw new Error("epoch must be a non-negative integer");
  if (!Number.isInteger(offsetMinutes) || Math.abs(offsetMinutes) > C.offset_limit_minutes) throw new Error(`bad UTC offset ${offsetMinutes} minutes (within ${C.offset_limit_minutes})`);
  const t = partsOf(epoch, offsetMinutes);
  const why = validateParts(t);
  if (why) throw new Error(why);
  const p = new Uint8Array(9);
  const v = new DataView(p.buffer);
  v.setUint16(0, t.year, true);
  p[2] = t.month;
  p[3] = t.day;
  p[4] = t.hour;
  p[5] = t.minute;
  p[6] = t.second;
  v.setInt16(7, offsetMinutes, true);
  return p;
}

const hex = (b: Uint8Array) => [...b].map((x) => x.toString(16).padStart(2, "0")).join("");

/** The goggles' time, read with their own `date`. */
export async function readClock(dev: Device): Promise<GogglesClock> {
  const r = await dev.sh("date +%s; date +%z; getprop persist.sys.timezone");
  const [s, z, tz] = r.out.split("\n").map((l) => l.trim());
  if (r.code !== 0 || !/^\d+$/.test(s ?? "")) throw new Error(`cannot read the goggles' clock: ${r.out.trim().slice(-200) || `exit ${r.code}`}`);
  const m = /^([+-])(\d{2})(\d{2})$/.exec(z ?? "");
  return { epoch: Number(s), offsetMinutes: m ? (m[1] === "-" ? -1 : 1) * (Number(m[2]) * 60 + Number(m[3])) : null, timezone: tz || null };
}

/** duss_shell's answer to the call: routed, answered with one byte, and that byte is 0. */
export function parseDussOutput(text: string): void {
  if (!/failed count: 0\//.test(text)) throw new Error(text.includes("-1007") ? "the DUSS call could not be routed (-1007)" : "the DUSS call did not complete");
  const len = /resp_len[\s:=]*(\d+)/.exec(text);
  if (!len) throw new Error("the DUSS call returned no response length");
  if (Number(len[1]) !== 1) throw new Error(`sys_event_set_date returned ${len[1]} bytes, expected 1`);
  const data = /resp_data:\s*([0-9a-fA-F]{2})/.exec(text);
  if (!data) throw new Error("the DUSS call returned no response");
  if (parseInt(data[1], 16) !== 0) throw new Error(`sys_event_set_date returned result ${parseInt(data[1], 16)}`);
}

const savedConfig = `${C.config}.tgsave`;

/** The temporary config and flock files go; a config the goggles had before comes back. Runs
 *  after every attempt. */
const cleanup = (dev: Device) =>
  retrying(dev, async () => {
    await dev.sh(`rm -f ${shq(C.config)} ${C.flock_glob}; if [ -e ${shq(savedConfig)} ]; then mv ${shq(savedConfig)} ${shq(C.config)}; fi`);
  }, 4);

const lastSyncLine = async (dev: Device) =>
  (await dev.sh(`logcat -d -t ${C.logcat_lines} 2>/dev/null | grep -F ${shq(C.sync_log)} | tail -n 1`)).out.trim();

export interface SetClockResult {
  epoch: number;
  offsetMinutes: number;
  payload: string;
  /** the goggles' clock read back after the call */
  after: GogglesClock;
}

export interface SetClockOptions {
  log?: (s: string) => void;
  /** gap between looks at logcat for the RTC write, and how long to look (default: the contract's) */
  confirmPollMs?: number;
  confirmS?: number;
}

/** Sets the goggles' clock to `epoch` in the zone `offsetMinutes` east of UTC. A function gives
 *  "now": it is read again right before the call is sent, after the seconds duss_shell's config
 *  step takes. Throws unless the call was answered with 0 and logcat shows the GFSK RTC write;
 *  the temporary shell config and flock files are removed either way. */
export async function setClock(dev: Device, time: number | (() => number), offsetMinutes: number, opts: SetClockOptions = {}): Promise<SetClockResult> {
  const at = () => (typeof time === "function" ? time() : time);
  clockPayload(at(), offsetMinutes);   // refuse a bad time or offset before touching the goggles
  let epoch = at();
  let payload = "";
  const log = opts.log ?? (() => {});
  const sh = shq(C.duss_shell);
  const before = await lastSyncLine(dev);
  try {
    await dev.sh(`if [ -e ${shq(C.config)} ]; then cp -p ${shq(C.config)} ${shq(savedConfig)}; fi`);
    const cfg = await dev.sh(`${sh} config ${C.config_id} ${C.config_mid} ${C.route_host} ${C.self_service} ${C.self_role}`);
    if (cfg.code !== 0) throw new Error(`cannot configure duss_shell: ${cfg.out.trim().slice(-200)}`);
    log(`duss_shell routed through ${C.route_host}`);
    epoch = at();
    payload = hex(clockPayload(epoch, offsetMinutes));
    const sent = await withTimeout(
      dev.sh(`${sh} ${C.msg_config_id} msg_send host_id=${C.target_host} cmd_set=${C.cmd_set} cmd_id=${C.cmd_id} data=0x${payload}`),
      C.timeout_s * 1000, "duss_shell msg_send");
    if (sent.code !== 0) {
      const down = /host no response|Connection refused/.test(sent.out) ? `; the GFSK agent (${C.route_host}) is not running: Analog puts the 2.4 GHz module to sleep and stops it about a minute after the goggles' start. Power-cycle the goggles and run this again within 60 s of the start, or leave Analog (a digital aircraft in DJI's list, or close the camera view), wait a few seconds for the agent to restart, and run it again` : "";
      throw new Error(`duss_shell msg_send failed: ${sent.out.trim().slice(-200)}${down}`);
    }
    parseDussOutput(sent.out);
    log("sys_event_set_date answered 0");
    const deadline = Date.now() + (opts.confirmS ?? C.confirm_s) * 1000;
    for (;;) {
      const now = await lastSyncLine(dev);
      if (now && now !== before) break;
      if (Date.now() > deadline) throw new Error(`the call was answered but logcat shows no "${C.sync_log}" within ${opts.confirmS ?? C.confirm_s} s: the RTC may not be written`);
      await sleep(opts.confirmPollMs ?? 500);
    }
    log("GFSK RTC written");
  } finally {
    await cleanup(dev);
  }
  const after = await readClock(dev);
  if (Math.abs(after.epoch - epoch) > C.tolerance_s) throw new Error(`the call succeeded but the goggles read ${after.epoch}, expected about ${epoch}`);
  return { epoch, offsetMinutes, payload, after };
}

function withTimeout<T>(p: Promise<T>, ms: number, what: string): Promise<T> {
  let t: ReturnType<typeof setTimeout>;
  return Promise.race([p, new Promise<never>((_, rej) => { t = setTimeout(() => rej(new Error(`${what} did not answer in ${ms / 1000} s`)), ms); })]).finally(() => clearTimeout(t));
}
