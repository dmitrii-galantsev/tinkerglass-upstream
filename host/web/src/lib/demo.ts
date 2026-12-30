// Made-up state for looking at every screen without goggles (screenshots, design work).
// Loaded only by the dev server (`tg web`, `?demo=<name>` on /app/); builds strip it.
import { formatWall, hostWall } from "#core/clock.ts";
import { firmwareInfo } from "#core/contract.ts";
import { SessionMode, type ControlLink } from "#core/link.ts";
import { formatOtherModsError, type ModFinding } from "#core/other-mods.ts";
import { formatDiagnosticsFilename, type DiagnosticsSummary } from "#core/diagnostics.ts";
import type { Manifest } from "#core/mod/manifest.ts";
import type { TgdStatus } from "#core/tgd.ts";
import { strToU8, zipSync } from "fflate";
import analogManifest from "../../test/fixtures/analog-mod.json" with { type: "json" };
import type { InstalledMods } from "#core/mod/installed.ts";
import analogJson from "../../../../mods/analog/mod.json" with { type: "json" };
import networkJson from "../../../../mods/network/mod.json" with { type: "json" };
import { app } from "./app.svelte.ts";
import { LinkGoggles } from "#core/goggles.ts";
import { connection } from "./connection.svelte.ts";
import { timeline } from "./progress.ts";
import { diagnostics } from "./diagnostics.svelte.ts";
import type { WebAdbDevice } from "./webadb.ts";

// memory and storage for the overview (an SD card with some recordings on it)
const SYSINFO = `MemTotal: 459856 kB\nMemAvailable: 201344 kB\n@@df
Filesystem              1K-blocks    Used Available Use% Mounted on
/dev/block/dm-0            607576  559772     47804  93% /system
/dev/block/mmcblk0p16      141024   56308     84716  40% /vendor
/dev/block/mmcblk0p22      499656   33724    465932   7% /data
/dev/block/mmcblk0p20      316888    2884    314004   1% /cache
/dev/block/vold/sdcard0  15564032 4121600  11442432  27% /mnt/media_rw/sdcard0
`;

// a clock 33 days behind, in another time zone than most
const clockLine = () => {
  const wall = hostWall() - 33 * 86_400_000;
  return `${Math.floor(wall / 1000) - 7200} ${formatWall(wall)}\n`;
};

const fakeDev = {
  label: "USB demo",
  sh: async () => ({ out: "", code: 0 }),
  push: async () => {},
  pull: async () => new Uint8Array(),
  close: async () => {},
  reconnect: async () => {},
} as unknown as WebAdbDevice;

// the goggles' server: memory, storage, no files, no settings
const [MEMINFO, DF] = SYSINFO.split("@@df\n");
const fakeLink = {
  readWhole: async (path: string) => (path === "/proc/meminfo" ? new TextEncoder().encode(MEMINFO) : null),
  readFile: async () => ({ exists: false, offset: 0, data: new Uint8Array() }),
  diskUsage: async () => DF.trim().split("\n").slice(1).map((l) => {
    const [device, total, used, avail, , path] = l.split(/\s+/);
    return { device, path, totalKb: Number(total), usedKb: Number(used), availKb: Number(avail) };
  }),
  getConfig: async () => ({ mods: [] }),
  shellExec: async (command: string) => ({
    out: command.startsWith("date ") ? clockLine() : command.startsWith("du ") ? "18544\t/vendor/tinkerglass\n300\t/data/tinkerglass\n" : "",
    code: 0,
  }),
  close: async () => {},
} as unknown as ControlLink;

function status(p: Partial<TgdStatus> = {}, running = true, healthy = true): TgdStatus {
  const mods = (app.bundle?.meta.mods ?? []).filter((m) => m.manifest.default || m.manifest.id.startsWith("core."))
    .map((m) => ({ id: m.manifest.id, version: m.manifest.version, kind: m.manifest.id.startsWith("core.") ? "core" as const : "mod" as const }));
  return {
    ok: true, tgd: "0.1.0", installed: true, version: app.bundle?.meta.version ?? "0.1.0", dir: "v0.1.0", mods, other_versions: [],
    boot_start_installed: true, boot_trigger: false, armed: false, attempts: 0, attempts_max: 2,
    build: { current: "10.00.67.17", installed: "10.00.67.17" }, last_boot: null, last_crash: null,
    session: running ? {
      running: true, info: { mode: SessionMode.START, tgdPid: 100, uiPid: 200, startedMs: Date.now() - 40000, healthy, dir: "v0.1.0", tgdVersion: "0.1.0" },
      health: { pid: 200, loaded: 4, expected: 4, frames: 310, seconds: 30 },
    }
      : { running: false, info: null, health: null },
    stock_ui: running ? "stopped" : "running", vendor_ro: true, tree: null,
    battery: { soc: 82, charging: true, temp_c10: 275 }, usb: { enabled: true, active: true, restart: false }, ...p,
  };
}

