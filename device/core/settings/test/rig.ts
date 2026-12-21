// The console built for the host as goggles for tg ui's tests: tg_ui writes its state under a temp
// root, the input devices are FIFOs whose key events a reader turns into lines on the console's
// stdin (TG_UI_KEYS=-), and every shell command of the transport runs here with /data mapped.
import { execFileSync, spawn, spawnSync, type ChildProcess } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, openSync, readFileSync, symlinkSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { device } from "../../../../host/core/src/contract.ts";
import type { Device } from "../../../../host/core/src/device.ts";
import { validateManifest } from "../../../../host/core/src/mod/manifest.ts";
import { menuText, settingsText } from "../../../../host/core/src/plan.ts";
import type { BundleMod } from "../../../../host/core/src/bundle.ts";
import { deviceTransport, UiDriver, type UiTransport } from "../../../../host/core/src/ui.ts";

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../../..");

/** Compile the console for this machine into `bin`. */
export function buildConsole(bin: string) {
  execFileSync("cc", ["-DTG_HOST", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-format-truncation", "-std=gnu11",
    "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"), "-I", join(REPO, "device/lib/ui"),
    "-o", bin, join(REPO, "device/core/settings/settings.c"), join(REPO, "device/lib/ui/ui.c"),
    join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c"), "-lm", "-lpthread"], { stdio: "inherit" });
}

const mods = [
  validateManifest({
    schema: 2, id: "background", name: "Background", version: "3", summary: "s", build: { preload: { src: ["b.c"] } },
    config: {
      picture: { type: "enum", label: "Background", default: "tinkerglass", options: ["tinkerglass", "Aurora", "Stars"] },
      screensaver: { type: "enum", label: "Screensaver", default: "DJI pictures", options: ["DJI pictures", "Background", "My picture"], live: true },
      clock: { type: "bool", label: "Clock", default: false, live: true },
      style: { type: "enum", label: "Style", default: "a", options: ["a", "b", "c", "d", "e", "f", "g"], live: true },
    },
  }),
  validateManifest({
    schema: 2, id: "level", name: "Level", version: "1", summary: "s", build: { preload: { src: ["l.c"] } },
    config: { volume: { type: "int", label: "Volume", default: 40, min: 10, max: 200, step: 5, unit: "%", live: true } },
  }),
].map((manifest) => ({ manifest, files: [] }) as BundleMod);

/** Reads the key events written into the input FIFOs of `dir` and appends each key's name to the files
 *  `sinks` when the app would see it (press; Back on release), as tg_ui reads the input devices. */
const READER = `const fs = require("node:fs");
const [dir, keys, ...sinks] = process.argv.slice(1), names = JSON.parse(keys);
for (const dev of new Set(names.map((k) => k.dev))) {
  let buf = Buffer.alloc(0);
  fs.createReadStream(dir + "/" + dev, { flags: "r+" }).on("data", (d) => {
    for (buf = Buffer.concat([buf, d]); buf.length >= 24; buf = buf.subarray(24)) {
      const k = names.find((k) => k.dev === dev && k.code === buf.readUInt16LE(18) && k.value === buf.readInt32LE(20));
      if (k) for (const s of sinks) fs.appendFileSync(s, k.name + "\\n");
    }
  }).on("open", () => process.stdout.write(dev + "\\n"));
}`;

/** A reader (READER) of input FIFOs in `dir`, one per device of the contract's keys; resolves once all are open. */
export function inputReader(dir: string, sinks: string[]): { child: ChildProcess; ready: Promise<void> } {
  const keys = Object.entries(device.keys).map(([name, k]) => ({ name, dev: k.dev, code: k.code, value: name === "BACK" ? 0 : 1 }));
  const devs = new Set(keys.map((k) => k.dev));
  for (const dev of devs) execFileSync("mkfifo", [join(dir, dev)]);
  const child = spawn(process.execPath, ["-e", READER, dir, JSON.stringify(keys), ...sinks], { stdio: ["ignore", "pipe", "inherit"] });
  let opened = 0;
  const ready = new Promise<void>((resolve) => child.stdout!.on("data", (d: Buffer) => {
    opened += d.toString().trim().split("\n").length;
    if (opened >= devs.size) resolve();
  }));
  return { child, ready };
}

/** The console's goggles: a root, the input devices, the console started by `launch`. */
export class Rig {
  readonly root: string;
  readonly fifo: string;
  readonly bin: string;
  readonly exe: string;
  app: ChildProcess | null = null;
  private readonly input: ReturnType<typeof inputReader>;

  constructor(tmp: string, exe: string) {
    this.exe = exe;
    this.root = mkdtempSync(join(tmp, "root-"));
    this.fifo = join(this.root, "keys");
    this.bin = join(this.root, "bin");
    const ver = join(this.root, "vendor/tinkerglass/v1");
    mkdirSync(ver, { recursive: true });
    symlinkSync("v1", join(this.root, "vendor/tinkerglass/current"));
    writeFileSync(join(ver, "settings"), settingsText(mods));
    writeFileSync(join(ver, "menu"), menuText(mods));
    for (const d of ["config", "run/display", "log"]) mkdirSync(join(this.root, "data/tinkerglass", d), { recursive: true });
    mkdirSync(this.bin);
    execFileSync("mkfifo", [this.fifo]);
    mkdirSync(join(this.root, "input"));
    this.input = inputReader(join(this.root, "input"), [this.fifo, join(this.root, "sent")]);
  }

  /** the next shell command matching it runs, then its answer is lost (USB re-enumerated); before: it
   *  does not run; cut: half the output arrives, without an exit code */
  lose: { match: RegExp; before?: boolean; cut?: boolean } | null = null;
  reconnects = 0;

  readonly dev: Device = {
    label: "rig",
    reconnect: async () => { this.reconnects++; },
    sh: async (cmd: string) => {
      const lose = this.lose && this.lose.match.test(cmd) ? this.lose : null;
      if (lose) this.lose = null;
      if (lose?.before) throw new Error("adb: device offline");
      const r = await this.exec(cmd);
      if (lose?.cut) return { out: r.out.slice(0, r.out.length >> 1), code: -1 };
      if (lose) throw new Error("adb: device offline");
      return r;
    },
    push: async () => {}, pull: async () => new Uint8Array(),
  };

  private async exec(cmd: string) {
    await this.input.ready;
    const mapped = cmd.replace(/(^|[\s'"=(;])\/(vendor|data)(?=\/)/g, `$1${this.root}/$2`).replaceAll("/dev/input/", `${this.root}/input/`);
    const r = spawnSync("sh", ["-c", mapped], { encoding: "utf8", env: { ...process.env, PATH: `${this.bin}:${process.env.PATH}` } });
      return { out: r.stdout + r.stderr, code: r.status ?? -1 };
  }

  readonly transport: UiTransport = {
    ...deviceTransport(this.dev),
    launch: async () => {
      const stdin = openSync(this.fifo, "r+");
      this.app = spawn(this.exe, [], {
        stdio: [stdin, "ignore", "inherit"],
        env: { ...process.env, TG_ROOT: this.root, TG_UI_KEYS: "-", TG_UI_FONTS: join(REPO, "device/lib/ui/font") },
      });
    },
  };

  keys(): string[] { return existsSync(join(this.root, "sent")) ? readFileSync(join(this.root, "sent"), "utf8").trim().split("\n") : []; }
  conf(id: string) { const p = join(this.root, `data/tinkerglass/config/${id}.conf`); return existsSync(p) ? readFileSync(p, "utf8") : ""; }
  run(file: string) { return join(this.root, "data/tinkerglass/run", file); }

  async stop() {
    for (const p of [this.app, this.input.child]) {
      if (!p || p.exitCode !== null || p.signalCode !== null) continue;
      const done = new Promise((r) => p.once("exit", r));
      p.kill("SIGTERM");
      await done;
    }
  }
}

export async function withRig(tmp: string, bin: string, fn: (rig: Rig, d: UiDriver) => Promise<void>, allow: string[] = []) {
  const rig = new Rig(tmp, bin);
  try { await fn(rig, new UiDriver(rig.transport, { allow })); } finally { await rig.stop(); }
}
