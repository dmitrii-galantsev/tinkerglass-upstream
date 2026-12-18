<script lang="ts">
  // The app's home: goggles at a glance, mods and their settings, and the status tabs.
  // Logs, developer tools and uninstall sit one tab away under More.
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import BootStart from "./BootStart.svelte";
  import Developer from "./Developer.svelte";
  import Remote from "./Remote.svelte";
  import Icon, { type IconName } from "./Icon.svelte";
  import Logs from "./Logs.svelte";
  import SystemStats from "./SystemStats.svelte";
  import OriginLinks from "./OriginLinks.svelte";
  import ModCard from "./ModCard.svelte";
  import Working from "./Working.svelte";
  import type { Manifest } from "#core/mod/manifest.ts";
  import { readInstalledMods, readInstalledModsFrom, type InstalledMods } from "#core/mod/installed.ts";
  import { formatKb, sdCard, type SystemInfo } from "#core/sysinfo.ts";
  import { IS_DEV } from "#web/site.ts";
  import { modules } from "#web/osd.ts";
  import { untrack } from "svelte";
  import { IS_STACK } from "#web/stack.ts";

  const s = $derived(app.status);
  const installedDir = $derived(app.status?.dir);
  const installedRam = $derived(!!app.status?.ram);
  let marketplace = $state<InstalledMods | null>(null);
  let marketplaceError = $state("");
  $effect(() => {
    const g = app.g, link = app.link, dev = app.dev, dir = installedDir;
    void installedRam;
    marketplace = null;
    marketplaceError = "";
    if (!g || !dir) return;
    let active = true;
    const read = link ? readInstalledModsFrom(() => g.status(), async (path, limit) => {
      const bytes = await link.readWhole(path, limit + 1);
      if (!bytes) throw new Error(`installed file missing: ${path}`);
      if (bytes.length > limit) throw new Error(`installed file exceeds size limit: ${path}`);
      return new TextDecoder().decode(bytes);
    }) : dev ? readInstalledMods(dev) : Promise.reject(new Error("installed metadata is unavailable"));
    read.then((snapshot) => { if (active) marketplace = snapshot; },
      (error) => { if (active) marketplaceError = error instanceof Error ? error.message : String(error); });
    return () => { active = false; };
  });
  // lost: the page has no connection (what `s` says is the last sighting); the goggles keep going
  const phase = $derived(
    app.lost ? "lost" : !s?.session.running ? (s?.disabled ? "paused" : "stopped") : app.running ? "running" : "starting",
  );
  const installedMods = $derived(
    (s?.mods ?? []).filter((m) => m.kind !== "core").map((m) => ({
      ...m, manifest: marketplace?.mods.find((item) => item.id === m.id)?.release?.manifest ??
        marketplace?.mods.find((item) => item.id === m.id)?.local?.meta.manifest ??
        app.bundle?.meta.mods.find((b) => b.manifest.id === m.id)?.manifest,
    })),
  );
  const platformVersion = $derived(s?.version ?? "--");
  let selectedId = $state<string | null>(null);
  let dirtyMods = $state<Record<string, boolean>>({});
  $effect(() => {
    if (!installedMods.length) { selectedId = null; return; }
    if (!selectedId || !installedMods.some((m) => m.id === selectedId)) selectedId = installedMods[0].id;
  });
  const modIcon = (id: string, m?: Manifest): IconName =>
    (m?.id ?? id) === "pcdisplay" ? "monitor" : (m?.id ?? id) === "background" ? "image" : (m?.id ?? id) === "sounds" ? "bolt" : "puzzle";
  const hash = typeof location !== "undefined" ? location.hash.slice(1) : "";
  let tab = $state<"mods" | "remote" | "logs" | "more">(hash === "logs" || hash === "more" || hash === "remote" ? hash : "mods");
  let confirmRemove = $state(false);
  const fwOk = $derived(app.fw?.status === "supported");

  const openInstall = (screen: "install" | "marketplace") => {
    app.screen = screen;
    void goto(resolve("/app/install"));
  };
  const without = (_id: string) => { openInstall("install"); };
  // a full install of the installed mods (a new version, switched as a whole: no half-updated mix)
  const update = (ram: boolean) => {
    if (installedMods.length) openInstall("marketplace");
    else void app.install(app.update?.selection ?? app.selection(), { ram });
  };
  const upd = $derived(app.update);
  const down = $derived(upd ? null : app.downgrade);
  const downgrade = (ram: boolean) => {
    if (installedMods.length) openInstall("marketplace");
    else void app.install(app.downgrade?.selection ?? app.selection(), { ram, downgrade: true });
  };
  // a crash notice can be dismissed; it comes back only for a different crash
  const dismissedKey = "tg.crash.dismissed";
  let dismissed = $state((() => { try { return localStorage.getItem(dismissedKey); } catch { return null; } })());
  const dismissCrash = () => { dismissed = s?.last_crash ?? null; try { localStorage.setItem(dismissedKey, dismissed ?? ""); } catch { /* private window */ } };
  // memory and storage (More), the SD card's free space (here); read again with every status
  let info = $state<SystemInfo | null>(null);
  $effect(() => {
    void app.status;
    const g = app.g;
    if (!g) { info = null; return; }
    let live = true;
    g.systemInfo().then((i) => { if (live) info = i; }, () => {});
    return () => { live = false; };
  });
  const sd = $derived(info ? sdCard(info.disks) : null);
  const health = $derived(modules(app.status));
  // a time series of the goggles' free memory, sampled with every status read while this page is open
  let memory = $state<{ t: number; avail: number; total: number }[]>([]);
  $effect(() => {
    const m = info?.memory;
    if (m) memory = [...untrack(() => memory).slice(-239), { t: Date.now(), avail: m.availableKb, total: m.totalKb }];
  });
  const titles = { running: "Mods are running", starting: "Mods are starting", paused: "Mods are paused", stopped: "Mods are stopped", lost: "Lost the goggles" };
