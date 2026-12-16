// Device over the system `adb` binary (platform-tools). Works next to a
// running adb server and `adb shell` in another terminal.
import { execFile, spawnSync } from "node:child_process";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { device, devPath, firmwareFromBuild, INTERACTIVE_SHELL, type FirmwareInfo } from "../../core/src/contract.ts";
import type { Args } from "./registry.ts";
import { parseRc, shq, sleep, wrapRc, type Device, type ShellResult } from "../../core/src/device.ts";
import { connected, stayedEnforcing } from "../../core/src/selinux.ts";

const ADB = process.env.ADB ?? "adb";

function adb(args: string[], opts: { input?: Uint8Array; binary?: boolean; timeoutMs?: number } = {}): Promise<{ out: Buffer; err: string; code: number }> {
  return new Promise((resolve) => {
    const p = execFile(ADB, args, { encoding: "buffer", maxBuffer: 64 << 20, timeout: opts.timeoutMs ?? 120_000 }, (e, out, err) => {
      const code = e ? (typeof (e as { code?: unknown }).code === "number" ? (e as { code: number }).code : -1) : 0;
      resolve({ out: out as Buffer, err: (err as Buffer).toString(), code });
    });
    if (opts.input) p.stdin?.end(Buffer.from(opts.input));
  });
}

export function adbAvailable(): boolean {
  return spawnSync(ADB, ["version"], { encoding: "utf8" }).status === 0;
}

export interface Target { serial?: string; goggles?: string }

export function target(a: Args): Target {
  const s = a.flags.get("serial"), g = a.flags.get("goggles");
  if (s === true || s === "") throw new Error("--serial needs a value: --serial=SERIAL");
  if (g === true || g === "") throw new Error("--goggles needs a name, four hex digits or t:NUMBER");
  if (g && s) throw new Error("use --goggles or --serial, not both");
  const goggles = g || (!s && process.env.TG_GOGGLES);
  if (!goggles) return { serial: s || process.env.ANDROID_SERIAL || undefined };
  if (!/^(?:(?:tinkerglass-)?[a-f0-9]{4}|t:[1-9]\d*)$/i.test(goggles)) throw new Error("--goggles needs a name, four hex digits or t:NUMBER");
  return { goggles: goggles.toLowerCase().replace(/^tinkerglass-/, "") };
}

interface Transport { serial: string; state: string; transportId?: string; usb?: string }

export async function adbDevices(): Promise<Transport[]> {
  const r = await adb(["devices", "-l"]);
  if (r.code) throw new Error(`adb devices -l: ${r.err.trim() || "failed"}`);
  return r.out.toString().split("\n").slice(1).flatMap(line => {
    const [serial, state] = line.trim().split(/\s+/);
    const transportId = line.match(/\btransport_id:(\d+)\b/)?.[1];
    const usb = line.match(/\busb:(\S+)/)?.[1];
    return state ? [{ serial, state, transportId, usb }] : [];
  });
}

const probe = `
[ -f ${shq(device.paths.ui_binary)} ] || exit 0
echo "build $(getprop ${device.init.build_properties[0]})"
grep '^version ' ${shq(devPath("current", device.files.index))} 2>/dev/null
saved=$(cat ${shq(devPath("data", `${device.network.mod}/${device.network.id_file}`))} 2>/dev/null)
case "$saved" in
  *[!0-9a-fA-F]*) ;;
  ????) echo "saved $saved"; exit 0 ;;
esac
best=
for d in ${device.adb_identity.wifi_interfaces}; do
  [ -e "$d/phy80211" ] || [ -e "$d/wireless" ] || continue
  n=\${d##*wlan}
  case "$n" in *[!0-9]*) continue;; esac
  if [ -z "$best" ] || [ "$n" -lt "$best" ]; then best=$n; iface=$d; fi
done
if [ -n "$best" ]; then echo "mac $(cat "$iface/address" 2>/dev/null)"; fi
echo "receipt $(cat ${shq(devPath("state", device.files.install_id))} 2>/dev/null)"`;

async function identify(d: Transport) {
  if (!d.transportId) return null;
  const r = await adb(["-t", d.transportId, "shell", probe], { timeoutMs: 5000 });
  const text = r.out.toString().replaceAll("\r", "");
  const build = text.match(/^build (.*)$/m)?.[1].trim();
  if (r.code || build === undefined) return null;
  const mac = text.match(/^mac (.*)$/m)?.[1].replace(/[:\s-]/g, "").match(/^[a-f0-9]{12}/i)?.[0];
  const receipt = text.match(/^receipt [^ ]+ ([a-f0-9]{4,})/im)?.[1];
  const saved = text.match(/^saved ([a-f0-9]{4})$/im)?.[1];
  const id = (saved ?? mac ?? receipt)?.slice(-4).toLowerCase() ?? null;
  return { ...d, id, name: id && `tinkerglass-${id}`, firmware: firmwareFromBuild(build) ?? (build || null),
    version: text.match(/^version (\S+)/m)?.[1] ?? null };
}

export async function listGoggles(devs?: Transport[]) {
  const online = (devs ?? await adbDevices()).filter(d => d.state === "device");
  const rows = await Promise.all(online.map(identify));
  return rows.filter(row => row !== null);
}

export function describeGoggles(rows: Awaited<ReturnType<typeof listGoggles>>): string {
  return rows.map(r => `${r.name ?? "unknown name"}  t:${r.transportId}  TinkerGlass ${r.version ?? "not detected"}  firmware ${r.firmware ?? "unknown"}`).join("\n") || "No goggles identified over ADB (enable ADB one pair at a time with ./tg adb).";
}

