<script lang="ts">
  // The connect page's live view of goggles on the Wi-Fi network: sign in once (the portal remembers this
  // browser), then the goggles' screen, their buttons and their settings on one page.
  import { onDestroy, onMount } from "svelte";
  import { device } from "#core/contract.ts";
  import type { KeyName } from "#core/input.ts";
  import { embedSupport, resume, signIn, lookup, type Signed } from "#web/goggles-remote.ts";
  import type { NetworkGoggles } from "#web/network-discovery.ts";
  import type { NetworkRemote, RemoteConfig, RemoteState } from "#web/network-remote.ts";
  import { findRemembered, forgetGoggles, type RememberedGoggles } from "#web/remembered.ts";
  import Icon from "./Icon.svelte";
  import MenuButton from "./MenuButton.svelte";
  import RemotePad from "./screen/RemotePad.svelte";
  import RemoteModsPanel from "./screen/RemoteModsPanel.svelte";
  import ScreenView from "./screen/ScreenView.svelte";
  import networkContract from "../../../../../mods/network/contract.json" with { type: "json" };
  import networkMod from "../../../../../mods/network/mod.json" with { type: "json" };

  let { saved = null, found = null, close }: {
    saved?: RememberedGoggles | null;
    found?: NetworkGoggles | null;
    close: () => void;
  } = $props();

  const ua = typeof navigator !== "undefined" ? navigator.userAgent : "";
  const support = embedSupport(ua);
  const digits = device.limits.settings_pin_digits;

  let phase = $state<"resuming" | "pin" | "live" | "unreachable">("resuming");
  let target = $state<NetworkGoggles | null>(null);
  let note = $state("");
  let pin = $state("");
  let keep = $state(true);
  let busy = $state(false);
  let remote = $state.raw<NetworkRemote | null>(null);
  let base = $state("");
  let status = $state<RemoteState | null>(null);
  let config = $state<RemoteConfig | null>(null);
  let configError = $state("");
  let entry = $state<RememberedGoggles | null>(null);
  let source = $state<"viewer" | "player">("viewer");
  let castBusy = $state(false);
  let toast = $state("");
  let timer: ReturnType<typeof setInterval> | undefined;
  let polling = false;
  let alive = true;
  let queue: Promise<unknown> = Promise.resolve();

  const failure = (e: unknown) => e instanceof Error && !(e instanceof TypeError || e instanceof DOMException)
    ? e.message : "Cannot reach the goggles. Check Wi-Fi and the browser's local network access.";

  const castBase = $derived.by(() => {
    if (!status || !base) return "";
    const s = status.screencast;
    if (!s.running || !s.network || !status.network.up) return "";
    const host = /^(?:\d{1,3}\.){3}\d{1,3}$/.test(status.network.address) ? status.network.address : new URL(base).hostname;
    return `http://${host}:${s.http_port ?? networkContract.network.gui_screencast_default_http_port}`;
  });
  const name = $derived(entry?.name || (target?.id ? `tinkerglass-${target.id}` : base.replace(/^http:\/\//, "")) || "goggles");

  function enter(s: Signed) {
    target = s.goggles;
    remote = s.remote;
    base = s.base;
    status = s.state;
    entry = s.entry;
    phase = "live";
    note = "";
    clearInterval(timer);
    timer = setInterval(() => void poll(), 4500);
    void loadConfig();
  }

  function leave(why: string) {
    clearInterval(timer);
    timer = undefined;
    remote = null;
    status = null;
    config = null;
    phase = "pin";
    note = why;
  }

  async function poll() {
    const r = remote;
    if (polling || !r || document.visibilityState === "hidden") return;
    polling = true;
    try {
      const s = await r.state();
      if (alive && remote === r) status = s;
    } catch (e) {
      if (alive && remote === r && !r.connected) {
        if (entry) forgetGoggles(entry.key);
        entry = null;
        leave("Signed out. Enter the PIN again.");
      } else if (alive && remote === r) note = failure(e);
    } finally {
      polling = false;
    }
  }

  async function loadConfig() {
    const r = remote;
    if (!r) return;
    try {
      const cfg = await r.config();
      if (alive && remote === r) { config = cfg; configError = ""; }
    } catch (e) {
      if (alive && remote === r) configError = failure(e);
    }
  }

  function serial<T>(fn: () => Promise<T>): Promise<T> {
    const run = () => alive && remote ? fn() : Promise.reject(new Error("Connect the goggles first."));
    const next = queue.then(run, run);
    queue = next.catch(() => {});
    return next;
  }

  async function press(key: KeyName) {
    const r = remote;
    if (!r) throw new Error("Connect the goggles first.");
    await serial(() => r.key(key));
  }

  async function castAction(on: boolean) {
    const r = remote;
    if (!r || castBusy) return;
    castBusy = true;
    try {
      await r.screencast(on ? "on" : "off");
      await poll();
      setTimeout(() => void poll(), 900);
    } catch (e) {
      toast = failure(e);
    } finally {
      castBusy = false;
    }
  }

  async function launch(id: string) {
    try { await remote?.launch(id); } catch (e) { toast = failure(e); }
  }

  async function saveConfig(mod: string, values: Record<string, string>) {
    const r = remote;
    if (!r) throw new Error("Connect the goggles first.");
    const fields = config?.mods.find((m) => m.id === mod)?.fields ?? [];
    const apply = Object.keys(values).every((key) => fields.find((f) => f.key === key)?.live === true);
    try {
      const result = await r.setConfig(mod, values, apply);
      toast = result.reloading ? "Saved, reloading" : result.reload_needed ? "Saved, reload on the goggles" : "Saved";
      await loadConfig();
      return result;
    } catch (e) {
      toast = failure(e);
      throw e;
    }
  }

  async function submitPin() {
    if (busy || !target) return;
    busy = true;
    note = "";
    try {
      const s = await signIn(target, pin.trim(), { remember: keep, ua });
      if (!alive) { await s.remote.release(); return; }
      pin = "";
      enter(s);
    } catch (e) {
      note = failure(e);
    } finally {
      busy = false;
    }
  }

  async function forgetThisBrowser() {
    const r = remote;
    if (!r) return;
    try {
      await r.logout();
    } catch (e) {
      if (r.connected) { toast = failure(e); return; }
    }
    if (entry) forgetGoggles(entry.key);
    entry = null;
    leave("This browser is forgotten. Enter the PIN to connect again.");
  }

  async function disconnect() {
    clearInterval(timer);
    await remote?.release().catch(() => {});
    remote = null;
    close();
  }

  onMount(async () => {
    // goggles this browser already knows sign in with their token; only new ones ask for the PIN
    const known = saved ?? (found ? findRemembered(found.id || `http://${found.address}`) ?? findRemembered(`http://${found.address}`) : undefined);
    if (!known) {
      if (found) { target = found; phase = "pin"; } else { phase = "unreachable"; note = "No goggles chosen."; }
      return;
    }
    try {
      const s = await resume(known);
      if (!alive) { await s?.remote.release(); return; }
      if (s) { enter(s); return; }
      const g = found ?? await lookup(known.base);
      if (!alive) return;
      if (g) {
        target = g;
        phase = "pin";
        note = "This browser was forgotten. Enter the PIN once more.";
        return;
      }
      phase = "unreachable";
    } catch (e) {
      if (!alive) return;
      phase = "unreachable";
      note = failure(e);
    }
  });

  onDestroy(() => {
    alive = false;
    clearInterval(timer);
    void remote?.release().catch(() => {});
  });
</script>

<section class="panel live" aria-labelledby="live-title" data-testid="goggles-live">
  <div class="ph">
    <MenuButton />
    <h2 id="live-title"><Icon name="goggles" size={17} /> {name}</h2>
    <span class="m">
      {#if phase === "live" && status}
        {status.network.up ? status.network.address : "link off"}{#if status.battery} · <Icon name="bolt" size={12} /> {status.battery.soc}%{/if}
        {#if status.remembered} · <span class="kept"><Icon name="key" size={12} /> remembered</span>{/if}
      {:else if phase === "resuming"}connecting
      {:else if phase === "pin"}control PIN
      {:else}not reachable{/if}
    </span>
    <span class="spacer"></span>
    {#if base}<a class="btn sm" href={`${base}/gui`} target="_blank" rel="noopener noreferrer" aria-label="Goggle GUI"><Icon name="external" size={14} /><span class="lbl">Goggle GUI</span></a>{/if}
    {#if phase === "live"}
      <button class="sm" onclick={forgetThisBrowser} aria-label="Forget" title="Sign out and make the goggles forget this browser"><Icon name="unlink" size={14} /><span class="lbl">Forget</span></button>
    {/if}
    <button class="sm" onclick={disconnect}>{phase === "live" ? "Disconnect" : "Close"}</button>
  </div>

  {#if phase === "resuming"}
    <p class="pad small muted" role="status"><span class="spin"><Icon name="refresh" size={14} /></span> Signing in with the saved token…</p>
  {:else if phase === "unreachable"}
    <div class="pad stack">
      {#if note}<p class="small" role="alert">{note}</p>{/if}
      {#if !support.ok}
        <div class="note warn"><Icon name="alert" size={16} /><span>{support.reason}</span></div>
      {:else}
        <p class="small muted">The goggles did not answer. Check that they are on this Wi-Fi with the Network welcome page on, and that this site may use local network access (the browser asked once).</p>
      {/if}
      <div class="row">
        {#if saved}<a class="btn primary" href={`${saved.base}/gui`} target="_blank" rel="noopener noreferrer"><Icon name="external" size={15} /> Open the goggle GUI</a>{/if}
        <button onclick={() => location.reload()}><Icon name="refresh" size={15} /> Try again</button>
      </div>
    </div>
  {:else if phase === "pin"}
    <form class="pad stack" onsubmit={(e) => { e.preventDefault(); void submitPin(); }}>
      <p class="small muted">Enter the control PIN. Remember this browser to skip it for {networkContract.network.control_device_days} days; the PIN is never stored here.</p>
      <div class="row">
        <label class="small">Control PIN
          <input type="password" inputmode="numeric" autocomplete="off" maxlength={digits} bind:value={pin} placeholder="{digits} digits" disabled={busy} />
        </label>
        <button class="primary" type="submit" disabled={busy || pin.trim().length !== digits}>{busy ? "Connecting…" : "Connect"}</button>
      </div>
      <label class="check small"><input type="checkbox" bind:checked={keep} /> Remember this browser</label>
      {#if note}<p class="small err" role="alert">{note}</p>{/if}
      <p class="small muted">Use trusted Wi-Fi: the PIN and commands travel over unencrypted HTTP.</p>
    </form>
  {:else if status}
    <div class="layout">
      <div class="pic">
        {#if !status.network.up}
          <div class="card shot"><p class="small"><Icon name="alert" size={16} /> The network link is off on the goggles.</p></div>
        {:else if !status.screencast.running}
          <div class="card stack shot">
            <p class="small"><Icon name="cast" size={16} /> Screen Cast is off.</p>
            <div><button class="primary" onclick={() => castAction(true)} disabled={castBusy}><Icon name="play" size={14} /> {castBusy ? "Starting…" : "Start Screen Cast"}</button></div>
          </div>
        {:else if !status.screencast.network}
          <div class="card stack shot">
            <p class="small"><Icon name="alert" size={16} /> Screen Cast runs over USB, not on the network.</p>
            <div><button onclick={() => castAction(false)} disabled={castBusy}><Icon name="stop" size={14} /> Stop Screen Cast</button></div>
          </div>
        {:else if castBase}
          <div class="seg" role="group" aria-label="Screen source">
            <button class:on={source === "viewer"} onclick={() => (source = "viewer")} aria-pressed={source === "viewer"}>Viewer</button>
            <button class:on={source === "player"} onclick={() => (source = "player")} aria-pressed={source === "player"}>Player</button>
            <span class="spacer"></span>
            <a class="btn sm" href={`${castBase}/`} target="_blank" rel="noopener noreferrer" title="The viewer in its own tab"><Icon name="external" size={13} /></a>
            <button class="sm" onclick={() => castAction(false)} disabled={castBusy} aria-label="Stop"><Icon name="stop" size={13} /><span class="lbl">Stop</span></button>
          </div>
          <div class="shot">
          {#key `${source}:${castBase}`}
            {#if source === "viewer"}
              <div class="frame"><iframe src={`${castBase}/`} title="Screen Cast viewer" sandbox="allow-scripts allow-same-origin" allow="autoplay; fullscreen" allowfullscreen referrerpolicy="no-referrer"></iframe></div>
            {:else}
              <ScreenView source={{ kind: "lan", base: castBase }} />
            {/if}
          {/key}
          </div>
        {/if}
      </div>
      <section class="card padbox" aria-label="Goggles buttons"><RemotePad onpress={press} /></section>
      <aside class="side">
        <div class="card">
          <RemoteModsPanel {config} error={configError} onsave={saveConfig} onrefresh={() => void loadConfig()} guiUrl={`${base}/gui`} />
        </div>
        {#if status.apps.length}
          <div class="card stack">
            <h3>Apps</h3>
            <div class="row small">
              {#each status.apps as app (app.id)}
                <button onclick={() => launch(app.id)}><Icon name="play" size={13} /> {app.label}</button>
              {/each}
            </div>
          </div>
        {/if}
      </aside>
    </div>
    {#if !status.remembered}
      {#if !keep && !entry}
        <p class="pad small muted" data-testid="not-remembered">This browser was not asked to be remembered, so the PIN is asked again next visit.</p>
      {:else}
        <p class="pad small muted" data-testid="not-remembered">The goggles did not remember this browser, so the PIN is asked again next visit. That needs Network {networkMod.version} or newer and a writable data folder on the goggles.</p>
      {/if}
    {/if}
    {#if toast || note}<p class="pad small" role="status">{toast || note}</p>{/if}
  {/if}
</section>

<style>
  .live { overflow: visible; }
  .ph { display: flex; align-items: center; flex-wrap: wrap; gap: 6px 10px; }
  .ph h2 { display: inline-flex; align-items: center; gap: 7px; }
  .m { color: var(--muted); font: 400 14px/1.4 var(--f-ui); display: inline-flex; align-items: center; gap: 4px; }
  .kept { color: var(--ok); display: inline-flex; align-items: center; gap: 3px; }
  .spacer { flex: 1; }
  .sm { min-height: 40px; padding: 4px 12px; font-size: 15px; }
  .pad { padding: 12px 14px; }
  .stack { display: grid; gap: 8px; align-content: start; }
  /* --ph is how tall the picture may be (the page sets it); the picture, the keys and the settings are grid areas:
     stacked on a phone, the keys and settings beside the picture on a wide screen */
  .layout { display: grid; grid-template-columns: minmax(0, 1fr); gap: 12px; padding: 12px 14px; align-items: start; }
  .pic, .side { display: grid; gap: 10px; min-width: 0; align-content: start; }
  .card { border: 1px solid var(--line); border-radius: var(--r); padding: 10px; background: var(--surface); min-width: 0; }
  .card h3 { margin: 0; font-size: 14px; color: var(--muted); font-weight: 650; }
  .frame { position: relative; aspect-ratio: 16 / 9; width: min(100%, calc(var(--ph, 4000px) * 16 / 9)); margin-inline: auto; background: #000; border: 1px solid var(--line); border-radius: var(--r); overflow: hidden; }
  .frame iframe { position: absolute; inset: 0; width: 100%; height: 100%; border: 0; }
  .seg { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
  @media (pointer: coarse) { .sm { min-height: 44px; min-width: 44px; } }
  .seg button { min-height: 44px; font-size: 15px; }
  .seg button.on { background: var(--accent-soft); color: var(--accent); border-color: var(--accent); }
  label { display: grid; gap: 4px; font-weight: 560; }
  label.check { display: flex; align-items: center; gap: 6px; font-weight: 500; }
  input[type="password"] { width: 9rem; }
  .err { color: var(--bad); margin: 0; }
  .spin { display: inline-flex; animation: spin 1.1s linear infinite; }
  @keyframes spin { to { transform: rotate(360deg); } }
  @media (min-width: 900px) {
    .layout { grid-template-columns: minmax(0, 1fr) 380px; grid-template-areas: "pic pad" "pic side"; grid-template-rows: auto 1fr; }
    .pic { grid-area: pic; }
    .padbox { grid-area: pad; }
    .side { grid-area: side; }
  }
  /* a phone on its side: the picture takes the height, the source switch and the keys sit beside it, the settings scroll under */
  @media (orientation: landscape) and (max-height: 520px) {
    .layout { grid-template-columns: minmax(0, 1fr) 248px; grid-template-areas: "shot seg" "shot pad" "side side"; grid-template-rows: auto 1fr auto; gap: 8px; padding: 8px; }
    .pic { display: contents; }
    .shot { grid-area: shot; align-self: start; }
    .seg { grid-area: seg; }
    .padbox { grid-area: pad; padding: 6px; align-self: start; }
    .side { grid-area: side; }
    .ph { padding: 4px 10px; flex-wrap: nowrap; }
    .ph .lbl, .seg .lbl { display: none; }
    .ph .sm, .seg .sm { min-width: 44px; padding-inline: 0; }
    .seg { flex-wrap: nowrap; gap: 2px; }
    .seg .spacer { display: none; }
    .seg button:not(.sm) { padding-inline: 10px; }
    .frame { margin-inline: 0; }
  }
  @media (prefers-reduced-motion: reduce) { .spin { animation: none; } }
</style>
