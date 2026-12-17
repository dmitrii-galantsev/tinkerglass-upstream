// Clock values and date/offset math shared by the panel, `tg clock` and the tests. The C program
// (src/clock_core.c) builds the same payload from the same contract values.
import contract from "../contract.json" with { type: "json" };
import manifest from "../mod.json" with { type: "json" };

/** Manifest index of the hidden entry the panel launches (menu[1] in mod.json). */
export const PANEL_ENTRY = 1;
export const RESULT_FILE = contract.clock.result_file;
export const NTP_SERVER_DEFAULT = manifest.config.ntp_server.default;
export const YEAR_MIN = contract.time.year_min;
export const YEAR_MAX = contract.time.year_max;
export const OFFSET_LIMIT = contract.time.offset_limit_minutes;
/** How long the panel waits for one request: both DUSS calls can time out, after an NTP query. */
export const PANEL_WAIT_MS = contract.duss.timeout_ms * 2 + contract.ntp.timeout_ms + 5000;

export interface DateParts {
  year: number;
  month: number;
  day: number;
  hour: number;
  minute: number;
  second: number;
}

const pad = (n: number, width = 2) => String(n).padStart(width, "0");

/** Parse the key=value lines the program writes (the first occurrence of a key wins, as in its config). */
export function parseFields(text: string): Record<string, string> {
  const out: Record<string, string> = {};
  for (const raw of text.split(/\r?\n/)) {
    const line = raw.trim();
    if (!line) continue;
    const eq = line.indexOf("=");
    if (eq <= 0) continue;
    const key = line.slice(0, eq);
    if (!(key in out)) out[key] = line.slice(eq + 1);
  }
  return out;
}

/** One line per field, values sanitised so a field cannot become another line. */
export function fieldsText(fields: Record<string, string | number | undefined>): string {
  let text = "";
  for (const [key, value] of Object.entries(fields)) {
    if (value === undefined) continue;
    text += `${key}=${String(value).replace(/[\r\n\0]/g, " ")}\n`;
  }
  return text;
}

/** Minutes east from a UTC offset: "+05:30", "-06:00", "-0600", "GMT-6", "UTC", "Z". */
export function parseOffset(value: string): number | null {
  const s = value.trim();
  if (!s) return null;
  if (/^(?:GMT|UTC|Z)$/i.test(s)) return 0;
  const m = /^(?:GMT|UTC)?([+-])(\d{1,2})(?::?(\d{2}))?$/i.exec(s);
  if (!m) return null;
  const hours = Number(m[2]), minutes = m[3] === undefined ? 0 : Number(m[3]);
  if (minutes > 59) return null;
  const total = (hours * 60 + minutes) * (m[1] === "-" ? -1 : 1);
  return Math.abs(total) <= OFFSET_LIMIT ? total : null;
}

export function formatOffset(minutes: number): string {
  if (!Number.isInteger(minutes)) throw new Error("offset is not an integer");
  const sign = minutes < 0 ? "-" : "+";
  const abs = Math.abs(minutes);
  return `${sign}${pad(Math.floor(abs / 60))}:${pad(abs % 60)}`;
}

export function formatOffsetLabel(minutes: number): string {
  const sign = minutes < 0 ? "-" : "+";
  const abs = Math.abs(minutes);
  const h = Math.floor(abs / 60), m = abs % 60;
  return m ? `GMT${sign}${h}:${pad(m)}` : `GMT${sign}${h}`;
}

function validDay(year: number, month: number, day: number): boolean {
  if (month < 1 || month > 12 || day < 1) return false;
  const leap = year % 4 === 0 && (year % 100 !== 0 || year % 400 === 0);
  const days = [31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][month - 1];
  return day <= days;
}

/** Date fields in a local zone shifted by offsetMinutes from UTC. */
export function partsOf(epoch: number, offsetMinutes: number): DateParts {
  const d = new Date((epoch + offsetMinutes * 60) * 1000);
  return {
    year: d.getUTCFullYear(), month: d.getUTCMonth() + 1, day: d.getUTCDate(),
    hour: d.getUTCHours(), minute: d.getUTCMinutes(), second: d.getUTCSeconds(),
  };
}

export function validateParts(p: DateParts): string | null {
  if (!Number.isInteger(p.year) || p.year < YEAR_MIN || p.year > YEAR_MAX) return `year must be ${YEAR_MIN} to ${YEAR_MAX}`;
  if (!Number.isInteger(p.month) || p.month < 1 || p.month > 12) return "month must be 1 to 12";
  if (!Number.isInteger(p.day) || !validDay(p.year, p.month, p.day)) return "day is not in that month";
  if (!Number.isInteger(p.hour) || p.hour < 0 || p.hour > 23) return "hour must be 0 to 23";
  if (!Number.isInteger(p.minute) || p.minute < 0 || p.minute > 59) return "minute must be 0 to 59";
  if (!Number.isInteger(p.second) || p.second < 0 || p.second > 59) return "second must be 0 to 59";
  return null;
}