</script>

<div class="stack ov">
  <div class="pagehead">
    <div class="t">
      <div class="title-line">
        <h1>{app.pairName || "Goggles"}</h1>
        {#if s?.ram}<span class="pill warn">trial until reboot</span>{/if}
      </div>
      <p class="sub" aria-live="polite">
        <span class="st {phase === 'running' ? 'ok' : phase === 'starting' ? 'live' : phase === 'lost' || phase === 'paused' ? 'warn' : 'idle'}">{titles[phase]}</span>
        <span class="m ver">{platformVersion.replace(/-[0-9a-f]{7,}$/, "")}</span>
        {#if s?.battery}
          <span class="m batt" title="Battery temperature {(s.battery.temp_c10 / 10).toFixed(1)} C"><Icon name="bolt" size={13} /> {s.battery.soc}%{#if s.battery.charging}{", charging"}{/if}</span>
        {/if}
        <span class="m">
          {#if phase === "lost"}reconnecting; the mods keep running
          {:else if phase === "running"}{s?.ram ? "trial until reboot" : app.bootState === "on" ? "now and after every power-on" : "until power-off"}
          {:else if phase === "starting"}restarting the goggles' menu
          {:else if phase === "paused"}start at power-on is off (tg boot never)
          {:else}the goggles' normal menu{/if}
        </span>
      </p>
    </div>
    <div class="acts">
      {#if phase === "lost"}
        <button class="primary" onclick={app.reconnect} disabled={!!app.busy}><Icon name="plug" size={16} /> Reconnect</button>
      {:else if phase === "paused"}
        <button class="primary" onclick={() => app.safeMode(false)} disabled={!!app.busy}><Icon name="play" size={16} /> Resume mods</button>
      {:else if phase === "stopped"}
        <button class="primary" onclick={app.start} disabled={!!app.busy}><Icon name="play" size={16} /> Start mods</button>
      {:else}
        <button onclick={app.restart} disabled={!!app.busy}><Icon name="refresh" size={16} /> Restart</button>
        <button onclick={app.stop} disabled={!!app.busy}><Icon name="stop" size={16} /> Stop mods</button>
      {/if}
      <a class="btn" href={resolve("/mods")}><Icon name="puzzle" size={16} /> Get mods</a>
      <button onclick={app.disconnect} disabled={!!app.busy}
        title="Lets go of USB/ADB so other programs can use the goggles. Nothing on them changes."><Icon name="unlink" size={16} /> Disconnect</button>
    </div>
  </div>

  <section class="plate" aria-label="This pair">
    <div class="ro"><span>TinkerGlass</span><b>{platformVersion.replace(/-[0-9a-f]{7,}$/, "")}</b><i>{platformVersion.match(/-([0-9a-f]{7,})$/)?.[1] ?? ""}{s?.ram ? " until reboot" : " persistent"}</i></div>
    <div class="ro" class:warn={!fwOk}><span>DJI firmware</span><b>{app.fw?.version ?? "--"}</b><i>{fwOk ? "supported" : "untested"}</i></div>
    <div class="ro" class:ok={app.running} class:warn={!!health && health.loaded < health.expected}><span>health</span><b>{health ? `${health.loaded} / ${health.expected}` : "--"}</b><i>{health ? "modules loaded" : "no report yet"}</i></div>
    <div class="ro"><span>boot start</span><b>{({ on: "On", off: "Off", paused: "Paused", unavailable: "None", unknown: "--" })[app.bootState]}</b><i>{s?.last_boot ? s.last_boot.slice(5, 16).replace("T", " ") : "at power-on"}</i></div>
    <div class="ro" class:warn={app.usbStock}><span>link</span><b>{app.usbStock ? "DJI USB" : s?.usb?.active || app.link ? "USB mode" : "ADB"}</b><i>{app.usbRestart ? "new layout after restart" : app.usbStock ? "PC apps need a switch" : "control interfaces"}</i></div>
    {#if sd}<div class="ro" class:warn={sd.freeKb < sd.totalKb * 0.05}><span>SD card</span><b>{formatKb(sd.freeKb).split(" ")[0]}<small>{formatKb(sd.freeKb).split(" ")[1] ?? ""} free</small></b><i>of {formatKb(sd.totalKb)}</i></div>{/if}
  </section>

  {#if app.finalCheck && app.progress}<div class="panel"><div class="pb"><Working slim /></div></div>{/if}

  {#if s?.last_crash && s.last_crash !== dismissed && !app.running && !app.busy}
    <div class="note bad">
      <Icon name="alert" />
      <strong>The mods stopped after a crash.</strong>
      <span class="small mono">{s.last_crash}</span>
      {#if app.suspect && !app.suspect.startsWith("core") && app.suspect !== "loader"}
        <div class="row">
          <span>Most likely cause: <strong>{app.suspect}</strong>.</span>
          <button onclick={() => without(app.suspect!)} disabled={!!app.busy}>Reinstall without it</button>
        </div>
      {/if}
      <div><button class="ghost" onclick={dismissCrash}>Dismiss</button></div>
    </div>
  {/if}

  {#if upd}
    <div class="note info upd">
      <Icon name="sparkle" />
      <div class="upd-top">
        <div class="stack tight">
          <strong>{IS_STACK ? "Different stack build" : "Update available"}{upd.from !== upd.to ? `: ${upd.from} to ${upd.to}` : ""}</strong>
          {#if IS_STACK}<span>This build can be older than the installed platform or mods.</span>{/if}
          {#if installedMods.length}<span>Review the update and choose a permanent install or a try.</span>{/if}
        </div>
        {#if installedMods.length}
          <button class="primary" onclick={() => update(false)} disabled={!!app.busy}><Icon name="download" size={18} /> Review update</button>
        {/if}
      </div>
      {#if upd.changed.length || upd.core}
        <ul class="small">
          {#each upd.changed as c (c.id)}<li>{c.name} {c.from} to {c.to}</li>{/each}
          {#if upd.core}<li>tinkerglass' core</li>{/if}
        </ul>
      {/if}
      {#if upd.gone.length}<span>Not in this version any more{IS_DEV ? "" : ", so the update removes it"}: <strong>{upd.gone.join(", ")}</strong>.</span>{/if}
      {#if installedMods.length}{:else if IS_DEV}
        <span>Try runs this version until the goggles restart; the installed version comes back afterwards. A persistent update replaces the installed version{app.bootState === "on" ? " and keeps start at power-on" : ""}.</span>
        <div class="row">
          <button class="primary" onclick={() => update(false)} disabled={!!app.busy}><Icon name="download" size={18} /> Update permanently</button>
          <button onclick={() => update(true)} disabled={!!app.busy}><Icon name="play" size={18} /> Try until restart</button>
        </div>
      {:else}
        <span>Everything is installed anew, as one piece. Your settings{app.bootState === "on" ? " and start at power-on" : ""} stay as they are.</span>
        <div><button class="primary" onclick={() => update(false)} disabled={!!app.busy}><Icon name="download" size={18} /> Update</button></div>
      {/if}
    </div>
  {/if}

  {#if down}
    <div class="note warn down">
      <Icon name="alert" />
      <strong>This site has an older version: {down.from} to {down.to}</strong>
      {#if down.changed.length || down.core}
        <ul class="small">
          {#each down.changed as c (c.id)}<li>{c.name} {c.from} to {c.to}</li>{/each}
          {#if down.core}<li>tinkerglass' core</li>{/if}
        </ul>
      {/if}
      {#if down.gone.length}<span>Not in this version: <strong>{down.gone.join(", ")}</strong>. It is left out; its settings stay on the goggles.</span>{/if}
      <span>Developer mode only. Installed like an update (a new version directory, checked and switched as a whole). A permanent downgrade that fails its health check is rolled back to the installed version. A try until restart returns to the installed version after restart. Newer settings that the older version does not know are ignored.</span>
      <div class="row">
        {#if installedMods.length}
          <button class="danger" onclick={() => downgrade(false)} disabled={!!app.busy}><Icon name="download" size={18} /> Review downgrade</button>
        {:else}
          <button onclick={() => downgrade(true)} disabled={!!app.busy}><Icon name="play" size={18} /> Try until restart</button>
          <button class="danger" onclick={() => downgrade(false)} disabled={!!app.busy}><Icon name="download" size={18} /> Downgrade permanently</button>
        {/if}
      </div>
    </div>
  {/if}

  {#if app.progress && app.op && (app.op.kind === "restart" || app.op.kind === "save")}<Working compact />{/if}

  <div class="tabs" role="group" aria-label="Goggles views">
    <button aria-pressed={tab === "mods"} class:active={tab === "mods"} onclick={() => (tab = "mods")}><Icon name="puzzle" size={17} /> Mods</button>
    <button aria-pressed={tab === "remote"} class:active={tab === "remote"} onclick={() => (tab = "remote")}><Icon name="cast" size={17} /> Remote</button>
    <button aria-pressed={tab === "logs"} class:active={tab === "logs"} onclick={() => (tab = "logs")}><Icon name="log" size={17} /> Logs</button>
    <button aria-pressed={tab === "more"} class:active={tab === "more"} onclick={() => (tab = "more")}><Icon name="settings" size={17} /> More</button>
  </div>

  {#if tab === "mods"}
    {#if marketplaceError}<p class="small" role="alert">Installed mod metadata: {marketplaceError}</p>{/if}
    {#if installedMods.length}
      <div class="mod-bar">
        <div class="mods-list" role="group" aria-label="Installed mods">
          {#each installedMods as m (m.id)}
            {@const active = m.id === selectedId}
            <button type="button" class="mod-chip" class:active aria-pressed={active}
              onclick={() => (selectedId = m.id)}>
              <Icon name={modIcon(m.id, m.manifest)} size={15} />
              <span class="mod-name">{m.manifest?.name ?? m.id}</span>
              {#if dirtyMods[m.id]}
                <span class="unsaved-dot" title="Unsaved changes" aria-label="Unsaved changes"></span>
              {/if}
            </button>
          {/each}
        </div>
        <button class="add-mods sm" onclick={() => openInstall("install")} disabled={!!app.busy}>
          <Icon name="puzzle" size={14} /> Add or remove mods
        </button>
      </div>
      <div class="mods-detail">
        {#each installedMods as m (m.id)}
          <div class="mods-pane" class:hidden={m.id !== selectedId}>
            <ModCard id={m.id} version={m.version} manifest={m.manifest} snapshot={marketplace}
              active={m.id === selectedId}
              ondirty={(d) => { if (!!dirtyMods[m.id] !== d) dirtyMods[m.id] = d; }} />
          </div>
        {/each}
      </div>
    {:else}
      <div class="card empty">
        <span class="ico"><Icon name="puzzle" size={24} /></span>
        <h3>No mods installed yet</h3>
        <p class="muted">Only the core services are installed. Add a mod to see it here.</p>
      </div>
      <div><button onclick={() => openInstall("install")} disabled={!!app.busy}><Icon name="puzzle" size={18} /> Add or remove mods</button></div>
    {/if}
  {:else if tab === "remote"}
    {#if app.lost}
      <p role="status">Reconnect the USB cable to use Remote.</p>
    {:else if !app.devMode}
      <div class="card">
        <h3>Remote and Screen Cast</h3>
        <p>Remote needs USB and Developer mode for screenshots and buttons. Connecting over ADB makes SELinux permissive until reboot.</p>
        <div><button onclick={() => (tab = "more")}>Open Developer mode settings</button></div>
      </div>
    {:else if !app.dev}
      <p role="status">Waiting for USB debugging (ADB). If it does not connect, reconnect the goggles.</p>
    {:else}
      {#key app.dev}
        <Remote snapshot={marketplace} metadataError={marketplaceError} />
      {/key}
    {/if}
  {:else if tab === "logs"}
    <Logs />
  {:else}
    <div class="stack">
      <div class="card">
        <div class="row between">
          <div class="stack tight">
            <h3>Developer mode</h3>
            <p class="muted small">Enables the Remote tab, root terminal, raw status and experimental mods.</p>
          </div>
          <label class="switch"><input type="checkbox" role="switch" checked={app.devMode} onchange={(e) => app.setDevMode(e.currentTarget.checked)} /> <span class="small">{app.devMode ? "On" : "Off"}</span></label>
        </div>
      </div>
      {#if app.devMode}<Developer />{/if}

      <section class="panel" aria-labelledby="h-pair">
        <div class="ph"><h2 id="h-pair">This pair</h2><span class="m">status details</span></div>
        <table class="t tight"><tbody>
          <tr><td>platform</td><td class="hi">{s?.version ?? "--"}{#if s?.ram} <button class="link" onclick={app.endTry} disabled={!!app.busy}
            title="Ends the temporary install now, as a restart would: the stock UI comes back and the installed version on the goggles is current again.">End try</button>{/if}</td></tr>
          <tr><td>DJI firmware</td><td>{app.fw?.version ?? "--"}, {fwOk ? "supported" : "untested"}</td></tr>
          <tr><td>health</td><td>{health ? `${health.loaded} / ${health.expected} modules loaded` : "no report yet"}</td></tr>
          <tr><td>link</td><td>{app.usbStock ? "DJI USB" : s?.usb?.active || app.link ? "USB mode" : "ADB"}</td></tr>
          {#if marketplace}<tr><td>from</td><td><OriginLinks origin={marketplace.origins?.platform}
            fallback={marketplace.ram ? "Temporary build, source not recorded" : "Source not recorded"} /></td></tr>{/if}
          <tr><td>mods</td><td class="hi">{installedMods.length ? installedMods.map((m) => `${m.manifest?.name ?? m.id} ${m.version}`).join(", ") : "core only"}</td></tr>
          {#if s?.battery}<tr><td>battery</td><td>{s.battery.soc}%{s.battery.charging ? ", charging" : ""}, {(s.battery.temp_c10 / 10).toFixed(1)} C</td></tr>{/if}
          {#if sd}<tr><td>SD card</td><td>{formatKb(sd.freeKb)} free of {formatKb(sd.totalKb)}</td></tr>{/if}
          {#if app.usbStock}<tr><td>USB</td><td><span class="st warn">DJI USB mode</span> <button class="link" onclick={app.switchUsb} disabled={!!app.busy}
            title="PC apps (eyepiece-pc, the PC Display panel) need the tinkerglass USB mode. A power-on start enters it by itself; this does it now, until the goggles restart.">Switch for PC apps</button></td></tr>
          {:else if app.usbRestart}<tr><td>USB</td><td><span class="st warn">restart the goggles once to use the new USB mode</span></td></tr>{/if}
          {#if s?.last_crash}<tr><td>last crash</td><td class="mn">{s.last_crash}</td></tr>{/if}
        </tbody></table>
        <div class="pb"><BootStart /></div>
      </section>

      <SystemStats {info} />
      {#if memory.length || info?.memory}
        <section class="panel" aria-labelledby="h-mem">
          <div class="ph"><h2 id="h-mem">Memory available</h2><span class="m">sampled by this page</span></div>
          <div class="pb">
            {#if memory.length > 1}
              {@const max = Math.max(...memory.map((p) => p.total))}
              {@const t0 = memory[0].t}
              {@const span = Math.max(1, memory[memory.length - 1].t - t0)}
              <svg class="ch" viewBox="0 0 300 110" role="img" aria-label="Free memory on the goggles over this session, last {formatKb(memory[memory.length - 1].avail)}">
                <line class="gl" x1="0" x2="300" y1="10" y2="10" /><line class="gl" x1="0" x2="300" y1="55" y2="55" /><line class="ax" x1="0" x2="300" y1="100" y2="100" />
                <polyline fill="none" stroke="var(--acc)" stroke-width="1.6" points={memory.map((p) => `${((p.t - t0) / span) * 300},${100 - (p.avail / max) * 90}`).join(" ")} />
                <text x="2" y="8">{formatKb(max)}</text><text x="2" y="96">0</text><text x="298" y="96" text-anchor="end">now</text>
              </svg>
              <p class="m muted">{formatKb(memory[memory.length - 1].avail)} of {formatKb(max)}, {memory.length} samples since {new Date(t0).toLocaleTimeString()}</p>
            {:else if info?.memory}
              <p class="m">{formatKb(info.memory.availableKb)} of {formatKb(info.memory.totalKb)}; the chart fills as the page reads again.</p>
            {/if}
          </div>
        </section>
      {/if}

      <div class="card danger-zone">
        <h3>Uninstall</h3>
        <p class="muted small">Removes tinkerglass from the goggles and brings back their normal menu. Settings and pictures stay unless you remove them too.</p>
        <p class="muted small">Undo from the command line: <code>./tg rollback</code> swaps back to the version installed before.</p>
        {#if !confirmRemove}
          <div><button class="danger" onclick={() => (confirmRemove = true)} disabled={!!app.busy}><Icon name="trash" size={18} /> Uninstall…</button></div>
        {:else}
          <div class="row">
            <button class="danger" onclick={() => app.remove(false)} disabled={!!app.busy}>Uninstall, keep settings</button>
            <button class="danger" onclick={() => app.remove(true)} disabled={!!app.busy}>Uninstall and remove settings</button>
            <button class="ghost" onclick={() => (confirmRemove = false)}>Cancel</button>
          </div>
        {/if}
      </div>
    </div>
  {/if}
</div>

<style>
  .ov { grid-template-columns: minmax(0, 1fr); gap: 8px; }
  .pagehead { padding: 0; gap: 8px 16px; }
  .pagehead .t { gap: 5px; flex-basis: 360px; }
  .pagehead h1 { font-size: clamp(26px, 3vw, 32px); }
  .pagehead .sub { font-size: 14px; gap: 3px 12px; }
  .pagehead .sub .m { font-size: 12px; }
  .plate { gap: 6px; }
  .plate .ro { padding: 5px 10px 6px; }
  .plate .ro > b { font-size: 18px; margin: 1px 0; }
  .plate .ro > span { font-size: 10.5px; }
  .plate .ro > i { font-size: 11.5px; }
  .title-line { display: flex; align-items: center; gap: 12px; flex-wrap: wrap; }
  .ver { color: var(--ink); font-weight: 650; }
  .batt { display: inline-flex; align-items: center; gap: 4px; color: var(--ink); }
  .batt :global(svg) { color: var(--accent); }
  .upd-top { display: flex; gap: 12px; align-items: center; justify-content: space-between; flex-wrap: wrap; }
  .mod-bar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
  .mods-list { display: flex; align-items: center; gap: 4px; flex: 1 1 0; min-width: 0; overflow-x: auto; scrollbar-width: none; padding-bottom: 1px; }
  .mods-list::-webkit-scrollbar { display: none; }
  .mod-chip { display: inline-flex; align-items: center; gap: 5px; flex: none; padding: 5px 9px; min-height: 30px; border-radius: 999px;
    border: 1px solid var(--line); background: var(--surface); color: var(--muted); font: 600 12.5px/1 var(--f-ui); justify-content: flex-start; }
  .mod-chip:hover:not(:disabled) { border-color: var(--accent); color: var(--ink); }
  .mod-chip.active { border-color: color-mix(in srgb, var(--accent) 55%, var(--line)); background: var(--accent-soft); color: var(--accent); }
  .mod-name { font-weight: 650; color: var(--ink); white-space: nowrap; }
  .mod-chip.active .mod-name { color: var(--ink); }
  .unsaved-dot { width: 7px; height: 7px; border-radius: 50%; background: var(--warn); flex: none; }
  .add-mods { flex: none; min-height: 30px; padding: 5px 10px; font-size: 12.5px; border-radius: 999px; }
  .mods-detail { min-width: 0; }
  .mods-pane.hidden { display: none; }
  @media (pointer: coarse) {
    .mod-chip, .add-mods { min-height: 40px; }
  }
  /* scrolls sideways if it must, never up and down: the line is a shadow, the indicator and the
     focus ring stay inside the bar (overflow-x: auto makes the y axis scroll on any overhang) */
  .tabs { display: flex; gap: 2px; box-shadow: inset 0 -1px var(--line); margin-top: 0; overflow-x: auto; overflow-y: hidden; scrollbar-width: none; }
  .tabs button { background: none; border: none; border-radius: 0; padding: 7px 12px; color: var(--muted); min-height: 34px; position: relative; flex: none; font-size: 13.5px; }
  .tabs button:focus-visible { outline-offset: -2px; }
  .tabs button::after { content: ""; position: absolute; inset: auto 0 0; height: 2px; background: var(--acc); transform: scaleX(0); transition: transform 0.2s; }
  .tabs button:hover:not(:disabled) { color: var(--ink); background: none; }
  .tabs button.active { color: var(--tx1); }
  .tabs button.active::after { transform: scaleX(1); }
  @media (min-width: 900px) {
    .pagehead h1 { font-size: 28px; }
    .plate .ro { padding: 3px 9px 4px; }
    .plate .ro > b { font-size: 17px; }
    .tabs button { min-height: 32px; padding-block: 5px; }
    .mod-chip, .add-mods { min-height: 28px; }
  }
  @media (max-width: 600px) {
    .ov > .plate { display: none; }
    .pagehead .sub > span:last-child { display: none; }
  }
  @media (max-width: 480px) {
    .tabs button { flex: 1; padding-inline: 4px; font-size: 14px; }
    .tabs button :global(svg) { display: none; }
  }
  .empty { justify-items: center; text-align: center; padding: 32px; }
  .empty .ico { display: inline-grid; place-items: center; width: 40px; height: 40px; border-radius: var(--r); background: var(--surface-2); color: var(--muted); }
  .upd ul, .down ul { margin: 0; padding-left: 20px; }
  .danger-zone { border-color: color-mix(in srgb, var(--bad) 35%, var(--line)); }
</style>
