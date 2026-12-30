// Device over the system `adb` binary (platform-tools). Works next to a
// running adb server and `adb shell` in another terminal.
import { execFile, spawn, spawnSync, type ChildProcessWithoutNullStreams } from "node:child_process";
import { createReadStream, mkdirSync, mkdtempSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { connect, type Socket } from "node:net";
import { homedir, tmpdir } from "node:os";
import { dirname, isAbsolute, join } from "node:path";
import { detectPlatform, device, devPath, firmwareFromBuild, firmwareInfo, type FirmwareInfo } from "../../core/src/contract.ts";
import { parseRc, shq, sleep, wrapRc, type Device, type ShellResult } from "../../core/src/device.ts";
import type { Pipe } from "../../core/src/link.ts";
import { connected } from "../../core/src/selinux.ts";

const ADB = process.env.ADB ?? "adb";

function adb(args: string[], opts: { input?: Uint8Array; binary?: boolean; timeoutMs?: number } = {}): Promise<{ out: Buffer; err: string; code: number; missing?: boolean }> {
  return new Promise((resolve) => {
    const p = execFile(ADB, args, { encoding: "buffer", maxBuffer: 64 << 20, timeout: opts.timeoutMs ?? 120_000 }, (e, out, err) => {
      const code = e ? (typeof (e as { code?: unknown }).code === "number" ? (e as { code: number }).code : -1) : 0;
      resolve({ out: out as Buffer, err: (err as Buffer).toString(), code, missing: (e as { code?: unknown } | null)?.code === "ENOENT" });
    });
    if (opts.input) p.stdin?.end(Buffer.from(opts.input));
  });
}

/** The goggles' server as a control protocol pipe: its socket (connected by the caller) carries the
 *  frames, `shell` is the process that started it (ADB's shell; in tests the server itself), whose
 *  stdout said it was ready. Fails once either ends (with the end of the shell's output); closing
 *  it closes both, which ends the server. */
export function socketPipe(sock: Socket, shell: ChildProcessWithoutNullStreams, what: string, onClose?: () => void): Pipe {
  const chunks: Uint8Array[] = [];
  let ended: Error | null = null, wake: (() => void) | null = null, said = "";
  let shellGone: string | null = null;
  const end = (why: string) => { ended ??= new Error(`${why}${said.trim() ? `: ${said.trim()}` : ""}`); wake?.(); };
  sock.on("data", (c: Buffer) => { chunks.push(new Uint8Array(c)); wake?.(); });
  // "close" comes after the last data: what the server sent before it ended is read first
  sock.on("close", () => end(shellGone ?? `${what} closed the connection`));
  sock.on("error", (e) => end(`${what}: ${e.message}`));
  const collect = (c: Buffer) => { said = (said + c.toString()).slice(-400); };
  shell.stdout.on("data", collect);
  shell.stderr.on("data", collect);
  // the server's last frames (a refusal's Welcome and Closing) can still be on their way through
  // ADB's forward when the shell ends: the socket gets a moment to deliver them
  shell.on("close", (code, sig) => {
    shellGone = `${what} ended (${sig ?? `exit ${code}`})`;
    if (sock.destroyed) { end(shellGone); return; }
    setTimeout(() => { end(shellGone!); sock.destroy(); }, 1000).unref();
  });
  shell.on("error", (e) => end(`${what}: ${e.message}`));
  shell.stdin.on("error", () => {});
  return {
    send: (d) => new Promise<void>((ok, fail) => {
      if (ended) { fail(ended); return; }
      sock.write(d, (e) => (e ? fail(ended ?? e) : ok()));
    }),
    async recv() {
      while (!chunks.length) {
        if (ended) throw ended;
        await new Promise<void>((ok) => { wake = ok; });
        wake = null;
      }
      return chunks.shift()!;
    },
    async close() {
      sock.destroy();
      shell.stdin.end();
      if (shell.exitCode === null && shell.signalCode === null) setTimeout(() => shell.kill(), 1000).unref();
      onClose?.();
    },
  };
}

/** Resolves once the process printed `line` on its stdout; fails when it ends first or after
 *  `timeoutMs` (with what it said). */
export function readyLine(p: ChildProcessWithoutNullStreams, line: string, timeoutMs: number, what: string): Promise<void> {
  return new Promise((ok, fail) => {
    let out = "", err = "";
    const done = (e?: Error) => {
      clearTimeout(t);
      p.stdout.off("data", onOut);
      p.off("close", onClose);
      if (e) fail(e); else ok();
    };
    const said = () => (err + out).trim().slice(-400);
    const onOut = (c: Buffer) => { out += c.toString(); if (out.split(/\r?\n/).includes(line)) done(); };
    const onClose = (code: number | null, sig: string | null) => done(new Error(`${what} ended before it was ready (${sig ?? `exit ${code}`})${said() ? `: ${said()}` : ""}`));
    // a program that cannot start says so with "error" (and maybe no "close"); kept on: a late one would throw
    p.on("error", (e) => done(new Error(`${what} could not start: ${e.message}`)));
    const t = setTimeout(() => done(new Error(`${what} was not ready within ${timeoutMs / 1000} s${said() ? `: ${said()}` : ""}`)), timeoutMs);
    p.stdout.on("data", onOut);
    p.stderr.on("data", (c: Buffer) => { err = (err + c.toString()).slice(-400); });
    p.on("close", onClose);
  });
}

export function adbAvailable(): boolean {
  return spawnSync(ADB, ["version"], { encoding: "utf8" }).status === 0;
}

export interface Target { serial?: string; goggles?: string }

/** The pair a command names: --goggles (or TG_GOGGLES), else --serial (or ANDROID_SERIAL); a name on the command
 *  line wins over a serial from the environment. */
export function target(o: Target): Target {
  const g = o.goggles;
  // Commander fills --serial from ANDROID_SERIAL: that one ranks below TG_GOGGLES
  const s = o.serial === process.env.ANDROID_SERIAL ? undefined : o.serial;
  if (g && s) throw new Error("use --goggles or --serial, not both");
  const goggles = g || (!s && process.env.TG_GOGGLES);
  if (!goggles) return { serial: s || process.env.ANDROID_SERIAL || undefined };
  if (!/^(?:(?:tinkerglass-)?[a-f0-9]{4}|t:[1-9]\d*)$/i.test(goggles)) throw new Error("--goggles needs a name, four hex digits or t:NUMBER");
  return { goggles: goggles.toLowerCase().replace(/^tinkerglass-/, "") };
}

/** The pair of `target` for a program that tg starts: it calls `connectCliUsb` and `connectDevice` without one. */
export function targetEnv(o: Target): NodeJS.ProcessEnv {
  const { goggles = "", serial = "" } = target(o);
  return { TG_GOGGLES: goggles, ANDROID_SERIAL: serial };
}

/** End the adb server. After the goggles re-enumerate on USB (the ADB switch), the server can keep
 *  the old transport and report the new device as offline until it is restarted. */
export async function adbKillServer(): Promise<void> {
  await adb(["kill-server"]);
}

interface Transport { serial: string; state: string; transportId?: string; usb?: string }

export async function adbDevices(): Promise<Transport[]> {
  const r = await adb(["devices", "-l"]);
  if (r.missing) throw new Error("adb not found: install Android platform-tools (or set $ADB)");
  if (r.code) throw new Error(`adb devices -l: ${r.err.trim() || "failed"}`);
  return r.out.toString().split("\n").slice(1).flatMap(line => {
    const [serial, state] = line.trim().split(/\s+/);
    const transportId = line.match(/\btransport_id:(\d+)\b/)?.[1];
    const usb = line.match(/\busb:(\S+)/)?.[1];
    return state ? [{ serial, state, transportId, usb }] : [];
  });
}

/** What a pair's name and the connection's state come from, read by shell builtins alone (each program the
 *  goggles start costs ~45 ms): the boot, the saved name, the lowest Wi-Fi interface's address, the install
 *  receipt and the SELinux mode. The probe prints them; a cached transport's first command checks them. */
const facts = `
b= s= iface= m= r= e= best=
read -r b 2>/dev/null < /proc/sys/kernel/random/boot_id
read -r s 2>/dev/null < ${shq(devPath("data", `${device.network.mod}/${device.network.id_file}`))}
read -r r 2>/dev/null < ${shq(devPath("state", device.files.install_id))}
read -r e 2>/dev/null < /sys/fs/selinux/enforce
for d in ${device.adb_identity.wifi_interfaces}; do
  [ -e "$d/phy80211" ] || [ -e "$d/wireless" ] || continue
  n=\${d##*wlan}
  case "$n" in *[!0-9]*) continue;; esac
  if [ -z "$best" ] || [ "$n" -lt "$best" ]; then best=$n; iface=$d; fi
done
[ -z "$iface" ] || read -r m 2>/dev/null < "$iface/address"`;

const FACT_KEYS = ["boot", "saved", "iface", "mac", "receipt", "enforce"] as const;
type Facts = Record<(typeof FACT_KEYS)[number], string>;
const FACT_VARS: Facts = { boot: "b", saved: "s", iface: "iface", mac: "m", receipt: "r", enforce: "e" };

const probe = `
[ -f ${shq(device.paths.ui_binary)} ] || exit 0
echo "build $(getprop ${device.init.build_properties[0]})"
echo "product $(getprop ro.product.device) $(getprop ro.product.name)"
while read -r k v rest; do [ "$k" = version ] && { echo "version $v"; break; }; done 2>/dev/null < ${shq(devPath("current", device.files.index))}
${facts}
${FACT_KEYS.map((k) => `echo "fact ${k} $${FACT_VARS[k]}"`).join("\n")}`;

/** The printed first line when a cached transport is no longer the pair it was (another pair, a reboot). */
const STALE = "__tg_stale_transport";

/** Prepended to the first command on a cached transport: runs it only when the facts are still the cached ones. */
export const guardScript = (f: Facts) =>
  `${facts}\n${FACT_KEYS.map((k) => `[ "$${FACT_VARS[k]}" = ${shq(f[k])} ]`).join(" && ")} || { echo ${STALE}; exit 0; }\n`;

/** The pair's id from its facts: the saved name, else the Wi-Fi address, else the install receipt; last 4 digits. */
export function idFromFacts(f: Facts): string | null {
  const saved = /^[a-f0-9]{4}$/i.test(f.saved) ? f.saved : undefined;
  const mac = f.iface ? f.mac.replace(/[:\s-]/g, "").match(/^[a-f0-9]{12}/i)?.[0] : undefined;
  const receipt = f.receipt.match(/^[^ ]+ ([a-f0-9]{4,})/i)?.[1];
  return (saved ?? mac ?? receipt)?.slice(-4).toLowerCase() ?? null;
}

async function identify(d: Transport) {
  if (!d.transportId) return null;
  const r = await adb(["-t", d.transportId, "shell", probe], { timeoutMs: 5000 });
  const text = r.out.toString().replaceAll("\r", "");
  const build = text.match(/^build (.*)$/m)?.[1].trim();
  if (r.code || build === undefined) return null;
  const facts = Object.fromEntries(FACT_KEYS.map((k) => [k, text.match(new RegExp(`^fact ${k} (.*)$`, "m"))?.[1] ?? ""])) as Facts;
  const id = idFromFacts(facts);
  const platform = detectPlatform(text.match(/^product (.*)$/m)?.[1]);
  return { ...d, id, name: id && `tinkerglass-${id}`, platform, firmware: firmwareFromBuild(build, platform ?? undefined) ?? (build || null),
    version: text.match(/^version (\S+)/m)?.[1] ?? null, build, facts };
}

// ---- transports already identified: their pair, firmware and SELinux mode, for the next tg ----------------
// Identifying a pair and reading its firmware and SELinux mode took three shells (~0.45 s) per command. An ADB
// transport id names one USB connection of the adb server; within it, the facts above (the boot among them) are
// rechecked by the first command itself, at no extra round trip.

interface CachedTransport { transportId: string; serial: string; usb?: string; id: string | null; build: string; facts: Facts }

function cacheFile(): string {
  const xdg = process.env.XDG_CACHE_HOME;
  return join(xdg && isAbsolute(xdg) ? xdg : join(homedir(), ".cache"), "tinkerglass", "adb-transports.json");
}

function readCache(): CachedTransport[] {
  try {
    const j = JSON.parse(readFileSync(cacheFile(), "utf8")) as unknown;
    return Array.isArray(j) ? j as CachedTransport[] : [];
  } catch { return []; }
}

/** Keep the entries of transports still online, `fresh` replacing those of the same transport. */
function writeCache(online: Transport[], fresh: CachedTransport[]) {
  const live = (c: CachedTransport) => online.some((d) => sameTransport(d, c));
  const keep = readCache().filter((c) => live(c) && !fresh.some((f) => f.transportId === c.transportId));
  const file = cacheFile(), tmp = `${file}.${process.pid}`;
  try {
    mkdirSync(dirname(file), { recursive: true });
    writeFileSync(tmp, JSON.stringify([...keep, ...fresh.filter(live)]));
    renameSync(tmp, file);
  } catch { rmSync(tmp, { force: true }); }
}

const sameTransport = (d: Transport, c: CachedTransport) =>
  d.state === "device" && d.transportId === c.transportId && d.serial === c.serial && d.usb === c.usb;

/** Remember identified pairs whose shell is permissive (the mode tg would otherwise switch). */
function remember(online: Transport[], rows: NonNullable<Awaited<ReturnType<typeof identify>>>[]) {
  writeCache(online, rows.filter((r) => r.facts.enforce === "0" && r.transportId && (!r.platform || r.platform === device.platform)).map((r) => ({
    transportId: r.transportId!, serial: r.serial, usb: r.usb, id: r.id, build: r.build, facts: r.facts,
  })));
}

/** The cached transport the selection names, when it alone matches an online transport. */
function cachedFor({ serial, goggles }: Target, online: Transport[]): CachedTransport | null {
  const devs = online.filter((d) => d.state === "device" && (!serial || d.serial === serial));
  if (!goggles && devs.length !== 1) return null;
  const hits = readCache().filter((c) => devs.some((d) => sameTransport(d, c)) &&
    (!goggles || goggles === c.id || goggles === `t:${c.transportId}`));
  return hits.length === 1 ? hits[0] : null;
}

/** Every online pair, identified; `all` is every transport adb lists (the cache keeps theirs). */
export async function listGoggles(devs?: Transport[], all?: Transport[]) {
  const online = devs ?? await adbDevices();
  const rows = (await Promise.all(online.filter(d => d.state === "device").map(identify))).filter(row => row !== null);
  remember(all ?? online, rows);
  return rows;
}

export function describeGoggles(rows: Awaited<ReturnType<typeof listGoggles>>): string {
  return rows.map(r => `${r.name ?? "unknown name"}  t:${r.transportId}  TinkerGlass ${r.version ?? "not detected"}  firmware ${r.firmware ?? "unknown"}`).join("\n") || "No goggles identified over ADB (enable ADB one pair at a time with tg adb).";
}

type Selected = Transport & { probed?: Awaited<ReturnType<typeof identify>> };

/** The transport to use; `probed` carries what the probe read when one ran. A single device without a
 *  name is used by its serial (or as adb's only device), so a reconnect finds it again. */
export async function selectTransport({ serial, goggles }: Target, online?: Transport[]): Promise<Selected> {
  const all = online ?? await adbDevices();
  const devs = all.filter(d => d.state === "device" && (!serial || d.serial === serial));
  if (!devs.length && serial) throw new Error(`device ${serial} not connected (adb devices)`);
  if (!devs.length) throw new Error("no ADB device: connect the goggles and run tg adb to enable ADB");
  if (!goggles && devs.length === 1) {
    const probed = await identify(devs[0]);
    if (probed) remember(all, [probed]);
    return { ...devs[0], transportId: undefined, probed };
  }
  const rows = await listGoggles(devs, all);
  const matches = rows.filter(r => goggles === r.id || goggles === `t:${r.transportId}`);
  if (matches.length === 1) return { ...matches[0], probed: matches[0] };
  const why = !goggles ? "several ADB devices" : matches.length ? `several goggles match ${goggles}` : `no goggles match ${goggles}`;
  throw new Error(`${why}; use --goggles NAME or --goggles t:NUMBER (or --serial=S for a unique serial)\n${describeGoggles(rows)}`);
}

export class AdbDevice implements Device {
  readonly label: string;
  readonly serial: string | undefined;
  /** set by selinux.ts `connected` */
  firmware!: FirmwareInfo;
  private sel: string[];
  private readonly goggles?: string;
  /** a cached transport not yet rechecked: the first command carries this check (`guardScript`) */
  private guard: string | null = null;
  private stale: (() => Promise<string[]>) | null = null;

  constructor(serial?: string, transportId?: string, goggles?: string) {
    this.serial = serial;
    this.goggles = goggles;
    this.sel = transportId ? ["-t", transportId] : serial ? ["-s", serial] : [];
    this.label = goggles ? `adb ${goggles}` : serial ? `adb ${serial}` : "adb";
  }

  get selector(): string[] { return this.sel; }

  /** On a cached transport: run the first command behind `guard`; `select` picks the transport anew
   *  (and returns its selector) when the check fails. */
  checkFirst(guard: string, select: () => Promise<string[]>) {
    this.guard = guard;
    this.stale = select;
  }

  /** The cached transport checked by a command of its own (before a push, pull or interactive shell). */
  async verify(): Promise<void> {
    if (this.guard) await this.sh(":");
  }

  /** The serial adb knows these goggles by, which over USB is the device's own serial number. */
  async usbSerial(): Promise<string | undefined> {
    if (this.serial) return this.serial;
    const s = (await adb(["get-serialno"])).out.toString("utf8").trim();
    return s && s !== "unknown" ? s : undefined;
  }

  async sh(cmd: string): Promise<ShellResult> {
    const guard = this.guard;
    const r = await adb([...this.sel, "shell", (guard ?? "") + wrapRc(cmd)]);
    if (r.code !== 0 && !r.out.length) throw new Error(`adb: ${r.err.trim() || "failed"}`);
    const text = r.out.toString("utf8");
    if (guard && this.guard === guard) {
      this.guard = null;
      if (text.startsWith(STALE)) {
        this.sel = await this.stale!();
        return this.sh(cmd);
      }
    }
    return parseRc(text);
  }

  async push(path: string, data: Uint8Array): Promise<void> {
    await this.verify();
    const dir = mkdtempSync(join(tmpdir(), "tg-push-"));
    try {
      const f = join(dir, "f");
      writeFileSync(f, data);
      const r = await adb([...this.sel, "push", f, path]);
      if (r.code !== 0) throw new Error(`adb push ${path}: ${r.err.trim() || r.out.toString().trim()}`);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  /** One `adb push` per destination directory and one shell for the modes, instead of a push and
   *  a chmod per file. */
  async pull(path: string): Promise<Uint8Array> {
    await this.verify();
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

  async pullStream(path: string, onChunk: (chunk: Uint8Array) => void | Promise<void>): Promise<void> {
    await this.verify();
    const dir = mkdtempSync(join(tmpdir(), "tg-pull-"));
    try {
      const f = join(dir, "f");
      const r = await adb([...this.sel, "pull", path, f], { timeoutMs: 600_000 });
      if (r.code !== 0) throw new Error(`adb pull ${path}: ${r.err.trim() || r.out.toString().trim()}`);
      for await (const chunk of createReadStream(f, { highWaterMark: 256 * 1024 })) {
        const buf = chunk as Buffer;
        if (buf.length) await onChunk(new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength));
      }
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  /** The server runs in `adb shell -T` (kept open: its stdin ending ends the server); the frames go
   *  through `adb forward` to its abstract socket, not through adb's stdio, which Windows'
   *  adb.exe translates as text. */
  async connectServer(cmd: string, ready: string, socket: string, timeoutMs: number): Promise<Pipe> {
    await this.verify();
    const what = "the goggles' server";
    const shell = spawn(ADB, [...this.sel, "shell", "-T", cmd], { stdio: ["pipe", "pipe", "pipe"], windowsHide: true });
    const stop = () => { shell.stdin.end(); setTimeout(() => shell.kill(), 1000).unref(); };
    try {
      await readyLine(shell, ready, timeoutMs, what);
    } catch (e) { stop(); throw e; }
    const fwd = await adb([...this.sel, "forward", "tcp:0", `localabstract:${socket}`], { timeoutMs });
    const port = Number(fwd.out.toString().trim());
    if (fwd.code !== 0 || !Number.isInteger(port) || port <= 0) {
      stop();
      throw new Error(`adb forward to ${what}: ${fwd.err.trim() || fwd.out.toString().trim() || `exit ${fwd.code}`}`);
    }
    const sel = this.sel;
    const unforward = () => { void adb([...sel, "forward", "--remove", `tcp:${port}`], { timeoutMs: 10_000 }); };
    const sock = connect({ host: "127.0.0.1", port });
    sock.setNoDelay(true);
    try {
      await new Promise<void>((ok, fail) => { sock.once("connect", ok); sock.once("error", fail); });
    } catch (e) { sock.destroy(); unforward(); stop(); throw new Error(`${what} through adb forward: ${(e as Error).message}`); }
    return socketPipe(sock, shell, what, unforward);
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

/** Open the selected pair: a transport identified before (cache) costs no shell of its own; else one probe
 *  identifies it and reads its firmware and SELinux mode, and only enforcing goggles need `connected`. SELinux
 *  stays as it is: the host's server switches it when it starts (adblink.ts). `platformHint`: what the DUML
 *  handshake said, for goggles whose properties do not say. */
export async function connectDevice(wanted?: Target | string, platformHint?: string): Promise<AdbDevice> {
  const selection = typeof wanted === "object" ? wanted : target({ serial: wanted });   // mods' programs name a serial or nothing
  const online = await adbDevices();
  const port = selection.serial;
  if (port && /^usb:[0-9]+-[0-9]+(\.[0-9]+)*$/.test(port)) {
    const r = await adb(["-s", port, "get-state"]);
    if (r.out.toString().trim() !== "device") throw new Error(`device ${port} not connected (adb devices)`);
    const dev = new AdbDevice(port);
    await connected(dev, platformHint);
    return dev;
  }
  const hit = cachedFor(selection, online);
  const single = !selection.goggles && online.filter(d => d.state === "device" && (!selection.serial || d.serial === selection.serial)).length === 1;
  if (hit && !platformHint) {
    const dev = new AdbDevice(hit.serial, single ? undefined : hit.transportId, selection.goggles);
    dev.firmware = firmwareInfo(firmwareFromBuild(hit.build, device.platform), device.platform);
    dev.checkFirst(guardScript(hit.facts), async () => (await open(selection, dev)).selector);
    return dev;
  }
  return open(selection, undefined, online, platformHint);
}

async function open(selection: Target, into?: AdbDevice, online?: Transport[], platformHint?: string): Promise<AdbDevice> {
  const d = await selectTransport(selection, online);
  const dev = new AdbDevice(d.serial, d.transportId, selection.goggles);
  if (d.probed?.facts.enforce === "0" && !platformHint && (!d.probed.platform || d.probed.platform === device.platform))
    dev.firmware = firmwareInfo(firmwareFromBuild(d.probed.build, device.platform), device.platform);
  else await connected(dev, platformHint);
  if (into) into.firmware = dev.firmware;
  return dev;
}
