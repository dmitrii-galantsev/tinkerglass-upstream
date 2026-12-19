// Buttons, from the host: evdev events written into the same input devices the hardware buttons
// use (contract `keys`), by one shell process (`keysScript`) or, for a single change, toybox
// `sendevent` (`keyScript`). For UI work by hand (web remote) and by agents (`tg dev key`).
import { device } from "./contract.ts";
import { shOk, type Device } from "./device.ts";

export type KeyName = keyof typeof device.keys;
export const KEYS = Object.keys(device.keys) as KeyName[];

export const isKey = (s: string): s is KeyName => (KEYS as string[]).includes(s);

/** Shell line for one key: tap (down, hold, up), down or up. Each change is followed by SYN_REPORT. */
export function keyScript(name: KeyName, action: "tap" | "down" | "up" = "tap", holdMs: number = device.key_hold_ms): string {
  const k = device.keys[name];
  const node = `${device.paths.input_dir}/${k.dev}`;
  const ev = (v: number) => `sendevent ${node} ${k.type} ${k.code} ${v} && sendevent ${node} 0 0 0`;
  if (action === "down") return ev(1);
  if (action === "up") return ev(0);
  return `${ev(1)} && sleep ${Math.max(0.02, holdMs / 1000).toFixed(2)} && ${ev(0)}`;
}

/** One struct input_event of the goggles' 64-bit kernel (timeval 16, type 2, code 2, value 4; the kernel stamps
 *  the time itself), as the octal escapes of a printf format. */
const evdev = (type: number, code: number, value: number) => {
  const b = new Uint8Array(24);
  const v = new DataView(b.buffer);
  v.setUint16(16, type, true);
  v.setUint16(18, code, true);
  v.setInt32(20, value, true);
  return Array.from(b, (x) => `\\${x.toString(8).padStart(3, "0")}`).join("");
};

/** The whole press sequence as one shell script. A `sendevent` process costs ~270 ms on the goggles, which put
 *  taps ~1 s apart; here each change is one write of the key and its SYN_REPORT through printf, so `gapMs`
 *  between the release and the next press is the sleep and little else. `inputDir` is for tests. */
export function keysScript(keys: KeyName[], opts: { holdMs?: number; gapMs?: number; inputDir?: string } = {}): string {
  const hold = Math.max(0.02, (opts.holdMs ?? device.key_hold_ms) / 1000).toFixed(3);
  const gap = Math.max(0, opts.gapMs ?? 250) / 1000;
  const dir = opts.inputDir ?? device.paths.input_dir;
  const fds = new Map<string, number>();
  const lines: string[] = [];
  for (const name of keys) {
    const node = `${dir}/${device.keys[name].dev}`;
    if (!fds.has(node)) { fds.set(node, 3 + fds.size); lines.push(`exec ${fds.get(node)}>${node}`); }
  }
  keys.forEach((name, i) => {
    const k = device.keys[name], fd = fds.get(`${dir}/${k.dev}`)!;
    const write = (v: number) => `printf '${evdev(k.type, k.code, v)}${evdev(0, 0, 0)}' >&${fd}`;
    lines.push(write(1), `sleep ${hold}`, write(0));
    if (i < keys.length - 1 && gap > 0) lines.push(`sleep ${gap.toFixed(3)}`);
  });
  return lines.join("\n");
}

/** Press keys one after another, e.g. ["DOWN", "DOWN", "OK"]. `oneProcess` writes them all from one shell
 *  (keysScript); without it each change is a `sendevent`, the path validated on the goggles. */
export async function pressKeys(dev: Device, keys: KeyName[], opts: { holdMs?: number; gapMs?: number; oneProcess?: boolean } = {}): Promise<void> {
  if (!keys.length) return;
  if (opts.oneProcess) { await shOk(dev, keysScript(keys, opts)); return; }
  const gap = Math.max(0, opts.gapMs ?? 250) / 1000;
  await shOk(dev, keys.map((k) => keyScript(k, "tap", opts.holdMs)).join(` && sleep ${gap.toFixed(2)} && `));
}
