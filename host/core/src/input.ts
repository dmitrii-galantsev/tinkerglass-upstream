// Buttons, from the host: evdev events written into the same input devices the hardware buttons
// use (contract `keys`), by shell builtins in one script (`keysScript`: tg dev key, tg mcp, tg ui)
// or by toybox `sendevent` (`keyScript`: the web remote).
import { device } from "./contract.ts";
import { SHELL_HELPERS, shOk, type Device } from "./device.ts";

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
 *  the time itself), as \0ooo escapes, which mksh's `print` and POSIX `printf %b` both turn into the bytes. */
const evdev = (type: number, code: number, value: number) => {
  const b = new Uint8Array(24);
  const v = new DataView(b.buffer);
  v.setUint16(16, type, true);
  v.setUint16(18, code, true);
  v.setInt32(20, value, true);
  return Array.from(b, (x) => `\\0${x.toString(8).padStart(3, "0")}`).join("");
};

/** Lines that open the input devices of `keys` (fd 3, 4, ...) and a function per key and change, `k_<KEY>_1`
 *  (down) and `k_<KEY>_0` (up), each one write of the key and its SYN_REPORT. `inputDir` is for tests. */
export function keyWriters(keys: KeyName[], inputDir: string = device.paths.input_dir): string[] {
  const fds = new Map<string, number>();
  const lines: string[] = [];
  for (const name of new Set(keys)) {
    const k = device.keys[name], node = `${inputDir}/${k.dev}`;
    if (!fds.has(node)) { fds.set(node, 3 + fds.size); lines.push(`exec ${fds.get(node)}>${node}`); }
    for (const v of [1, 0]) lines.push(`k_${name}_${v}() { wr '${evdev(k.type, k.code, v)}${evdev(0, 0, 0)}' >&${fds.get(node)}; }`);
  }
  return lines;
}

/** One tap of `name` with `keyWriters` loaded: down, hold, up. */
export const tapLine = (name: KeyName, holdMs: number = device.key_hold_ms) =>
  `k_${name}_1 && zz ${Math.max(0.02, holdMs / 1000).toFixed(3)} && k_${name}_0`;

/** The whole press sequence as one shell script, with no program started for a press: `gapMs` between the
 *  release and the next press is the wait and little else. `inputDir` is for tests. */
export function keysScript(keys: KeyName[], opts: { holdMs?: number; gapMs?: number; inputDir?: string } = {}): string {
  const gap = Math.max(0, opts.gapMs ?? 250) / 1000;
  const lines = [SHELL_HELPERS, ...keyWriters(keys, opts.inputDir)];
  keys.forEach((name, i) => {
    lines.push(tapLine(name, opts.holdMs));
    if (i < keys.length - 1 && gap > 0) lines.push(`zz ${gap.toFixed(3)}`);
  });
  return lines.join("\n");
}

/** Press keys one after another, e.g. ["DOWN", "DOWN", "OK"]. `oneProcess` writes them all by shell builtins
 *  (keysScript); without it each change is a `sendevent`. */
export async function pressKeys(dev: Device, keys: KeyName[], opts: { holdMs?: number; gapMs?: number; oneProcess?: boolean } = {}): Promise<void> {
  if (!keys.length) return;
  if (opts.oneProcess) { await shOk(dev, keysScript(keys, opts)); return; }
  const gap = Math.max(0, opts.gapMs ?? 250) / 1000;
  await shOk(dev, keys.map((k) => keyScript(k, "tap", opts.holdMs)).join(` && sleep ${gap.toFixed(2)} && `));
}