function screenDemoFrame(): string {
  const svg = `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 960 540" width="960" height="540">
<defs>
<linearGradient id="g" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#0e2831"/><stop offset=".55" stop-color="#1e5960"/><stop offset="1" stop-color="#7da68c"/></linearGradient>
<radialGradient id="s" cx=".5" cy=".42" r=".55"><stop offset="0" stop-color="#f2c14e" stop-opacity=".45"/><stop offset="1" stop-color="#f2c14e" stop-opacity="0"/></radialGradient>
</defs>
<rect width="960" height="540" fill="url(#g)"/><rect width="960" height="540" fill="url(#s)"/>
<path d="M0 362 150 304 262 342 400 274 520 332 650 292 790 346 960 302V540H0Z" fill="#0a1d22" opacity=".85"/>
<path d="M0 420 120 390 240 410 360 380 520 416 680 384 820 420 960 390V540H0Z" fill="#071317" opacity=".92"/>
<g stroke="#d8f3ef" stroke-opacity=".6" stroke-width="1.5" fill="none"><path d="M480 258v14M480 282v14M454 270h14M496 270h14"/><circle cx="480" cy="270" r="22"/></g>
<text x="480" y="500" text-anchor="middle" fill="#d8f3ef" fill-opacity=".78" font-family="system-ui, sans-serif" font-size="15" letter-spacing="4">DEMO FRAME</text>
</svg>`;
  return `data:image/svg+xml;charset=utf-8,${encodeURIComponent(svg)}`;
}

function screenConfig(manifest: Manifest): Record<string, string> {
  const stored = (value: unknown) => typeof value === "boolean" ? (value ? "1" : "0") : String(value);
  const out: Record<string, string> = {};
  for (const [key, field] of Object.entries(manifest.config ?? {})) out[key] = stored(field.default);
  // Choose allowed values in manifest order. Mutually exclusive groups can still hide earlier rows.
  for (const field of Object.values(manifest.config ?? {})) {
    for (const [ref, want] of Object.entries(field.when ?? {})) {
      if (!manifest.config?.[ref]) continue;
      const allowed = [want].flat().map(stored);
      if (!allowed.includes(out[ref] ?? "")) out[ref] = allowed[0] ?? "";
    }
  }
  return out;
}

async function screenDemo() {
  await app.loadBundle().catch(() => {});
  const fw = firmwareInfo("01.00.1600");
  app.dev = fakeDev;
  const g = new LinkGoggles(fakeLink, "adb");
  app.g = g;
  app.fw = fw;
  connection.fw = fw;
  connection.connected = true;
  app.lines = ["connected (USB demo)", "tinkerglass 0.1.0 found"];
  const ids = ["analog", "network", "screencast"] as const;
  const fallback = [analogJson, networkJson, { ...networkJson, id: "screencast", name: "Screen Cast", config: {} }] as unknown as Manifest[];
  const bundled = app.bundle?.meta.mods ?? [];
  let usedFallback = false;
  const manifests = ids.map((id) => {
    const fromBundle = bundled.find((m) => m.manifest.id === id)?.manifest;
    if (!fromBundle) usedFallback = true;
    return (fromBundle ?? fallback.find((m) => m.id === id) ?? fallback[0]) as Manifest;
  });
  const s = status();
  s.mods = manifests.map((m) => ({ id: m.id, version: m.version, kind: "mod" as const }));
  app.status = s;
  app.screen = "overview";
  const sources: Record<string, string> = {
    analog: "https://github.com/tinkerglass-org/tinkerglass-mod-analog",
    network: "https://github.com/tinkerglass-org/tinkerglass-mod-network",
    screencast: "https://github.com/tinkerglass-org/tinkerglass-mod-screencast",
  };
  const snapshot = {
    dir: s.dir, version: s.version,
    mods: manifests.map((manifest) => ({
      id: manifest.id, version: manifest.version,
      release: {
        identity: {
          schema: 1 as const, source: sources[manifest.id] ?? "https://github.com/tinkerglass-org/tinkerglass",
          tag: `v${manifest.version}`, releaseId: 1, assetId: 1, sha256: "0".repeat(64),
        },
        manifest, files: [],
      },
    })),
  } as unknown as InstalledMods;
  app.installedSnapshot = async () => snapshot;
  const configs: Record<string, Record<string, string>> = Object.fromEntries(
    manifests.map((m) => [m.id, screenConfig(m)]),
  );
  g.getConfig = async (id: string) => configs[id] ?? {};
  g.setConfig = async (id: string, values: Record<string, string>) => {
    configs[id] = { ...configs[id], ...values };
    return { config: configs[id], reload: false, reloading: false };
  };
  (globalThis as { __tgScreenDemo?: unknown }).__tgScreenDemo = {
    frame: screenDemoFrame(), w: 960, h: 540, fps: 30, latencyMs: 18,
    ...(usedFallback ? { label: "fallback manifests (no pinned bundle)" } : {}),
  };
}