export async function selectTransport({ serial, goggles }: Target): Promise<Transport> {
  const devs = (await adbDevices()).filter(d => d.state === "device" && (!serial || d.serial === serial));
  if (!devs.length && serial) throw new Error(`device ${serial} not connected (adb devices)`);
  if (!devs.length) throw new Error("no ADB device: connect the goggles and run ./tg adb to enable ADB");
  if (!goggles && devs.length === 1) return { ...devs[0], transportId: undefined };
  const rows = await listGoggles(devs);
  const matches = rows.filter(r => goggles === r.id || goggles === `t:${r.transportId}`);
  if (matches.length === 1) return matches[0];
  const why = !goggles ? "several ADB devices" : matches.length ? `several goggles match ${goggles}` : `no goggles match ${goggles}`;
  throw new Error(`${why}; use --goggles NAME or --goggles t:NUMBER (or --serial=S for a unique serial)\n${describeGoggles(rows)}`);
}

export class AdbDevice implements Device {
  readonly label: string;
  readonly serial: string | undefined;
  /** set by selinux.ts `connected` */
  firmware!: FirmwareInfo;
  permissive = true;
  private sel: string[];
  private readonly goggles?: string;

  constructor(serial?: string, transportId?: string, goggles?: string) {
    this.serial = serial;
    this.goggles = goggles;
    this.sel = transportId ? ["-t", transportId] : serial ? ["-s", serial] : [];
    this.label = goggles ? `adb ${goggles}` : serial ? `adb ${serial}` : "adb";
  }

  interactive(): number {
    return spawnSync(ADB, [...this.sel, "shell", "-t", INTERACTIVE_SHELL], { stdio: "inherit" }).status ?? 1;
  }

  async sh(cmd: string): Promise<ShellResult> {
    const r = await adb([...this.sel, "shell", wrapRc(cmd)]);
    if (r.code !== 0 && !r.out.length) throw new Error(`adb: ${r.err.trim() || "failed"}`);
    return parseRc(r.out.toString("utf8"));
  }

  async push(path: string, data: Uint8Array, mode = 0o644): Promise<void> {
    const dir = mkdtempSync(join(tmpdir(), "tg-push-"));
    try {
      const f = join(dir, "f");
      writeFileSync(f, data);
      const r = await adb([...this.sel, "push", f, path]);
      if (r.code !== 0) throw new Error(`adb push ${path}: ${r.err.trim() || r.out.toString().trim()}`);
      await this.sh(`chmod ${mode.toString(8)} ${shq(path)}`);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  /** One `adb push` per destination directory and one shell for the modes, instead of a push and
   *  a chmod per file. */
  async pushMany(files: { path: string; data: Uint8Array; mode: number }[]): Promise<void> {
    const dir = mkdtempSync(join(tmpdir(), "tg-push-"));
    try {
      const byDir = new Map<string, string[]>();
      files.forEach((f, i) => {
        const at = f.path.lastIndexOf("/");
        const dest = f.path.slice(0, at + 1), name = f.path.slice(at + 1);
        if (!name || at < 0) throw new Error(`adb push: ${f.path} is not a file path`);
        const local = join(dir, String(i));
        mkdirSync(local);
        writeFileSync(join(local, name), f.data);
        byDir.set(dest, [...(byDir.get(dest) ?? []), join(local, name)]);
      });
      for (const [dest, locals] of byDir) {
        const r = await adb([...this.sel, "push", ...locals, dest]);
        if (r.code !== 0) throw new Error(`adb push to ${dest}: ${r.err.trim() || r.out.toString().trim()}`);
      }
      // older adbd take shell commands of at most 4 KB
      const cmds: string[] = [];
      for (const f of files) {
        const c = `chmod ${f.mode.toString(8)} ${shq(f.path)}`;
        if (cmds.length && cmds[cmds.length - 1].length + c.length < 3000) cmds[cmds.length - 1] += ` && ${c}`;
        else cmds.push(c);
      }
      for (const c of cmds) {
        const r = await this.sh(c);
        if (r.code !== 0) throw new Error(`chmod after adb push: ${r.out.trim() || `exit ${r.code}`}`);
      }
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  async pull(path: string): Promise<Uint8Array> {
    const dir = mkdtempSync(join(tmpdir(), "tg-pull-"));
    try {
      const f = join(dir, "f");
      const r = await adb([...this.sel, "pull", path, f]);
      if (r.code !== 0) throw new Error(`adb pull ${path}: ${r.err.trim() || r.out.toString().trim()}`);
      return new Uint8Array(readFileSync(f));
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  async reconnect(): Promise<void> {
    if (this.goggles) {
      const d = await selectTransport({ goggles: this.goggles });
      this.sel = ["-t", d.transportId!];
      return;
    }
    await adb([...this.sel, "wait-for-device"], { timeoutMs: 20_000 });
    await sleep(500);
  }
}

export async function connectDevice(selection: Target): Promise<AdbDevice> {
  if (!adbAvailable()) throw new Error("adb not found: install Android platform-tools (or set $ADB)");
  const d = await selectTransport(selection);
  const dev = new AdbDevice(d.serial, d.transportId, selection.goggles);
  await connected(dev);
  if (!dev.permissive) process.stderr.write(`warning: ${stayedEnforcing(dev.firmware)}\n`);
  return dev;
}
