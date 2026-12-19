// The goggles' clock. It lives in the GFSK RTC (there is no /dev/rtc), which only DJI's DUSS
// sys_event_set_date writes; a bare `date` changes system time but not the RTC, so the next boot
// restores the old time. contract/device.json "clock" has the call and why it is routed so.
import { device } from "./contract.ts";
import { retrying, shq, sleep, type Device } from "./device.ts";

const C = device.clock;

export interface GogglesClock {
  /** seconds since the epoch (UTC) */
  epoch: number;
  /** minutes east of UTC, as the goggles' `date` reports it; null when unreadable */
  offsetMinutes: number | null;
  timezone: string | null;
}

/** Local-time offset of this computer at `epoch`, in minutes east of UTC (DST included). */
export const hostOffsetMinutes = (epoch: number): number => -new Date(epoch * 1000).getTimezoneOffset();

/** "+05:30", "-06:00" or whole minutes ("-360") → minutes east of UTC. */
export function parseOffset(text: string): number {
  const t = text.trim();
  const m = /^([+-]?)(\d{1,2}):(\d{2})$/.exec(t);
  const minutes = m ? (m[1] === "-" ? -1 : 1) * (Number(m[2]) * 60 + Number(m[3])) : /^[+-]?\d+$/.test(t) ? Number(t) : NaN;
  if (!Number.isInteger(minutes) || Math.abs(minutes) > C.offset_limit_minutes)
    throw new Error(`bad UTC offset ${JSON.stringify(text)} (use ±HH:MM, up to ±${Math.floor(C.offset_limit_minutes / 60)}:00)`);
  return minutes;
}

export const formatOffset = (minutes: number): string => {
  const a = Math.abs(minutes);
  return `${minutes < 0 ? "-" : "+"}${String(Math.floor(a / 60)).padStart(2, "0")}:${String(a % 60).padStart(2, "0")}`;
};

/** `YYYY-MM-DD HH:MM:SS` of `epoch` in a zone `offsetMinutes` east of UTC. */
export function formatLocal(epoch: number, offsetMinutes: number): string {
  return new Date((epoch + offsetMinutes * 60) * 1000).toISOString().slice(0, 19).replace("T", " ");
}

/** The 9 bytes of sys_event_set_date: local time (year u16 LE, month, day, hour, min, sec) and
 *  the UTC offset as int16 LE minutes east. */
export function clockPayload(epoch: number, offsetMinutes: number): Uint8Array {
  if (!Number.isInteger(epoch) || epoch < 0) throw new Error(`bad time ${epoch}`);
  if (!Number.isInteger(offsetMinutes) || Math.abs(offsetMinutes) > C.offset_limit_minutes) throw new Error(`bad UTC offset ${offsetMinutes} minutes`);
  const t = new Date((epoch + offsetMinutes * 60) * 1000);
  const year = t.getUTCFullYear();
  if (year < C.year_min || year > C.year_max) throw new Error(`year ${year} is outside ${C.year_min} to ${C.year_max}`);
  const p = new Uint8Array(9);
  const v = new DataView(p.buffer);
  v.setUint16(0, year, true);
  p[2] = t.getUTCMonth() + 1;
  p[3] = t.getUTCDate();
  p[4] = t.getUTCHours();
  p[5] = t.getUTCMinutes();
  p[6] = t.getUTCSeconds();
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

/** Sets the goggles' clock to `epoch` in the zone `offsetMinutes` east of UTC. Throws unless the
 *  call was answered with 0 and logcat shows the GFSK RTC write; the temporary shell config and
 *  flock files are removed either way. */
export async function setClock(dev: Device, epoch: number, offsetMinutes: number, opts: SetClockOptions = {}): Promise<SetClockResult> {
  const payload = hex(clockPayload(epoch, offsetMinutes));
  const log = opts.log ?? (() => {});
  const sh = shq(C.duss_shell);
  const before = await lastSyncLine(dev);
  try {
    await dev.sh(`if [ -e ${shq(C.config)} ]; then cp -p ${shq(C.config)} ${shq(savedConfig)}; fi`);
    const cfg = await dev.sh(`${sh} config ${C.config_id} ${C.config_mid} ${C.route_host} ${C.self_service} ${C.self_role}`);
    if (cfg.code !== 0) throw new Error(`cannot configure duss_shell: ${cfg.out.trim().slice(-200)}`);
    log(`duss_shell routed through ${C.route_host}`);
    const sent = await withTimeout(
      dev.sh(`${sh} ${C.msg_config_id} msg_send host_id=${C.target_host} cmd_set=${C.cmd_set} cmd_id=${C.cmd_id} data=0x${payload}`),
      C.timeout_s * 1000, "duss_shell msg_send");
    if (sent.code !== 0) throw new Error(`duss_shell msg_send failed: ${sent.out.trim().slice(-200)}`);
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