export function formatLocal(epoch: number, offsetMinutes: number): string {
  const p = partsOf(epoch, offsetMinutes);
  return `${pad(p.year, 4)}-${pad(p.month)}-${pad(p.day)} ${pad(p.hour)}:${pad(p.minute)}:${pad(p.second)}`;
}

export function formatUtc(epoch: number): string {
  return formatLocal(epoch, 0);
}

const WEEKDAYS = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"];
export function weekday(epoch: number, offsetMinutes: number): string {
  return WEEKDAYS[new Date((epoch + offsetMinutes * 60) * 1000).getUTCDay()] ?? "?";
}

/** "Wed 2026-12-16 13:59:20 GMT-6" */
export function describeTime(epoch: number, offsetMinutes: number): string {
  return `${weekday(epoch, offsetMinutes)} ${formatLocal(epoch, offsetMinutes)} ${formatOffsetLabel(offsetMinutes)}`;
}

/** The 9-byte sys_event_set_date payload as lower-case hex. */
export function datePayloadHex(epoch: number, offsetMinutes: number): string {
  if (!Number.isInteger(epoch) || epoch < 0) throw new Error("epoch must be a non-negative integer");
  if (!Number.isInteger(offsetMinutes) || Math.abs(offsetMinutes) > OFFSET_LIMIT)
    throw new Error(`offset must be within ${OFFSET_LIMIT} minutes of UTC`);
  const p = partsOf(epoch, offsetMinutes);
  const why = validateParts(p);
  if (why) throw new Error(why);
  const bytes = [
    p.year & 0xff, (p.year >> 8) & 0xff, p.month, p.day, p.hour, p.minute, p.second,
    offsetMinutes & 0xff, (offsetMinutes >> 8) & 0xff,
  ];
  return bytes.map((b) => b.toString(16).padStart(2, "0")).join("");
}

/** Parse "YYYY-MM-DD[ T]HH:MM[:SS][Z|±HH:MM]" (a date alone is midnight). */
export function parseDateTime(value: string): { parts: DateParts; offsetMinutes?: number } | null {
  const m = /^(\d{4})-(\d{2})-(\d{2})(?:[T ](\d{2}):(\d{2})(?::(\d{2}))?)?(Z|[+-]\d{2}:?\d{2})?$/.exec(value.trim());
  if (!m) return null;
  const parts: DateParts = {
    year: Number(m[1]), month: Number(m[2]), day: Number(m[3]),
    hour: m[4] === undefined ? 0 : Number(m[4]), minute: m[5] === undefined ? 0 : Number(m[5]),
    second: m[6] === undefined ? 0 : Number(m[6]),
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

/** Epoch seconds from the fields with the given UTC offset (local time): naive UTC minus offset. */
export function partsEpoch(p: DateParts, offsetMinutes: number): number {
  return Math.floor(Date.UTC(p.year, p.month - 1, p.day, p.hour, p.minute, p.second) / 1000) - offsetMinutes * 60;
}

/** `--utc`: a timestamp without a zone is UTC; Z or an explicit offset is honoured. */
export function parseUtc(value: string): number | null {
  const d = parseDateTime(value);
  if (!d) return null;
  return partsEpoch(d.parts, d.offsetMinutes ?? 0);
}

/** `--local`: a local time in the goggles' zone (or the explicit --offset); no zone in the value. */
export function parseLocal(value: string, offsetMinutes: number): number | null {
  const d = parseDateTime(value);
  if (!d || d.offsetMinutes !== undefined) return null;
  return partsEpoch(d.parts, offsetMinutes);
}

export interface NtpServer {
  host: string;
  port: number;
}

/** HOST or HOST:PORT from the setting and --server. */
export function parseNtpServer(value: string, defaultPort = contract.ntp.port): NtpServer | null {
  const s = value.trim();
  if (!s || /[\s\x00-\x1f\x7f]/.test(s) || s.includes("=")) return null;
  if ((s.match(/:/g) ?? []).length > 1) return null; // IPv6 literals are not supported here
  const i = s.lastIndexOf(":");
  const host = i < 0 ? s : s.slice(0, i), portText = i < 0 ? undefined : s.slice(i + 1);
  if (!host || !/^[A-Za-z0-9.-]+$/.test(host)) return null;
  if (portText !== undefined && !/^[1-9]\d{0,4}$/.test(portText)) return null;
  const port = portText === undefined ? defaultPort : Number(portText);
  if (port < 1 || port > 65535) return null;
  return { host, port };
}

export function ntpServerError(value: string): string | null {
  if (!value.trim()) return "the NTP server is empty";
  return parseNtpServer(value) ? null : "the NTP server must be HOST or HOST:PORT (an IPv4 address or hostname)";
}
