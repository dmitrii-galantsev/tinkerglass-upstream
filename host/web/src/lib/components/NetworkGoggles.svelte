<script lang="ts">
  import { onDestroy, onMount } from "svelte";
  import { pairHistory } from "#web/goggles-picker.ts";
  import Icon from "./Icon.svelte";
  import NetworkControl from "./NetworkControl.svelte";
  import {
    findNetworkGoggles, localNetworkPermission, normalizeGogglesBase, NETWORK_CANDIDATES,
    type LocalNetworkPermission, type NetworkGoggles,
  } from "#web/network-discovery.ts";

  import { embedSupport } from "#web/goggles-remote.ts";
  import { forgetGoggles, readRemembered, type RememberedGoggles } from "#web/remembered.ts";

  let { embedded = false, onremote }: {
    embedded?: boolean;
    /** open the live view (screen, buttons, settings) on the page instead of the small remote below */
    onremote?: (t: { found?: NetworkGoggles; saved?: RememberedGoggles }) => void;
  } = $props();
  const STORE = "tg.goggles.hosts";
  let phase = $state<"idle" | "searching" | "done">("idle");
  let found = $state<NetworkGoggles[]>([]);
  let permission = $state<LocalNetworkPermission>("prompt");
  let remembered = $state<string[]>([]);
  let signedIn = $state<RememberedGoggles[]>([]);
  let hostInput = $state("");
  let hostError = $state("");
  let selected = $state("");
  const hosted = typeof location !== "undefined" && location.origin === "https://tg.popi.tech";
  const typed = $derived(normalizeGogglesBase(hostInput));
  const support = embedSupport(typeof navigator !== "undefined" ? navigator.userAgent : "");
  let alive = true;

  function loadRemembered(): string[] {
    try {
      const value: unknown = JSON.parse(localStorage.getItem(STORE) ?? "[]");
      return Array.isArray(value) ? value.filter((v): v is string => typeof v === "string" && normalizeGogglesBase(v.replace(/^http:\/\//, "")) === v) : [];
    } catch { return []; }
  }
  function saveRemembered(list: string[]) {
    remembered = list;
    try { localStorage.setItem(STORE, JSON.stringify(list)); } catch { /* private mode */ }
  }
  async function search() {
    if (phase === "searching" || selected) return;
    hostError = "";
    if (hostInput.trim() && !typed) { hostError = "Enter an IP address or a name like tinkerglass-ab12.local."; return; }
    if (typed && !remembered.includes(typed)) saveRemembered([...remembered, typed]);
    selected = "";
    found = [];
    phase = "searching";
    permission = await localNetworkPermission();
    if (!alive || permission === "denied") { phase = "idle"; return; }
    const r = await findNetworkGoggles({ candidates: [...NETWORK_CANDIDATES, ...remembered], timeoutMs: permission === "prompt" ? 15000 : 2400 });
    permission = await localNetworkPermission();
    if (!alive) return;
    found = r;
    phase = "done";
  }

  onMount(() => {
    remembered = loadRemembered();
    signedIn = readRemembered();
  });
  onDestroy(() => { alive = false; });
</script>

<section id="wifi" class="net" class:panel={!embedded} class:embedded aria-labelledby="net-title">
  <div class="ph" class:compact={embedded}>
    <h2 id="net-title"><Icon name="wifi" size={16} /> Network</h2>
    <span class="m">hotspot or the same Wi-Fi; remote control, install over USB</span>
  </div>
  <div class="pb body">

  {#if hosted && !support.ok}
    <p class="small warn" role="note" data-testid="no-embed"><Icon name="alert" size={14} /> {support.reason}</p>
  {/if}
  <form class="row host" onsubmit={(e) => { e.preventDefault(); void search(); }}>
    <input type="text" aria-label="Optional goggles IP address or name" bind:value={hostInput}
      placeholder="IP or .local name" autocomplete="off" spellcheck="false" />
    <button type="submit" disabled={phase === "searching" || !!selected}>
      <Icon name="refresh" size={16} /> {phase === "done" ? "Search again" : "Find goggles"}
    </button>
  </form>
  <div class="row small">
    {#each remembered as base (base)}<a href={`${base}/gui`} target="_blank" rel="noopener noreferrer">{base.slice(7)}</a>{/each}
    {#each pairHistory().filter(p => p.name && !remembered.includes(`http://${p.name}.local`)) as pair}
      <button class="link" disabled={phase === "searching" || !!selected} onclick={() => { hostInput = `${pair.name}.local`; void search(); }}>Find {pair.name}</button>
    {/each}
  </div>
  {#if hosted && onremote && signedIn.length}
    <div class="row small" aria-label="Goggles this browser is signed in to">
      <span class="muted">Signed in:</span>
      {#each signedIn as s (s.key)}
        <span class="saved">
          <button class="link" onclick={() => onremote({ saved: s })} title={s.base.slice(7)}>{s.name}</button>
          <button class="link" aria-label={`Forget ${s.name} on this browser`} title="Forget on this browser"
            onclick={() => { forgetGoggles(s.key); signedIn = readRemembered(); }}><Icon name="x" size={11} /></button>
        </span>
      {/each}
    </div>
  {/if}
  {#if hostError}<p class="small warn" role="alert">{hostError}</p>{/if}
  {#if found.length}
    <div class="found" class:chosen={!!selected}>
      {#each found as g (g.address)}
        {#if !selected || selected === g.address}
        <div class="row item">
          <span class="gname"><Icon name="goggles" size={18} /> Goggles{#if g.id} <span class="pill">{g.id}</span>{/if}
            <span class="pill ok">{g.mode === "hotspot" ? "Hotspot" : "Wi-Fi"}</span>
          </span>
          <span class="mono small muted">{g.address} {g.hostname}</span>
          {#if hosted && onremote}
            <button class="primary" onclick={() => onremote({ found: g })}>Remote</button>
          {:else if hosted && selected !== g.address}
            <button class="primary" onclick={() => (selected = g.address)} disabled={!!selected}>Remote</button>
          {/if}
          <a class="btn" href={g.guiUrl} target="_blank" rel="noopener noreferrer"><Icon name="cast" size={16} /> Open goggle GUI</a>
          {#if selected === g.address}
            <NetworkControl base={`http://${g.address}`} close={() => (selected = "")} />
          {/if}
        </div>
        {/if}
      {/each}
    </div>
  {:else if phase === "searching"}
    <p class="row small muted" role="status"><span class="spin"><Icon name="refresh" size={16} /></span> Looking for goggles on your network…</p>
  {:else if phase === "done" && permission !== "denied"}
    <p class="small muted" role="status">No reply. Check that the Network portal is on. If your browser blocks discovery, open the GUI directly.</p>
  {:else if permission !== "denied"}
    <p class="small muted">Allow local network access when asked. For multiple goggles, enter each device's name or IP and search.</p>
  {/if}

  {#if permission === "denied"}
    <p class="small warn">Local network access is blocked for this site. Allow it in the browser's site settings, then search again.</p>
  {/if}

  <div class="row small">
    <span>Open GUI directly:</span>
    {#if typed}<a href={`${typed}/gui`} target="_blank" rel="noopener noreferrer">{typed.slice(7)}</a>{/if}
    <a href={`${NETWORK_CANDIDATES[0]}/gui`} target="_blank" rel="noopener noreferrer">Hotspot</a>
    <a href={`${NETWORK_CANDIDATES[1]}/gui`} target="_blank" rel="noopener noreferrer">tinkerglass.local</a>
    {#if remembered.length}<button class="link" onclick={() => saveRemembered([])}>Forget saved addresses</button>{/if}
  </div>
  </div>
</section>

<style>
  .net { scroll-margin-top: 100px; min-width: 0; }
  .net:has(.chosen) .host { display: none; }
  .net.embedded { box-shadow: none; border-radius: 0; }
  .net.embedded .ph { padding: 0 0 7px; border-bottom: 0; min-height: 0; }
  .net.embedded .pb { padding: 0; }
  .ph h2 { gap: 7px; }
  .net.embedded .ph h2 { font-size: 15px; }
  .body { display: grid; gap: 8px; }
  .found { display: grid; gap: 0; border-top: 1px solid var(--line); }
  .item { gap: 8px; padding: 6px 8px; border-bottom: 1px solid var(--line); }
  .gname { display: inline-flex; gap: 6px; align-items: center; font-weight: 600; color: var(--tx1); }
  .item .mono { margin-right: auto; overflow-wrap: anywhere; }
  .host { gap: 6px; flex-wrap: nowrap; }
  .host input { flex: 1; min-width: 0; min-height: 36px; padding: 6px 9px; font-size: 13px; }
  .host button { min-height: 36px; padding: 6px 11px; font-size: 13px; }
  .warn { color: var(--warn); }
  .saved { display: inline-flex; align-items: center; gap: 2px; }
  .spin { display: inline-flex; animation: spin 1.1s linear infinite; }
  @keyframes spin { to { transform: rotate(360deg); } }
  @media (pointer: coarse), (max-width: 600px) {
    .host input, .host button { min-height: 44px; font-size: 16px; }
    .item a:not(.btn), .net .row.small a { display: inline-flex; align-items: center; min-height: 44px; padding-inline: 6px; }
  }
  @media (max-width: 600px) {
    .item .btn { width: 100%; }
    .host { flex-wrap: wrap; }
    .host button { width: 100%; }
  }
</style>