export async function demo(name: string) {
  if (name === "screen") { await screenDemo(); return; }
  await app.loadBundle().catch(() => {});
  const fw = name.includes("untested") ? firmwareInfo("01.00.1500") : firmwareInfo("01.00.1600");
  const connect = () => {
    app.dev = fakeDev;
    app.g = new LinkGoggles(fakeLink, "adb");
    app.fw = fw;
    connection.fw = fw;
    connection.connected = true;
  };
  app.lines = ["connected (USB demo)", "tinkerglass 0.1.0 found"];
  const now = Date.now();
  const on = name.endsWith("-on");
  const base = name.replace(/-untested$/, "").replace(/-on$/, "");
  switch (base) {
    case "connecting": app.screen = "connecting"; app.stage = "waiting"; app.busy = "Connecting"; break;
    case "connecting-dcs": app.screen = "connecting"; app.stage = "usb"; app.busy = "Connecting"; app.connectWait = { phase: "wait", startedAt: now - 18_000, expectedMaxS: 60 }; break;
    case "nonechosen": app.noneChosen = true; break;
    case "needclick": app.needClick = true; break;
    case "install": connect(); app.status = null; app.screen = "install"; break;
    case "riskdialog": app.riskQuestion = { answer: () => {} }; break;
    case "devicedialog": {
      // a class instance, as a real USBDevice is: $state would proxy a plain object, and the
      // disconnect's device would no longer be the one asked about
      const device = new (class FakeUSBDevice {})() as unknown as USBDevice;
      app.screen = "connecting"; app.stage = "usb"; app.busy = "Connecting";
      app.deviceQuestion = { id: { raw: "xx000", assumedPlatform: "zv902" }, device, answer: () => { app.deviceQuestion = null; } };
      // U unplugs it: WebUSB's disconnect event for this device, through the app's own listener
      addEventListener("keydown", (e) => {
        if (e.key.toLowerCase() === "u") navigator.usb?.dispatchEvent(Object.assign(new Event("disconnect"), { device }));
      });
      break;
    }
    case "fwdialog": connect(); app.status = null; app.screen = "install"; app.fwQuestion = { fw: firmwareInfo("01.00.1500"), when: "install", answer: () => {} }; break;
    case "upload": {
      connect(); app.screen = "working"; app.busy = "Installing"; app.op = { kind: "install", title: "Installing tinkerglass" };
      const t = timeline(["check", "prepare", "upload", "commit", "start", "health"], now - 7000, { totalHint: 420_000 });
      t.step = "upload"; t.stepAt = now - 2500; t.upload = { done: 260_000, total: 420_000, firstAt: now - 2400, firstDone: 20_000 };
      app.progress = t;
      break;
    }
    case "writing": {
      connect(); app.screen = "working"; app.busy = "Installing"; app.op = { kind: "install", title: "Installing tinkerglass" };
      const t = timeline(["check", "prepare", "upload", "commit", "start", "health"], now - 12000, { totalHint: 420_000 });
      t.step = "commit"; t.stepAt = now - 2000; t.upload = { done: 420_000, total: 420_000, firstAt: now - 9000, firstDone: 0 };
      t.writing = true; t.detail = "tgd: writing /vendor/tinkerglass/current"; t.detailAt = now;
      app.progress = t;
      break;
    }
    case "health": {
      connect(); app.screen = "working"; app.busy = "Updating"; app.op = { kind: "update", title: "Updating to 0.2.0" };
      const t = timeline(["check", "prepare", "upload", "commit", "start", "health"], now - 16000, { stoppedAt: now - 12000 });
      t.step = "health"; t.stepAt = now - 4000; t.upload = { done: 420_000, total: 420_000, firstAt: now - 12000, firstDone: 0 };
      t.session = { phase: "starting", status: null, uiAgeMs: 4000, settleLeftMs: null }; t.sessionAt = now;
      app.progress = t;
      break;
    }
    case "settle": {
      connect(); app.screen = "working"; app.busy = "Updating"; app.op = { kind: "update", title: "Updating to 0.2.0" };
      const t = timeline(["check", "prepare", "upload", "commit", "start", "health"], now - 9000, { stoppedAt: now - 5000 });
      t.step = "health"; t.stepAt = now - 1000; t.upload = { done: 420_000, total: 420_000, firstAt: now - 5000, firstDone: 0 };
      t.session = { phase: "stopping", status: null, uiAgeMs: null, settleLeftMs: 9000 }; t.sessionAt = now;
      app.progress = t;
      break;
    }
    case "final": {
      connect(); app.screen = "overview"; app.busy = "Installing"; app.finalCheck = true; app.op = { kind: "install", title: "Installing tinkerglass" };
      app.status = status({}, true, false);
      const t = timeline(["check", "prepare", "upload", "commit", "start", "health"], now - 24000);
      t.step = "health"; t.stepAt = now - 12000; t.upload = { done: 420_000, total: 420_000, firstAt: now - 20000, firstDone: 0 };
      t.session = { phase: "running", status: null, uiAgeMs: 12000, settleLeftMs: null }; t.sessionAt = now;
      app.progress = t;
      break;
    }
    case "overview": connect(); app.status = status(); app.screen = "overview"; break;
    case "lost": connect(); app.status = status(); app.screen = "overview"; app.lost = true; break;
    case "boot-on": connect(); app.status = status({ armed: true, boot_trigger: true, last_boot: "2026-11-23T08:12:40.000Z ok" }); app.screen = "overview"; break;
    case "boot-paused": connect(); app.status = status({ armed: true, attempts: 2, last_boot: "2026-11-23T08:12:40.000Z failed: boot start paused until `tg arm`" }, false); app.screen = "overview"; break;
    case "crash": connect(); app.status = status({ last_crash: "2026-11-23T08:12:40Z SIGSEGV in dji_glasses; suspect=pcdisplay; breadcrumb init" }, false); app.screen = "overview"; break;
    case "update": connect(); app.status = status({ version: "0.0.9", armed: true, last_boot: "2026-11-22T19:02:11.000Z bypassed: BACK at power-on" }); app.screen = "overview"; break;
    case "error": connect(); app.status = status(); app.screen = "overview"; app.error = "The mods started, but stopped before their final check (most likely pcdisplay). The previous version is back."; break;
    case "blocked-install": connect(); app.status = null; app.screen = "install"; app.error = formatOtherModsError(DEMO_BLOCKING); break;
    case "link-busy": connect(); app.status = status(); app.screen = "overview"; app.linkBusy = "Both link interfaces of the goggles are in use"; break;
    case "busy": app.error = "The goggles' ADB is in use by another program; close it, then Connect again:\n" +
      "- An adb server: run `adb kill-server` (Android Studio and scrcpy start one)\n- Another tab or window with tinkerglass"; app.held = { adb: true, programs: ["adb"] }; break;
    case "disconnected": app.disconnected = true; break;
    case "mod-update": {
      // the same tinkerglass version, an older mod on the goggles
      connect();
      const s = status();
      s.mods = s.mods?.map((m, i) => (m.kind === "mod" && i === s.mods!.findIndex((x) => x.kind === "mod") ? { ...m, version: "0.0.1" } : m));
      app.status = s; app.screen = "overview"; break;
    }
    case "network":
    case "network-join": {
      // the Network panel: the hotspot with the public password, or a joined network
      connect();
      const s = status(), m = app.bundle?.meta.mods.find((x) => x.manifest.id === "network");
      if (m) s.mods = [...(s.mods ?? []), { id: "network", version: m.manifest.version, kind: "mod" as const }];
      app.status = s; app.screen = "overview";
      let config: Record<string, string> = base === "network-join" ? { mode: "join", ssid: "home", psk: "correct horse" } : { mode: "hotspot" };
      const g = app.g!;
      g.getConfig = async () => ({ ...config });
      g.setConfig = async (_, values) => {
        config = { ...config, ...values };
        return { config: { ...config }, reload: false, reloading: false };
      };
      break;
    }
    case "downgrade": connect(); app.status = status({ version: "9.0.0" }); app.setDevMode(true); app.screen = "overview"; break;
    case "more": connect(); app.status = status(); app.screen = "overview"; app.setDevMode(true); break;
    case "stack-settings": {
      // every bundled mod installed, Analog FPV's settings as the owner keeps them (?demo=stack-settings-on: tuning On)
      connect();
      const s = status();
      s.mods = (app.bundle?.meta.mods ?? []).map((m) => ({ id: m.manifest.id, version: m.manifest.version, kind: m.manifest.id.startsWith("core.") ? "core" as const : "mod" as const }));
      app.status = s;
      const analog: Record<string, string> = { hud_side: "Right", hud_size: "Small", hud_vpos: "Middle", picture_calm: "Colour + edges" };
      if (on) analog.picture_tuning = "On";
      app.g!.getConfig = async (id: string) => (id === "analog" ? analog : {});
      app.g!.setConfig = async (id: string, values: Record<string, string>) => ({
        config: { ...(id === "analog" ? analog : {}), ...values }, reload: false, reloading: false,
      });
      app.screen = "overview";
      break;
    }
    case "stack-settings-sections": {
      // Exact public Analog manifest at ac6832a. The local fixture keeps demo builds
      // independent of a sibling checkout. Tuning is Off or On (?demo=stack-settings-sections-on).
      connect();
      const bundled = app.bundle?.meta.mods.find((m) => m.manifest.id === "analog");
      if (bundled) bundled.manifest = structuredClone(analogManifest) as unknown as Manifest;
      const s = status();
      s.mods = (app.bundle?.meta.mods ?? []).map((m) => ({ id: m.manifest.id, version: m.manifest.version, kind: m.manifest.id.startsWith("core.") ? "core" as const : "mod" as const }));
      app.status = s;
      const analog: Record<string, string> = {
        bandwidth: "20 MHz", antennas: "All four", picture_shape: "4:3",
        picture_tuning: on ? "On" : "Off",
        saturation: "120", contrast: "105", brightness: "100", gamma: "100", picture_calm: "Colour + edges",
        hud_side: "Right", hud_size: "Small", hud_vpos: "Middle",
      };
      app.g!.getConfig = async (id: string) => (id === "analog" ? analog : {});
      app.g!.setConfig = async (id: string, values: Record<string, string>) => ({
        config: { ...(id === "analog" ? analog : {}), ...values }, reload: false, reloading: false,
      });
      app.screen = "overview";
      break;
    }
    case "stack-update": {
      // an earlier build with one mod this bundle does not carry: the stack site's install plan
      connect();
      const local = (id: string, version: string) => ({ id, version, release: null, local: { sha256: "0".repeat(64),
        meta: { schema: 1 as const, sdk: "1.4.0", files: [], manifest: { schema: 3, id, name: id, version, summary: "demo", platforms: {} } } } });
      const old = { dir: "v0.5.0-dev-0123abcd-00000000", version: "0.5.0-dev-0123abcd",
        mods: [local("analog", "0.6.1"), local("network", "0.5.6"), local("oldmod", "1.0.0")] };
      app.installedSnapshot = async () => old as unknown as Awaited<ReturnType<typeof app.installedSnapshot>>;
      app.status = status({ version: old.version });
      app.screen = "install";
      break;
    }
  }
}

