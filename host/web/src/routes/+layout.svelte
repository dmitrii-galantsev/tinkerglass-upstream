<script lang="ts">
  import "../app.css";
  import { onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { page } from "$app/state";
  import { app } from "#web/app.svelte.ts";
  import DeviceDialog from "#web/components/DeviceDialog.svelte";
  import FirmwareDialog from "#web/components/FirmwareDialog.svelte";
  import RiskDialog from "#web/components/RiskDialog.svelte";
  import Icon from "#web/components/Icon.svelte";
  import Toasts from "#web/components/Toasts.svelte";
  import UpdateNotice from "#web/components/UpdateNotice.svelte";
  import { connection } from "#web/connection.svelte.ts";
  import { firmwareWarning } from "#web/firmware.ts";
  import { knownPairs, modules, shortName, type KnownPair } from "#web/osd.ts";
  import { COLORS, DARK } from "#web/pwa.ts";
  import { BUNDLE_SHA256, DISCORD_URL, IS_DEV, PREVIEW_PR, PREVIEW_TITLE, PREVIEW_URL, REPO_URL, SITE_URL, SOURCE, SOURCE_URL, VERSION } from "#web/site.ts";
  import { nextThemeMode, themeColorFor, themeLabel } from "#web/theme.ts";
  import { theme } from "#web/theme.svelte.ts";
  import { IS_STACK, STACK_SHA } from "#web/stack.ts";
  import { updates } from "#web/update.svelte.ts";
  import firmware from "../../../../contract/firmware.json";
  import facts from "virtual:tg-facts";
  let { children } = $props();

  let pairs = $state<KnownPair[]>([]);
  onMount(() => {
    const stopTheme = theme.start();
    updates.idle = () => !app.g && !app.busy;   // nothing connected, nothing running: a switch costs nothing
    updates.busy = () => !!app.busy;
    void updates.start();
    pairs = knownPairs();
    return stopTheme;
  });
  // closing the tab mid-operation (install, apply, restart) leaves the goggles half-changed: the
  // browser's own "leave site?" box. Attached only while busy, a handler costs the page its bfcache.
  // Connecting changes nothing worth keeping, and a reload is the way out when it hangs.
  const LEAVABLE = ["Connecting", "Reconnecting"];
  $effect(() => {
    if (!app.busy || LEAVABLE.includes(app.busy)) return;
    const guard = (e: BeforeUnloadEvent) => { e.preventDefault(); e.returnValue = ""; };   // returnValue: older browsers
    addEventListener("beforeunload", guard);
    return () => removeEventListener("beforeunload", guard);
  });
  $effect(() => { void app.pairName; void connection.connected; pairs = knownPairs(); });

  // phones: the firmware warning stays on screen, its explanation opens on a tap
  const roomy = typeof matchMedia === "undefined" || matchMedia("(min-width: 600px) and (min-height: 521px)").matches;
  let explain = $state(roomy);
  let fwNoticeOpen = $state(roomy);
  const fwWarn = $derived(firmwareWarning(connection.fw, connection.connected));
  const path = $derived(page.url.pathname);
  // the screen pages hide the header on a phone on its side: the picture gets the height, an icon button holds the menu
  const screenPage = $derived(/\/(connect|screen)\/?$/.test(path));
  const here = (p: string) => (p === "/" ? path === resolve("/") || path === `${resolve("/")}/` : path.includes(p)) ? "page" : undefined;
  const live = $derived(connection.connected && !app.lost);
  const health = $derived(modules(app.status));
  const activeName = $derived(live ? app.pairName : "");
  const shown = $derived(activeName && !pairs.some((p) => p.name === activeName)
    ? [{ name: activeName, usb: true, host: null, version: app.status?.version ?? "" }, ...pairs] : pairs);
  const sub = (p: KnownPair) => p.name === activeName
    ? `${app.link || app.dev ? "USB" : "net"}, ${app.running ? "healthy" : app.status?.installed ? "stopped" : "no mods"}`
    : p.usb ? "USB" : "Wi-Fi";
  const nav: { href: "/" | "/connect" | "/mods" | "/screen" | "/about"; label: string; match: string; cls?: string }[] = [
    { href: "/", label: "Install", match: "/", cls: "hide-sm" },
    { href: "/connect", label: "Connect", match: "/connect" },
    { href: "/mods", label: "Mods", match: "/mods" },
    { href: "/screen", label: "Screen", match: "/screen" },
    { href: "/about", label: "About", match: "/about", cls: "hide-xs" },
  ];
</script>

<svelte:head>
  <title>tinkerglass</title>
  <!-- browser and installed-app title bar: the page background (app.css --bg; previews: --warn-soft) -->
  {#if theme.mode === "system"}
    <meta name="theme-color" media="(prefers-color-scheme: light)" content={SOURCE === "preview" && !IS_STACK ? COLORS.warnSoft : COLORS.bg} />
    <meta name="theme-color" media="(prefers-color-scheme: dark)" content={SOURCE === "preview" && !IS_STACK ? DARK.warnSoft : DARK.bg} />
  {:else}
    <meta name="theme-color" content={themeColorFor(theme.mode, SOURCE === "preview" && !IS_STACK)} />
  {/if}
</svelte:head>

<a class="skip" href="#main">Skip to content</a>

<div class="banners">
  {#if SOURCE === "preview" && !IS_STACK}
    <div class="preview" role="alert">
      <div class="wrap">
        <div class="pv-top"><Icon name="alert" size={18} /><span class="pv-head">
          {#if IS_DEV}
            <strong>Development build: latest main branch, not a release.</strong>
          {:else}
            <strong>Unchecked code: a preview of
              {#if PREVIEW_URL}<a href={PREVIEW_URL} target="_blank" rel="noopener">pull request #{PREVIEW_PR}</a>{:else}a pull request{PREVIEW_PR ? ` (#${PREVIEW_PR})` : ""}{/if}.</strong>
            {#if PREVIEW_TITLE}<span class="pv-title" title={PREVIEW_TITLE}>{PREVIEW_TITLE}</span>{/if}
          {/if}
        </span></div>
        {#if IS_DEV}
          <span class="pv-body">This build may be unstable; use <a href={SITE_URL}>tinkerglass.org</a> for normal use. "Try" runs it until the goggles restart.</span>
        {:else}
          <span class="pv-body">Nobody has reviewed it yet. Use it only if you trust the change. "Try" runs it until the goggles restart.</span>
        {/if}
      </div>
    </div>
  {/if}
  <!-- Temporary notice until firmware 01.00.1700 is supported; remove once verified. -->
  <div class="fw-advisory" class:screenpage={screenPage} role="alert" data-testid="fw-1700-warning">
    <details class="wrap fw-advisory-in" bind:open={fwNoticeOpen}>
      <summary><Icon name="alert" size={20} /><strong>Do not update DJI Goggles 3 to firmware 01.00.1700 yet</strong><span class="why">Why?</span></summary>
      <span class="fw-advisory-body">tinkerglass is tested on firmware {firmware.platforms.zv902.latest} only. Firmware 01.00.1700 is not supported yet — stay on {firmware.platforms.zv902.latest} and do not update with DJI Fly or DJI Assistant 2 until support is announced.</span>
    </details>
  </div>
  {#if fwWarn}
    <div class="fw" role="alert" data-testid="fw-warning">
      <details class="wrap fw-in" bind:open={explain}>
        <summary><Icon name="alert" size={24} /><strong>{fwWarn.title}: mods may not work</strong><span class="why">Why?</span></summary>
        <span>{fwWarn.body}</span>
      </details>
    </div>
  {/if}
</div>

<header class="top" class:screenpage={screenPage}>
  <div class="wrap top-in">
    <a class="brand" href={resolve("/")}>
      <!-- the two-lens mark of docs/images/mark.svg, in the theme's colours -->
      <svg viewBox="66 132 380 248" width="46" height="30" aria-hidden="true"><defs><linearGradient id="brand" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="var(--accent)"/><stop offset="1" stop-color="var(--accent-2)"/></linearGradient></defs><circle cx="190" cy="256" r="104" fill="none" stroke="url(#brand)" stroke-width="40"/><circle cx="190" cy="256" r="38" fill="var(--accent)"/><circle cx="322" cy="256" r="104" fill="none" stroke="url(#brand)" stroke-width="40" opacity="0.45"/></svg>
      tinkerglass
      {#if IS_STACK}<small class="tag fork">popi build</small>{:else if SOURCE === "preview"}<small class="tag warn">preview</small>{/if}
    </a>
    <!-- the app is the centrepiece: always in the middle, the same on every page; it is lit
         while you are in it, and a green dot on its corner says the mods run -->
    <a class="app" href={resolve("/app")} aria-current={here("/app/") || here("/app/install/")}>
      <Icon name={connection.connected ? "monitor" : "plug"} size={18} /> App
      {#if live && app.running}<span class="dot live" title="The mods are running"></span><span class="sr">(the mods are running)</span>{/if}
    </a>
    <nav class="row">
      {#each nav as n (n.href)}
        <a class={n.cls} href={resolve(n.href)} aria-current={here(n.match)}>{n.label}</a>
      {/each}
      <button
        type="button"
        class="theme-btn ghost"
        onclick={() => theme.cycle()}
        aria-label={`Theme: ${themeLabel(theme.mode)} (switch to ${themeLabel(nextThemeMode(theme.mode))})`}
        title={`Theme: ${themeLabel(theme.mode)} (switch to ${themeLabel(nextThemeMode(theme.mode))})`}
      >
        <Icon name={theme.mode === "light" ? "sun" : theme.mode === "dark" ? "moon" : "contrast"} size={18} />
      </button>
    </nav>
  </div>
</header>

<div class="buildbar" class:screenpage={screenPage} role="region" aria-label="Build and goggles">
  <div class="wrap buildbar-in">
    <span class="bb-item">build <b>{facts.version ?? VERSION}</b></span>
    {#if facts.built}<span class="bb-item hide-m">built <b>{facts.built.slice(5, 16).replace("T", " ")}</b> UTC</span>{/if}
    {#if facts.sdk}<span class="bb-item hide-m">SDK <b>{facts.sdk}</b></span>{/if}
    {#if BUNDLE_SHA256}<span class="bb-item hide-m">bundle <b>{BUNDLE_SHA256.slice(0, 8)}</b></span>{/if}
    {#if IS_STACK}
      <span class="tag warn" title="Open pull requests merged onto main, not a release. Unreviewed, and only partly validated on hardware: use it at your own risk. Try runs it until the goggles restart.">stack build, unreviewed</span>
      {#if STACK_SHA && SOURCE_URL}
        <span class="bb-item" data-testid="stack-commit">
          <a href="{SOURCE_URL}/commit/{STACK_SHA}" target="_blank" rel="noopener" title="The stack commit this page was built from">commit <b>{STACK_SHA.slice(0, 7)}</b></a>
        </span>
      {/if}
    {/if}
    <span class="bb-pairs" role="group" aria-label="Goggles">
      {#if shown.length || live}
        <span class="bb-label">Goggles</span>
        {#each shown.slice(0, 3) as p (p.name)}
          <a class="pair" class:on={p.name === activeName} href={resolve(p.name === activeName ? "/app" : "/connect")} aria-current={p.name === activeName ? "true" : undefined}
            title={p.name === activeName ? `${p.name}: open its dashboard` : `${p.name}: connect`}>
            <Icon name={p.usb ? "usb" : "wifi"} size={15} />
            <b>{shortName(p.name)}</b>
            <small>{sub(p)}</small>
          </a>
        {/each}
        {#if live && !activeName}
          <a class="pair on" href={resolve("/app")} aria-current="true"><Icon name="usb" size={15} /><b>goggles</b><small>connected</small></a>
        {/if}
      {/if}
      <a class="pair add" href={resolve("/connect")} title="Connect goggles" aria-label="Connect goggles"><Icon name="plus" size={15} />{#if !shown.length && !live}<span>Connect</span>{/if}</a>
    </span>
    {#if live}
      <span class="pairstate"><i class={app.running ? "ok" : "warn"}></i>{shortName(app.pairName || "goggles")}
        <b>{app.status?.version ?? ""}</b>{#if health} {health.loaded}/{health.expected}{/if}{app.status?.ram ? ", until reboot" : ""}</span>
    {/if}
    {#if IS_STACK}
      <label class="switch dev" data-testid="dev-switch" title="On: the alpha mods (Network, Screen Cast, Analog FPV) are listed, and the app gets a terminal and the remote screen">
        <input type="checkbox" role="switch" checked={app.devMode} onchange={(e) => app.setDevMode(e.currentTarget.checked)} />
        <span>developer</span>
      </label>
    {/if}
  </div>
</div>

<main id="main">{@render children()}</main>

<footer>
  <div class="wrap foot">
    <div class="cols">
      <div class="col">
        <h3>tinkerglass</h3>
        <ul>
          <li><a href={resolve("/app")}>App</a></li>
          <li><a href={resolve("/mods")}>Mods</a></li>
          <li><a href={resolve("/connect")}>Connect goggles</a></li>
          <li><a href={resolve("/screen")}>Goggles screen</a></li>
          <li><a href={resolve("/about")}>About, credits and licenses</a></li>
        </ul>
      </div>
      <div class="col">
        <h3>This build</h3>
        <ul>
          <li><a href={resolve("/")}>Install and downloads <span class="muted">· popi build</span></a></li>
          <li><a href={SITE_URL}>tinkerglass.org <span class="muted">· stable site</span></a></li>
          {#if SOURCE_URL}<li><a href={SOURCE_URL}>Source <span class="muted">· {SOURCE_URL.replace("https://github.com/", "")}</span></a></li>{/if}
          <li><a href={REPO_URL}>Upstream <span class="muted">· tinkerglass-org/tinkerglass</span></a></li>
        </ul>
      </div>
      <div class="col">
        <h3>Source</h3>
        <ul>
          <li><a href={REPO_URL}>tinkerglass <span class="muted">· Mods, App, CLI</span></a></li>
          <li><a href="https://github.com/tinkerglass-org/eyepiece-pc">eyepiece-pc <span class="muted">· The PC side of PC Display</span></a></li>
          <li><a href="https://codeberg.org/tinkerglass">Codeberg <span class="muted">· Mirror</span></a></li>
        </ul>
      </div>
      <div class="col">
        <h3>Community</h3>
        <ul>
          <li><a class="ext" href={DISCORD_URL}><Icon name="discord" size={16} /> Discord <span class="muted">· Chat and help</span></a></li>
          <li><a class="ext" href="{REPO_URL}/issues"><Icon name="github" size={16} /> Issues <span class="muted">· Report a problem</span></a></li>
        </ul>
      </div>
    </div>
    <!-- toolya's attribution must stay in the footer (its AGPL section 7(b) term, see NOTICE) -->
    <p class="fine muted">
      <span>
        {#if IS_STACK}
          This is the <strong>popi build</strong> of tinkerglass, a separate build from
          <a class="plain" href={SITE_URL}>tinkerglass.org</a>: upstream's mods plus unreviewed work, not the official site.
          Use <a class="plain" href={SITE_URL}>tinkerglass.org</a> for the stable release.
        {/if}
        tinkerglass {VERSION} is <a class="plain" href="{REPO_URL}/blob/main/LICENSE">free software</a>, based on
        toolya - <a class="plain" href="https://toolya.dev">https://toolya.dev</a> and <a class="plain" href="https://github.com/grom-labs/natartos">natartos</a>,
        not affiliated with, authorized, or endorsed by DJI. No tracking.
      </span>
    </p>
  </div>
</footer>

{#if app.riskQuestion}<RiskDialog />{/if}
{#if app.deviceQuestion}<DeviceDialog />{/if}
{#if app.fwQuestion}<FirmwareDialog />{/if}
<Toasts />
<UpdateNotice />

<style>
  .skip { position: absolute; left: -999px; top: 8px; z-index: 20; background: var(--accent); color: var(--accent-ink); padding: 8px 12px; border-radius: 8px; }
  .skip:focus { left: 8px; }
  /* stay on screen while scrolling, on every page */
  .banners { position: sticky; top: 0; z-index: 10; }
  .preview { background: var(--warn-soft); color: var(--ink); font-size: 15px; padding-block: 8px; border-bottom: 3px solid var(--warn); }
  .preview a { color: inherit; text-decoration: underline; }
  .preview .pv-top { padding-block: 4px; display: flex; gap: 8px; align-items: center; color: var(--ink); }
  .preview .pv-top :global(svg) { color: var(--warn); flex: none; }
  .preview span { display: block; padding-bottom: 4px; }
  .preview .pv-body { padding-left: 26px; }
  .preview .pv-head { display: flex; flex-direction: column; min-width: 0; padding-bottom: 0; }
  .preview .pv-title { padding-bottom: 0; font-size: 0.93em; color: var(--muted); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .fw { background: var(--warn); color: var(--surface); padding-block: 12px; box-shadow: 0 4px 14px rgb(0 0 0 / 0.15); }
  .fw summary { display: flex; gap: 12px; align-items: center; font-weight: inherit; list-style: none; }
  .fw summary::-webkit-details-marker { display: none; }
  .fw summary :global(svg) { flex: none; }
  .fw .why { margin-left: auto; padding: 0 0 0 8px; font-size: 13.5px; text-decoration: underline; }
  .fw details[open] .why { display: none; }
  .fw strong { font-size: 16.5px; }
  .fw span { display: block; font-size: 14px; max-width: 90ch; padding: 4px 0 2px 36px; }
  .fw-advisory { background: var(--bad-soft); color: var(--ink); font-size: 14.5px; padding-block: 10px; border-bottom: 3px solid var(--bad); }
  .fw-advisory summary { display: flex; gap: 10px; align-items: center; font-weight: inherit; list-style: none; }
  .fw-advisory summary::-webkit-details-marker { display: none; }
  .fw-advisory summary :global(svg) { color: var(--bad); flex: none; }
  .fw-advisory .why { margin-left: auto; padding: 0 0 0 8px; font-size: 13.5px; text-decoration: underline; color: var(--bad); }
  .fw-advisory details[open] .why { display: none; }
  .fw-advisory strong { font-size: 15.5px; }
  .fw-advisory-body { display: block; font-size: 14px; max-width: 90ch; padding: 4px 0 2px 30px; }
  .top { border-bottom: 1px solid var(--line); background: color-mix(in srgb, var(--surface) 82%, transparent); backdrop-filter: blur(10px) saturate(1.4); }
  .top-in { display: grid; grid-template-columns: 1fr auto 1fr; align-items: center; gap: 16px; padding-block: 12px; }
  .brand { display: inline-flex; gap: 10px; align-items: center; font-weight: 760; font-size: 19px; color: var(--ink); text-decoration: none; letter-spacing: -0.02em; justify-self: start; white-space: nowrap; }
  .brand small { font-size: 11.5px; font-weight: 650; letter-spacing: 0.02em; padding: 3px 8px; }
  nav { gap: 4px; justify-self: end; flex-wrap: nowrap; }
  nav a { color: var(--muted); text-decoration: none; font-weight: 600; padding: 8px 12px; border-radius: 8px; transition: background-color 0.15s, color 0.15s; white-space: nowrap; }
  nav a:hover { color: var(--ink); background: var(--accent-soft); }
  nav a[aria-current="page"] { color: var(--accent); background: var(--accent-soft); }
  .theme-btn { width: 38px; height: 38px; min-height: 0; padding: 0; border-radius: 8px; color: var(--muted); }
  .app { position: relative; display: inline-flex; align-items: center; gap: 8px; padding: 10px 26px; border-radius: 999px; font-weight: 720; font-size: 16px; text-decoration: none;
    background: var(--accent) var(--grad); color: var(--accent-ink); box-shadow: inset 0 1px 0 rgb(255 255 255 / 0.2), var(--glow);
    transition: box-shadow 0.2s, transform 0.15s, filter 0.15s; }
  .app:hover { filter: brightness(1.08) saturate(1.1); transform: translateY(-1px); color: var(--accent-ink); }
  .app:active { transform: translateY(0); }
  .app[aria-current="page"] { box-shadow: 0 0 0 3px var(--surface), 0 0 0 5px var(--accent), var(--glow); }
  .app .dot { position: absolute; top: 3px; right: 3px; color: var(--live-dot); width: 10px; height: 10px; outline: 2px solid rgb(255 255 255 / 0.9); }

  /* build facts and the pair switcher: a soft band under the header, in the site's palette */
  .buildbar { border-bottom: 1px solid var(--line); background: color-mix(in srgb, var(--surface-2) 55%, var(--surface)); }
  .buildbar-in { display: flex; flex-wrap: wrap; align-items: center; gap: 6px 14px; padding-block: 7px; font: 400 12.5px/1.4 var(--f-ui); color: var(--muted); }
  .bb-item { display: inline-flex; align-items: baseline; gap: 5px; white-space: nowrap; }
  .bb-item b { color: var(--ink); font-weight: 650; }
  .bb-item a { color: var(--muted); text-decoration: none; }
  .bb-item a:hover { color: var(--accent); }
  .bb-pairs { margin-left: auto; display: inline-flex; flex-wrap: wrap; align-items: center; gap: 5px; min-width: 0; }
  .bb-label { font-weight: 650; color: var(--muted); margin-right: 2px; }
  .pair { display: inline-flex; align-items: center; gap: 6px; padding: 4px 10px; min-height: 28px; border: 1px solid var(--line-strong); border-radius: 999px;
    background: var(--surface); color: var(--muted); text-decoration: none; font: 600 12px/1.2 var(--f-ui); white-space: nowrap; }
  .pair b { color: var(--ink); font-weight: 700; }
  .pair small { color: var(--muted); font-weight: 400; }
  .pair:hover { border-color: var(--accent); color: var(--accent); }
  .pair.on, .pair[aria-current="true"] { border-color: color-mix(in srgb, var(--accent) 55%, var(--line)); background: var(--accent-soft); color: var(--accent); }
  .pair.add { color: var(--muted); border-style: dashed; gap: 4px; padding-inline: 8px; }
  .pair.add:hover { color: var(--accent); border-color: var(--accent); }
  .pairstate { display: inline-flex; align-items: center; gap: 6px; white-space: nowrap; }
  .pairstate b { color: var(--ink); font-weight: 650; }
  .pairstate i { width: 7px; height: 7px; border-radius: 50%; background: var(--muted); }
  .pairstate i.ok { background: var(--ok); }
  .pairstate i.warn { background: transparent; box-shadow: inset 0 0 0 2px var(--warn); }
  .dev { gap: 7px; font-weight: 600; color: var(--muted); margin-left: 2px; }

  main { min-height: calc(62vh / var(--z)); }
  footer { border-top: 1px solid var(--line); margin-top: 56px; background: linear-gradient(180deg, var(--surface-2), var(--bg) 70%); position: relative; }
  footer::before { content: ""; position: absolute; inset: -1px 0 auto; height: 2px; background: var(--grad); opacity: 0.7; }
  .foot { padding-block: 32px 36px; display: grid; gap: 24px; }
  .cols { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(190px, 100%), 1fr)); gap: 24px; }
  .col h3 { font-size: 12px; letter-spacing: 0.1em; text-transform: uppercase; color: var(--muted); font-weight: 650; margin-bottom: 10px; }
  .col ul { list-style: none; margin: 0; padding: 0; display: grid; gap: 6px; }
  .col a { text-decoration: none; font-weight: 580; }
  .col a:hover { text-decoration: underline; }
  .col .muted { font-weight: 400; }
  .col .ext { display: inline-flex; align-items: center; gap: 7px; }
  .fine a.plain { color: inherit; text-decoration: none; }
  .fine a.plain:hover { text-decoration: underline; }
  .fine { width: 100%; max-width: none; font-size: 12.5px; padding-top: 16px; border-top: 1px solid var(--line); }
  .fine > span { display: block; max-width: 90ch; margin-inline: auto; text-align: center; }
  @media (max-width: 600px) {
    .preview { font-size: 14px; padding-block: 4px; }
    .fw { padding-block: 10px; }
    .fw strong { font-size: 15px; }
    .fw span { font-size: 13.5px; }
    .fw summary { min-height: 44px; }
    .fw-advisory { padding-block: 6px; }
    .fw-advisory strong { font-size: 14.5px; }
    .fw-advisory-body { font-size: 13.5px; }
    .fw-advisory summary { min-height: 44px; }
    .top-in { padding-block: 8px; gap: 8px; }
    .brand, nav a, .app { min-height: 44px; display: inline-flex; align-items: center; }
    .brand { font-size: 0; gap: 0; }
    .brand small { font-size: 11.5px; margin-left: 6px; }
    nav a { padding-inline: 10px; }
    .theme-btn { width: 44px; height: 44px; }
    .app { padding-inline: 18px; }
    .buildbar-in { padding-block: 6px; gap: 5px 10px; font-size: 12px; }
    .bb-pairs { margin-left: 0; }
    .pair { min-height: 32px; padding-inline: 8px; }
    .pair small { display: none; }
    .hide-sm { display: none !important; }
  }
  @media (pointer: coarse) {
    .pair { min-height: 44px; }
    .col ul { gap: 0; }
    .col a { display: inline-flex; align-items: center; min-height: 44px; min-width: 44px; }
    nav a, .brand { min-height: 44px; display: inline-flex; align-items: center; }
    .fine a.plain { display: inline-block; padding-block: 12px; margin-block: -12px; }
  }
  @media (pointer: coarse), (max-width: 600px) {
    .col h3, .fine { font-size: 14px; }
    nav a { font-size: 15px; }
  }
  /* a phone on its side has about 360 px of height: the build bar goes, the header slims */
  @media (orientation: landscape) and (max-height: 520px) {
    .top.screenpage, .buildbar.screenpage, .fw-advisory.screenpage { display: none; }
    .preview { padding-block: 2px; font-size: 14px; }
    .preview .pv-body, .preview .pv-title { display: none; }
    main { min-height: 0; }
  }
  @media (max-width: 480px) {
    .brand small { display: none; }
    nav { gap: 0; }
    nav a { padding-inline: 5px; font-size: 14px; }
    .theme-btn { width: 36px; }
    .app { padding-inline: 14px; }
  }
  @media (max-width: 400px) {
    .hide-xs { display: none !important; }
    .top-in { gap: 6px; }
    nav a { padding-inline: 4px; }
    .theme-btn { width: 32px; }
    .app { padding-inline: 10px; gap: 4px; }
  }
  @media (max-width: 350px) {
    .top-in { gap: 6px; }
    nav a { padding-inline: 5px; font-size: 12px; }
    .app { padding-inline: 10px; }
  }
</style>
