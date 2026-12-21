<script lang="ts">
  import { onDestroy, onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { device } from "#core/contract.ts";
  import { pressKeys, type KeyName } from "#core/input.ts";
  import type { InstalledMods } from "#core/mod/installed.ts";
  import type { Manifest } from "#core/mod/manifest.ts";
  import { app } from "#web/app.svelte.ts";
  import { connection } from "#web/connection.svelte.ts";
  import ErrorNote from "#web/components/ErrorNote.svelte";
  import MenuButton from "#web/components/MenuButton.svelte";
  import Icon from "#web/components/Icon.svelte";
  import type { RemoteConfig, RemoteState } from "#web/network-remote.ts";
  import { NetworkRemote } from "#web/network-remote.ts";
  import {
    findNetworkGoggles, localNetworkPermission, NETWORK_CANDIDATES, normalizeGogglesBase, type NetworkGoggles,
  } from "#web/network-discovery.ts";
  import { lookup } from "#web/goggles-remote.ts";
  import { browserLabel, findRemembered, forgetGoggles, rememberGoggles } from "#web/remembered.ts";
  import { screencastClient } from "#web/screen-usb.ts";
  import { toasts } from "#web/toast.svelte.ts";
  import ModsPanel from "#web/components/screen/ModsPanel.svelte";
  import RemoteModsPanel from "#web/components/screen/RemoteModsPanel.svelte";
  import RemotePad from "#web/components/screen/RemotePad.svelte";
  import ScreenView from "#web/components/screen/ScreenView.svelte";
  import networkContract from "../../../../../mods/network/contract.json" with { type: "json" };

  interface ScreenDemo { frame: string; w: number; h: number; fps: number; latencyMs: number; label?: string }
  interface StageAction { label: string; run?: () => void; href?: string }
  interface StageMessage { text: string; action?: StageAction }

  const devDemo = import.meta.env.DEV && typeof location !== "undefined" &&
    new URLSearchParams(location.search).get("demo") === "screen";
  let demoFrame = $state<ScreenDemo | null>(null);
  let demoPending = $state(devDemo);
  if (devDemo) {
    void import("#web/demo.ts").then(async (m) => {
      await m.demo("screen");
      demoFrame = (globalThis as { __tgScreenDemo?: ScreenDemo }).__tgScreenDemo ?? null;
      demoPending = false;
    }, () => { demoPending = false; });
  }

  const webusb = typeof navigator !== "undefined" && "usb" in navigator && window.isSecureContext;
  const STORE = "tg.goggles.hosts";

  let snapshot = $state<InstalledMods | null>(null);
  let snapshotError = $state("");
  let netBase = $state<string | null>(null);
  let netState = $state<RemoteState | null>(null);
  let netConfig = $state<RemoteConfig | null>(null);
  let netConfigError = $state("");
  let netError = $state("");
  let netFormError = $state("");
  let netActionBusy = $state(false);
  let netBusy = $state(false);
  let addressInput = $state("");
  let pinInput = $state("");
  let remembered = $state<string[]>([]);
  let found = $state<NetworkGoggles[]>([]);
  let finding = $state(false);
  let netPerm = $state<"granted" | "prompt" | "denied" | "unsupported" | null>(null);

  let remote: NetworkRemote | null = null;
  let netTimer: ReturnType<typeof setInterval> | undefined;
  let netRetry: ReturnType<typeof setTimeout> | undefined;
  let netPollBusy = false;
  let alive = true;
  let keyQueue: Promise<unknown> = Promise.resolve();
  let adbAttempt: USBDevice | null = null;
  let seenError: string | null = null;

  const usbConnected = $derived(connection.connected && (!!app.g || !!app.dev));
  const usbMode = $derived(!demoPending && (usbConnected || (devDemo && !!app.g)));
  const netMode = $derived(!usbMode && !!netBase && !!netState);
  const mode = $derived(usbMode ? "usb" : netMode ? "net" : "none");

  const hostOf = (base: string | null) => {
    if (!base) return "";
    try { return new URL(base).hostname; } catch { return base.replace(/^http:\/\//, ""); }
  };

  const status = $derived.by(() => {
    if (devDemo) return {
      tone: "live", text: "Connected, running",
      meta: demoFrame?.label ? `Demo mode, ${demoFrame.label}` : "Demo mode",
    };
    if (mode === "usb") {
      if (app.lost) return { tone: "bad", text: "Lost the goggles", meta: "USB, no answer" };
      const running = app.running;
      const text = !app.status ? "Reading the goggles" :
        running ? "Connected, running" : app.status.installed ? "Connected, mods stopped" : "Connected, tinkerglass not installed";
      return {
        tone: running ? "ok" : "warn", text,
        meta: app.link ? "USB control link" : app.dev ? "USB, ADB" : "USB",
      };
    }
    if (mode === "net" && netState) {
      const streaming = netState.screencast.running && netState.screencast.network && netState.network.up;
      return { tone: "ok", text: streaming ? "Connected, streaming" : "Connected", meta: `Network, ${hostOf(netBase)}` };
    }
    return { tone: "idle", text: "Not connected", meta: "USB or network" };
  });

  $effect(() => {
    const g = app.g;
    const dir = app.status?.dir;
    void app.status?.ram;
    if (!g || !dir || !connection.connected) { snapshot = null; snapshotError = ""; return; }
    let active = true;
    snapshotError = "";
    app.installedSnapshot().then((s) => {
      if (active) { snapshot = s; snapshotError = ""; }
    }, (e) => {
      if (active) { snapshot = null; snapshotError = e instanceof Error ? e.message : String(e); }
    });
    return () => { active = false; };
  });

  const installedMods = $derived.by(() => {
    const list = (app.status?.mods ?? []).filter((m) => m.kind !== "core");
    return list.map((m) => {
      const foundMod = snapshot?.mods.find((x) => x.id === m.id);
      let manifest: Manifest | undefined = foundMod?.release?.manifest ?? foundMod?.local?.meta.manifest ??
        app.bundle?.meta.mods.find((b) => b.manifest.id === m.id)?.manifest;
      const panel = !!(foundMod?.release?.panel?.stored || foundMod?.local?.meta.panel || manifest?.web?.panel);
      // This page uses the shared generic fields for every mod, not custom panel iframes.
      if (manifest) manifest = { ...manifest, web: undefined };
      return { id: m.id, version: m.version, manifest, panel };
    });
  });
  const screencastEntry = $derived(installedMods.find((m) => m.id === "screencast"));
  const screencastVersion = $derived(screencastEntry?.version ?? "");
  const hasScreencast = $derived((app.status?.mods ?? []).some((m) => m.id === "screencast"));
  const hasNetwork = $derived((app.status?.mods ?? []).some((m) => m.id === "network"));

  // Custom panels stay in the app: here they would bypass the dense fields and could claim USB video.
  const safeSnapshot = $derived.by((): InstalledMods | null => {
    if (!snapshot) return null;
    return {
      ...snapshot,
      mods: snapshot.mods.map((m) => {
        const release = m.release ? { ...m.release, panel: undefined } : null;
        const local = m.local ? {
          ...m.local,
          meta: { ...m.local.meta, panel: undefined, manifest: { ...m.local.meta.manifest, web: undefined } },
        } : undefined;
        return { ...m, release, ...(local ? { local } : {}) };
      }),
    };
  });

  function openInstall() {
    app.screen = "install";
    void goto(resolve("/app/install"));
  }

  function showToast(text: string, tone: "ok" | "bad", key = "screen") {
    if (alive) toasts.show(text, tone, key);
  }

  // ModCard's keyed toasts report USB save results; a save failure is transient there, never a
  // persistent ErrorNote, so the stale app error is cleared shortly after.
  $effect(() => {
    const err = app.error;
    if (err && app.errorFrom === "Saving" && err !== seenError) {
      seenError = err;
      setTimeout(() => {
        if (app.error === err && app.errorFrom === "Saving") { app.error = null; app.errorFrom = null; }
      }, 900);
    }
    if (!err) seenError = null;
  });
  const persistentError = $derived(app.error && app.errorFrom !== "Saving" ? app.error : netError || null);
  function dismissPersistentError() {
    if (app.error && app.errorFrom !== "Saving") { app.error = null; app.errorFrom = null; }
    else netError = "";
  }

  const usbReady = $derived(mode === "usb" && !devDemo && !app.lost && !app.usbStock && !!app.usb &&
    !!app.status?.session.running && hasScreencast && hasNetwork);
  const usbKey = $derived(usbReady ? `${app.status?.dir ?? ""}:${screencastVersion}` : "");
  const usbClient = $derived(usbReady && screencastVersion ? screencastClient(screencastVersion) : null);
  const usbMessage = $derived.by((): StageMessage | null => {
    if (mode !== "usb" || devDemo) return null;
    if (app.lost) return { text: "Lost the goggles. Reconnect the USB cable.", action: { label: "Reconnect", run: () => void app.reconnect() } };
    if (!app.status) return { text: "Reading the goggles' status…" };
    if (!hasScreencast) return { text: "Screen Cast is not installed.", action: { label: "Add mods", run: openInstall } };
    if (!hasNetwork) return { text: "Network is not installed; Screen Cast needs it.", action: { label: "Add mods", run: openInstall } };
    if (app.usbStock) return { text: "The goggles are in DJI USB mode.", action: { label: "Switch USB for PC apps", run: () => void app.switchUsb() } };
    if (!app.status.session.running) return { text: "The mods are stopped.", action: { label: "Start mods", run: () => void app.start() } };
    if (!app.usb) return { text: "The goggles have no USB interface for video." };
    return null;
  });

  const netCastBase = $derived.by(() => {
    if (!netState || !netBase) return null;
    const s = netState.screencast;
    if (!s.running || !s.network || !netState.network.up) return null;
    const addr = netState.network.address;
    const host = /^(?:\d{1,3}\.){3}\d{1,3}$/.test(addr) ? addr : hostOf(netBase);
    if (!host) return null;
    const port = s.http_port ?? networkContract.network.gui_screencast_default_http_port;
    return `http://${host}:${port}`;
  });
  const netMessage = $derived.by((): StageMessage | null => {
    if (mode !== "net" || !netState || !netBase) return null;
    const gui = `${netBase}/gui`;
    if (!netState.network.up) return { text: "The network link is off.", action: { label: "Open goggle GUI", href: gui } };
    if (!netState.screencast.running) {
      return { text: "Screen Cast is off.", action: { label: "Start Screen Cast", run: () => void screencastAction("on") } };
    }
    if (!netState.screencast.network) {
      return { text: "Screen Cast is running over USB, not on the network.", action: { label: "Stop Screen Cast", run: () => void screencastAction("off") } };
    }
    if (!netCastBase) return { text: "The goggles report no network address." };
    return null;
  });

  $effect(() => {
    if (!usbMode || devDemo) return;
    const usb = app.usb;
    if (!app.devMode || !usb || app.dev || app.busy || app.lost) return;
    if (adbAttempt === usb) return;
    adbAttempt = usb;
    app.setDevMode(true);
  });

  function enqueue(fn: () => Promise<void>) {
    const run = keyQueue.then(() => alive ? fn() : undefined, () => alive ? fn() : undefined);
    keyQueue = run.catch(() => {});
    return run;
  }

  async function sendUsbKey(key: KeyName) {
    if (!alive) return;
    if (app.busy) throw new Error(`The app is busy: ${app.busy}`);
    const dev = app.dev;
    if (!dev) throw new Error("USB buttons need ADB. Turn on Developer mode in the app.");
    await pressKeys(dev, [key]);
  }

  function enableButtons() {
    adbAttempt = null;
    app.setDevMode(true);
  }

  async function sendNetKey(key: KeyName) {
    const r = remote;
    if (!r || !netState) throw new Error("Connect the goggles over the network first.");
    try {
      await r.key(key);
    } catch (e) {
      if (!r.connected) {
        const ended = await endNetwork(r);
        if (ended && alive) netError = failure(e);
        return;
      }
      throw e;
    }
  }

  async function launchApp(id: string, label: string) {
    const r = remote;
    if (!r) return;
    try {
      await r.launch(id);
      if (alive && remote === r) showToast(`Opening ${label}`, "ok", "screen-launch");
    } catch (e) {
      if (!r.connected) { const ended = await endNetwork(r); if (ended && alive) netError = failure(e); }
      else if (alive && remote === r) showToast(failure(e), "bad", "screen-launch");
    }
  }

  function failure(e: unknown) {
    return e instanceof Error && !(e instanceof TypeError || e instanceof DOMException)
      ? e.message : "Cannot reach the goggles. Check the address, the Network mod and local network access.";
  }

  function loadRemembered(): string[] {
    try {
      const value: unknown = JSON.parse(localStorage.getItem(STORE) ?? "[]");
      return Array.isArray(value) ? value.filter((v): v is string => typeof v === "string" &&
        normalizeGogglesBase(v.replace(/^http:\/\//, "")) === v) : [];
    } catch { return []; }
  }

  function saveRemembered(base: string) {
    remembered = [...new Set([base, ...remembered])].slice(0, 8);
    try { localStorage.setItem(STORE, JSON.stringify(remembered)); } catch { /* private mode */ }
  }

  function stopNetPoll() {
    clearInterval(netTimer);
    netTimer = undefined;
    clearTimeout(netRetry);
    netRetry = undefined;
  }

  function startNetPoll() {
    stopNetPoll();
    netTimer = setInterval(() => { void pollNet(); }, 4500);
  }

  function pollNetSoon(ms = 900) {
    clearTimeout(netRetry);
    netRetry = setTimeout(() => { if (alive && remote) void pollNet(); }, ms);
  }

  async function pollNet() {
    const r = remote;
    if (netPollBusy || !r || !r.connected || typeof document === "undefined" || document.visibilityState === "hidden") return;
    netPollBusy = true;
    try {
      const s = await r.state();
      if (alive && remote === r) { netState = s; netError = ""; }
    } catch (e) {
      if (alive && remote === r && !r.connected) {
        const ended = await endNetwork(r);
        if (ended && alive) netError = failure(e);
      }
    } finally {
      netPollBusy = false;
    }
  }

  async function endNetwork(expected?: NetworkRemote) {
    if (expected && remote !== expected) return false;
    stopNetPoll();
    const r = remote;
    remote = null;
    netBase = null;
    netState = null;
    netConfig = null;
    netConfigError = "";
    netActionBusy = false;
    if (r) await r.release().catch(() => {});
    return true;
  }

  async function closeNetwork() {
    netError = "";
    netFormError = "";
    await endNetwork();
  }

  async function loadRemoteConfig(r: NetworkRemote) {
    try {
      const cfg = await r.config();
      if (alive && remote === r) { netConfig = cfg; netConfigError = ""; }
    } catch (e) {
      if (alive && remote === r) netConfigError = failure(e);
      if (!r.connected) {
        const ended = await endNetwork(r);
        if (ended && alive) netError = failure(e);
      }
    }
  }

  async function refreshRemoteConfig() {
    const r = remote;
    if (!r || !r.connected) return;
    try {
      const cfg = await r.config();
      if (alive && remote === r) { netConfig = cfg; netConfigError = ""; }
    } catch (e) {
      if (!r.connected) {
        const ended = await endNetwork(r);
        if (ended && alive) netError = failure(e);
      } else if (alive && remote === r) netConfigError = failure(e);
    }
  }

  async function saveRemote(mod: string, values: Record<string, string>) {
    const r = remote;
    if (!r || !r.connected) throw new Error("Connect the goggles over the network first.");
    let result;
    try {
      const fields = netConfig?.mods.find((m) => m.id === mod)?.fields ?? [];
      const apply = Object.keys(values).every((key) => fields.find((f) => f.key === key)?.live === true);
      result = await r.setConfig(mod, values, apply);
    } catch (e) {
      if (!r.connected) {
        const ended = await endNetwork(r);
        if (ended && alive) netError = failure(e);
      } else if (alive && remote === r) showToast(failure(e), "bad", "screen-save");
      throw e;
    }
    if (alive && remote === r) showToast(result.reloading ? "Saved, reloading" : result.reload_needed ? "Saved, reload on goggles" : "Saved", "ok", "screen-save");
    try {
      const cfg = await r.config();
      if (alive && remote === r) { netConfig = cfg; netConfigError = ""; }
    } catch (e) {
      if (alive && remote === r) netConfigError = failure(e);
      if (!r.connected) {
        const ended = await endNetwork(r);
        if (ended && alive) netError = failure(e);
      }
    }
    return result;
  }

  async function screencastAction(state: "on" | "off") {
    const r = remote;
    if (!r || !r.connected || netActionBusy) return;
    netActionBusy = true;
    try {
      await r.screencast(state);
      if (alive && remote === r) {
        await pollNet();
        if (alive && remote === r) pollNetSoon();
      }
    } catch (e) {
      if (!r.connected) {
        const ended = await endNetwork(r);
        if (ended && alive) netError = failure(e);
      } else if (alive && remote === r) showToast(failure(e), "bad", "screen-cast");
    } finally {
      if (alive && remote === r) netActionBusy = false;
    }
  }

  async function connectUsb() {
    await app.connect();
  }

  async function connectNetwork() {
    if (netBusy) return;
    netError = "";
    netFormError = "";
    const base = normalizeGogglesBase(addressInput);
    if (!base) { netFormError = "Enter the goggles' IP address or a .local name."; return; }
    const digits = device.limits.settings_pin_digits;
    const pin = pinInput.trim();
    const saved = findRemembered(base);
    if ((!saved || pin) && !new RegExp(`^\\d{${digits}}$`).test(pin)) { netFormError = `Enter the ${digits}-digit control PIN.`; return; }
    netBusy = true;
    const r = new NetworkRemote(base);
    try {
      if (saved && !pin) r.adopt(saved.token);
      else {
        const g = await lookup(base);
        const login = await r.login(pin, { remember: true, label: browserLabel(navigator.userAgent) });
        if (login.remembered) rememberGoggles({
          key: g?.id || base, base: g ? `http://${g.address}` : base, token: login.token,
          name: g?.id ? `tinkerglass-${g.id}` : base.slice(7), used: Date.now(),
        });
      }
      if (!alive) { await r.release().catch(() => {}); return; }
      const s = await r.state();
      if (!alive) { await r.release().catch(() => {}); return; }
      remote = r;
      netBase = base;
      netState = s;
      saveRemembered(base);
      pinInput = "";
      startNetPoll();
      void loadRemoteConfig(r);
    } catch (e) {
      if (saved && !pin && !r.connected) {
        forgetGoggles(saved.key);
        if (alive) netError = "The goggles no longer know this browser. Enter the control PIN.";
      } else if (alive) netError = failure(e);
      await r.release().catch(() => {});
    } finally {
      if (alive) netBusy = false;
    }
  }

  async function find() {
    if (finding) return;
    finding = true;
    netError = "";
    found = [];
    try {
      const perm = await localNetworkPermission();
      if (!alive) return;
      netPerm = perm;
      if (perm === "denied") return;
      const results = await findNetworkGoggles({
        candidates: [...NETWORK_CANDIDATES, ...remembered],
        timeoutMs: perm === "prompt" ? 15000 : 2400,
      });
      if (!alive) return;
      found = results;
      if (results.length && !addressInput.trim()) addressInput = results[0].address;
    } finally {
      if (alive) finding = false;
    }
  }

  onMount(() => {
    remembered = loadRemembered();
    if (remembered.length && !addressInput) addressInput = remembered[0].replace(/^http:\/\//, "");
  });

  onDestroy(() => {
    alive = false;
    stopNetPoll();
    const r = remote;
    remote = null;
    void r?.release().catch(() => {});
    if (app.error && app.errorFrom === "Saving") { app.error = null; app.errorFrom = null; }
  });
</script>

<svelte:head><title>tinkerglass: goggles screen</title></svelte:head>

<div class="screenwrap page stack readable">
  <div class="pagehead">
    <MenuButton />
    <div class="t">
      <h1>Goggles screen</h1>
      <p class="sub" aria-live="polite">
        <span class="st {status.tone}">{status.text}</span>
        <span class="m">{status.meta}</span>
        {#if mode === "net" && netState?.battery}<span class="m">Battery {netState.battery.soc}%</span>{/if}
      </p>
    </div>
    {#if mode === "net"}
      <div class="acts"><button type="button" onclick={closeNetwork}>Close network</button></div>
    {/if}
  </div>

  {#if persistentError}
    <ErrorNote text={persistentError} ondismiss={dismissPersistentError} />
  {/if}

  {#if devDemo && demoPending}
    <div class="panel"><div class="pb"><p class="small muted" role="status">Loading demo…</p></div></div>
  {:else if mode === "none"}
    <div class="connect-grid">
      <section class="panel" aria-labelledby="screen-usb">
        <div class="ph"><h2 id="screen-usb"><Icon name="usb" size={16} /> USB</h2><span class="m">WebUSB</span></div>
        <div class="pb stack tight">
          {#if webusb}
            <p class="small muted">Plug in the goggles and connect in this browser.</p>
            <div>
              <button class="primary" type="button" onclick={connectUsb} disabled={!!app.busy}>
                <Icon name="plug" size={16} /> {app.busy === "Connecting" ? "Connecting…" : "Connect goggles over USB"}
              </button>
            </div>
          {:else}
            <p class="small muted">This browser cannot talk to USB devices. Use Chrome or Edge on a computer, or connect over the network.</p>
            <p class="small"><a href={resolve("/app")}>Open the app</a> or <a href={resolve("/connect")}>the connect page</a> for help.</p>
          {/if}
        </div>
      </section>

      <section class="panel" aria-labelledby="screen-net">
        <div class="ph"><h2 id="screen-net"><Icon name="wifi" size={16} /> Network</h2><span class="m">same Wi-Fi or hotspot</span></div>
        <div class="pb stack tight">
          <form class="stack tight" onsubmit={(e) => { e.preventDefault(); void connectNetwork(); }}>
            <div class="netrow">
              <label class="small">Goggles address or name
                <input type="text" bind:value={addressInput} placeholder="192.168.4.1 or tinkerglass.local" autocomplete="off" spellcheck="false" />
              </label>
              <label class="small">Control PIN
                <input type="password" inputmode="numeric" autocomplete="off" maxlength={device.limits.settings_pin_digits}
                  bind:value={pinInput} placeholder="{device.limits.settings_pin_digits} digits" />
              </label>
            </div>
            <div class="row">
              <button class="primary" type="submit" disabled={netBusy}>
                <Icon name="cast" size={16} /> {netBusy ? "Connecting…" : "Connect over network"}
              </button>
              <button type="button" onclick={find} disabled={finding}>
                <Icon name="refresh" size={16} /> {finding ? "Searching…" : "Find goggles"}
              </button>
            </div>
          </form>
          {#if remembered.length}
            <div class="row small">
              <span class="muted">Saved:</span>
              {#each remembered as base (base)}
                <button type="button" class="link" onclick={() => { addressInput = base.replace(/^http:\/\//, ""); }}>{base.slice(7)}</button>
              {/each}
            </div>
          {/if}
          {#if found.length}
            <div class="row small">
              <span class="muted">Found:</span>
              {#each found as g (g.address)}
                <button type="button" class="link" onclick={() => { addressInput = g.address; }}>{g.address} ({g.mode === "hotspot" ? "hotspot" : "Wi-Fi"})</button>
              {/each}
            </div>
          {/if}
          {#if netPerm === "denied"}<p class="small err">Local network access is blocked for this site. Allow it in the browser's site settings.</p>{/if}
          {#if netFormError}<p class="small err" role="alert">{netFormError}</p>{/if}
          <p class="small muted">Only connect on trusted Wi-Fi: the PIN, settings and commands use unencrypted HTTP.</p>
        </div>
      </section>
    </div>
  {:else}
    <div class="layout">
      <div class="stage">
        {#if mode === "usb"}
          {#if devDemo}
            {#if demoFrame}
              <ScreenView source={{ kind: "demo", ...demoFrame }} />
            {:else}
              <div class="panel"><div class="pb"><p class="small muted" role="status">Loading demo…</p></div></div>
            {/if}
          {:else if usbMessage}
            <div class="statecard panel">
              <div class="pb stack tight">
                <p class="state-text"><Icon name="alert" size={18} /> {usbMessage.text}</p>
                {#if usbMessage.action}
                  <div>
                    <button class="primary" type="button" onclick={() => usbMessage.action?.run?.()} disabled={!!app.busy}>{usbMessage.action.label}</button>
                  </div>
                {/if}
              </div>
            </div>
          {:else if usbClient}
            {#key usbKey}
              <ScreenView source={{ kind: "usb", client: usbClient }} />
            {/key}
          {/if}
        {:else if mode === "net"}
          {#if netMessage}
            <div class="statecard panel">
              <div class="pb stack tight">
                <p class="state-text"><Icon name="alert" size={18} /> {netMessage.text}</p>
                {#if netMessage.action?.href}
                  <div><a class="btn primary" href={netMessage.action.href} target="_blank" rel="noopener noreferrer">{netMessage.action.label}</a></div>
                {:else if netMessage.action?.run}
                  <div>
                    <button class="primary" type="button" onclick={() => netMessage.action?.run?.()} disabled={netActionBusy}>
                      {netActionBusy ? "Working…" : netMessage.action.label}
                    </button>
                  </div>
                {/if}
              </div>
            </div>
          {:else if netCastBase}
            {#key netCastBase}
              <ScreenView source={{ kind: "lan", base: netCastBase }} picks />
            {/key}
            <div class="row stream-actions">
              <button type="button" class="sm" onclick={() => void screencastAction("off")} disabled={netActionBusy}>
                <Icon name="stop" size={14} /> {netActionBusy ? "Stopping…" : "Stop Screen Cast"}
              </button>
              {#if netActionBusy}<span class="small muted" role="status">Working…</span>{/if}
            </div>
          {/if}
        {/if}
      </div>
      <section class="panel buttons-panel" aria-label="Goggles buttons">
          <div class="pb stack tight">
            {#if mode === "usb"}
              <RemotePad onpress={(k) => enqueue(() => sendUsbKey(k))} disabled={!app.dev || !!app.busy || app.lost} />
              {#if !app.dev && !app.lost && !devDemo}
                {#if !app.devMode}
                  <p class="small muted">Buttons over USB use ADB.</p>
                  <div><button type="button" onclick={enableButtons} disabled={!!app.busy}><Icon name="key" size={16} /> Turn on Developer mode</button></div>
                {:else}
                  <p class="small muted" role="status">Connecting USB buttons…</p>
                  <div><button type="button" class="sm" onclick={enableButtons} disabled={!!app.busy}>Retry</button></div>
                {/if}
              {/if}
            {:else if mode === "net"}
              <RemotePad onpress={(k) => enqueue(() => sendNetKey(k))} disabled={!netState || netBusy} />
            {/if}
          </div>
      </section>

      <aside class="sidecol">
        <section class="panel settings-panel" aria-labelledby="screen-settings">
          <div class="ph">
            <h2 id="screen-settings">Settings</h2>
          </div>
          <div class="pb">
            {#if mode === "usb"}
              <ModsPanel mods={installedMods} snapshot={safeSnapshot} error={snapshotError} oninstall={openInstall} />
            {:else if mode === "net" && netBase}
              <div class="stack tight">
                <RemoteModsPanel config={netConfig} error={netConfigError} onsave={saveRemote}
                  onrefresh={() => void refreshRemoteConfig()} guiUrl={`${netBase}/gui`} />
                {#if netState?.apps?.length}
                  <div class="stack tight apps">
                    <h3>Apps</h3>
                    <div class="row small">
                      {#each netState.apps as entry (entry.id)}
                        <button type="button" onclick={() => void launchApp(entry.id, entry.label)}>
                          <Icon name="play" size={14} /> {entry.label}
                        </button>
                      {/each}
                    </div>
                  </div>
                {/if}
                {#if netCastBase}
                  <div class="ls-only">
                    <button type="button" class="sm" onclick={() => void screencastAction("off")} disabled={netActionBusy}>
                      <Icon name="stop" size={14} /> {netActionBusy ? "Stopping…" : "Stop Screen Cast"}
                    </button>
                  </div>
                {/if}
                <div class="small">
                  <a href={`${netBase}/gui`} target="_blank" rel="noopener noreferrer"><Icon name="external" size={13} /> Open goggle GUI</a>
                </div>
              </div>
            {/if}
          </div>
        </section>
      </aside>
    </div>
  {/if}
</div>

<style>
  /* --ph: how tall the picture may be, from what the screen leaves under the page's own bars; the picture, the pad and the
     settings are grid areas so the pad sits under the picture on a phone and beside it on a wide screen */
  .screenwrap {
    --ph: max(220px, calc(100dvh / var(--z) - 330px));
    max-width: max(1100px, calc(var(--ph) * 16 / 9 + 430px)); margin: 0 auto;
    padding: 12px max(16px, env(safe-area-inset-left, 0px)) 40px max(16px, env(safe-area-inset-right, 0px));
  }
  .screenwrap .pagehead { padding: 0; align-items: center; }
  .screenwrap .pagehead .t { gap: 4px; }
  .pagehead h1 { font-size: clamp(25px, 2.4vw, 30px); }
  .stack { gap: 10px; }
  .stack.tight { gap: 8px; }
  .layout { display: grid; grid-template-columns: minmax(0, 1fr); gap: 12px; align-items: start; }
  .stage { min-width: 0; display: grid; gap: 10px; align-content: start; }
  .sidecol { display: grid; gap: 14px; align-content: start; min-width: 0; }
  .buttons-panel .pb { padding: 12px 14px; }
  .settings-panel .ph { padding: 10px 14px; }
  .settings-panel .pb { padding: 10px 14px 12px; }
  .statecard .pb { padding: 22px 20px; }
  .state-text { display: flex; align-items: center; gap: 9px; font-weight: 560; margin: 0; }
  .state-text :global(svg) { flex: none; color: var(--warn); }
  .connect-grid { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: var(--gap); align-items: start; }
  .netrow { display: grid; grid-template-columns: minmax(0, 1.4fr) minmax(0, 1fr); gap: 10px; }
  .connect-grid label { display: grid; gap: 5px; font-weight: 560; }
  .connect-grid input { width: 100%; }
  .err { margin: 0; color: var(--bad); }
  .apps h3 { margin: 4px 0 0; font-size: 14px; color: var(--muted); font-weight: 650; }
  .stream-actions { gap: 8px; }
  .ls-only { display: none; }
  @media (pointer: coarse) { .sidecol a { display: inline-flex; align-items: center; min-height: 44px; } }
  @media (min-width: 900px) {
    .layout { grid-template-columns: minmax(0, 1fr) 380px; grid-template-areas: "stage pad" "stage side"; grid-template-rows: auto 1fr; }
    .stage { grid-area: stage; }
    .buttons-panel { grid-area: pad; }
    .sidecol { grid-area: side; }
  }
  @media (max-width: 760px) {
    .connect-grid { grid-template-columns: minmax(0, 1fr); }
  }
  @media (max-width: 480px) {
    .netrow { grid-template-columns: minmax(0, 1fr); }
  }
  /* a phone on its side: the heading goes, the picture takes the height, the keys sit beside it and the settings scroll under */
  @media (orientation: landscape) and (max-height: 520px) {
    .screenwrap { --ph: max(200px, calc(100dvh / var(--z) - 78px - env(safe-area-inset-top, 0px) - env(safe-area-inset-bottom, 0px))); max-width: none; padding: 4px max(10px, env(safe-area-inset-left, 0px)) 24px max(10px, env(safe-area-inset-right, 0px)); }
    .screenwrap { gap: 6px; }
    .screenwrap .pagehead h1 { display: none; }
    .screenwrap .pagehead .t { flex: 1 1 auto; }
    .layout { grid-template-columns: minmax(0, 1fr) 188px; grid-template-areas: "stage pad" "side side"; gap: 8px; }
    .stage { grid-area: stage; }
    .buttons-panel { grid-area: pad; }
    .sidecol { grid-area: side; }
    .buttons-panel .pb { padding: 8px; }
    .stream-actions { display: none; }
    .ls-only { display: block; }
    .connect-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  }
</style>