const DEMO_BLOCKING: ModFinding[] = [
  { mod: "wtfosG3 / ThirdParty", severity: "blocking", kind: "prop", path: "/vendor/default.prop", detail: "ro.boot.json=/vendor/lib64/thirdparty-gui.json" },
  { mod: "natartos", severity: "blocking", kind: "dir", path: "/vendor/natartos", detail: "natartos directory on /vendor" },
  { mod: "other mod", severity: "blocking", kind: "shim", path: "/vendor/lib64/gps.default.so", detail: 'contains shim marker "LD_PRELOAD"' },
  { mod: "helmi-mod", severity: "blocking", kind: "trigger", path: "/cache/upgrade_test/UP_INFO_BLK_UP_TEST_SAVED_CMD", detail: "foreign boot trigger in /cache/upgrade_test" },
];

const DEMO_WARNINGS: ModFinding[] = [
  { mod: "OpenDJI / N3 ROOT", severity: "warning", kind: "file", path: "/data/dji/boot-adb.sh", detail: "existing boot-adb.sh script (not touched by tinkerglass)" },
  { mod: "natartos", severity: "warning", kind: "file", path: "/data/local/tmp/open_log.txt", detail: "leftover natartos log file in /data/local/tmp" },
];

export function diagnosticsDemo(mode: string) {
  const blocking = mode === "blocked" ? DEMO_BLOCKING : [];
  const installed = mode === "installed";
  const warnings = mode === "blocked" || mode === "warning" ? DEMO_WARNINGS : [];
  const summary: DiagnosticsSummary = {
    diagnostics: 1,
    created: new Date().toISOString(),
    client: "web demo",
    platform: "Chromium on Linux",
    fullBlackbox: false,
    device: {
      platform: "zv902",
      firmware: "01.00.1600",
      firmwareStatus: "supported",
      buildVersion: "10.00.67.17",
      incremental: "38460",
      fingerprint: "e3t/e3t_zv902/e3t_zv902:9/PD1A.180720.031/38460:userdebug/test-keys",
      slotSuffix: "2",
      bootJson: mode === "blocked" ? "/vendor/lib64/thirdparty-gui.json" : null,
      bootInitRc: null,
      selinux: "Enforcing",
      uname: "Linux localhost 5.4.86-rt48 #1 SMP PREEMPT_RT aarch64",
      uptime: "up 0:04, load average: 1.42, 1.18, 0.72",
    },
    tinkerglass: {
      installed,
      layout: installed ? "versioned" : "none",
      vendorPaths: installed ? ["/vendor/tinkerglass", "/vendor/tinkerglass/current"] : [],
      dataPaths: installed ? ["/data/tinkerglass"] : [],
      currentTarget: null,
      version: null,
      armed: false,
      attempts: null,
      lastBoot: null,
      lastCrash: null,
      bootTrigger: mode === "blocked" ? "foreign" : "none",
      runningProcesses: [],
    },
    otherMods: {
      findings: [...blocking, ...warnings],
      blocking,
      warnings,
      unreadable: [],
    },
    collected: [
      { archivePath: "system/props.txt", devicePath: "getprop", bytes: 18_420, truncated: false, totalBytes: 18_420 },
      { archivePath: "listings/vendor.txt", devicePath: "/vendor", bytes: 12_880, truncated: false, totalBytes: 12_880 },
      { archivePath: "blackbox/system/system.log", devicePath: "/blackbox/system/system.log", bytes: 12_450_112, truncated: false, totalBytes: 12_450_112 },
      { archivePath: "blackbox/system/coredump/flight0115.core.dji_camera3.1057.cam_svc.1565.1769970657S.v10.00.50.34.tar.gz", devicePath: "/blackbox/system/coredump/flight0115.core.dji_camera3.1057.cam_svc.1565.1769970657S.v10.00.50.34.tar.gz", bytes: 5_739_870, truncated: false, totalBytes: 5_739_870 },
      { archivePath: "blackbox/info/boot_list.json", devicePath: "/blackbox/info/boot_list.json", bytes: 32_302, truncated: false, totalBytes: 32_302 },
    ],
    skipped: mode === "blocked" ? [{ path: "/cache/upgrade_test/UP_INFO_BLK_UP_TEST_SAVED_CMD", reason: "permission denied" }] : [],
    host: ["connected (goggles)", "Collecting system properties and runtime info", "Checking tinkerglass and other mods"],
  };
  const zip = zipSync({ "summary.json": strToU8(JSON.stringify(summary, null, 2) + "\n") }, { level: 6 });
  diagnostics.reset();
  diagnostics.result = { summary, zip, archiveBytes: zip.length, filename: formatDiagnosticsFilename() };
  diagnostics.stage = "done";
  diagnostics.lines = [
    "running read-only scan (goggles)…",
    "Collecting system properties and runtime info",
    "Checking tinkerglass and other mods",
    `done: ${summary.collected.length} file(s), ${blocking.length} blocking finding(s), ${warnings.length} warning(s)`,
  ];
}
