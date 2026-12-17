<script lang="ts">
  import "../app.css";
  import { onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { page } from "$app/state";
  import { app } from "#web/app.svelte.ts";
  import Icon from "#web/components/Icon.svelte";
  import UpdateNotice from "#web/components/UpdateNotice.svelte";
  import { connection } from "#web/connection.svelte.ts";
  import { firmwareWarning } from "#web/firmware.ts";
  import { knownPairs, modules, shortName, type KnownPair } from "#web/osd.ts";
  import { COLORS } from "#web/pwa.ts";
  import { BUNDLE_SHA256, DISCORD_URL, IS_DEV, PREVIEW_PR, PREVIEW_TITLE, PREVIEW_URL, REPO_URL, SITE_URL, SOURCE, SOURCE_URL, VERSION } from "#web/site.ts";
  import { IS_STACK, STACK_SHA } from "#web/stack.ts";
  import { updates } from "#web/update.svelte.ts";
  import facts from "virtual:tg-facts";
  let { children } = $props();

  let pairs = $state<KnownPair[]>([]);
  onMount(() => {
    updates.idle = () => !app.dev && !app.busy;   // nothing connected, nothing running: a switch costs nothing
    void updates.start();
    pairs = knownPairs();
  });
  $effect(() => { void app.pairName; void connection.connected; pairs = knownPairs(); });

  // phones: the firmware warning stays on screen, its explanation opens on a tap
  let explain = $state(typeof matchMedia === "undefined" || matchMedia("(min-width: 600px)").matches);
  const fwWarn = $derived(firmwareWarning(connection.fw, connection.connected, connection.enforcing));
  const path = $derived(page.url.pathname);
  const here = (p: string) => (p === "/" ? path === resolve("/") || path === `${resolve("/")}/` : path.includes(p)) ? "page" : undefined;
  const live = $derived(connection.connected && !app.lost);
  const health = $derived(modules(app.status));
  const activeName = $derived(live ? app.pairName : "");
  const shown = $derived(activeName && !pairs.some((p) => p.name === activeName)
    ? [{ name: activeName, usb: true, host: null, version: app.status?.version ?? "" }, ...pairs] : pairs);
  const sub = (p: KnownPair) => p.name === activeName
    ? `${app.link || app.dev ? "USB" : "net"}, ${app.running ? "healthy" : app.status?.installed ? "stopped" : "no mods"}`
    : p.usb ? "USB" : "Wi-Fi";
  const nav: { href: "/" | "/connect" | "/app" | "/foxhunt" | "/mods" | "/about"; label: string; match: string; hide?: boolean }[] = [
    { href: "/", label: "Build", match: "/" },
    { href: "/connect", label: "Connect", match: "/connect" },
    { href: "/app", label: "Goggles", match: "/app" },
    { href: "/foxhunt", label: "Fox Hunt", match: "/foxhunt", hide: !IS_STACK },
    { href: "/mods", label: "Get mods", match: "/mods" },
    { href: "/about", label: "About", match: "/about" },
  ];
</script>

<svelte:head>
  <title>tinkerglass</title>
  <meta name="theme-color" content={SOURCE === "preview" && !IS_STACK ? COLORS.warnSoft : "#070a07"} />
</svelte:head>

<a class="skip" href="#main">Skip to content</a>

<div class="banners">
  {#if SOURCE === "preview" && !IS_STACK}
    <div class="preview" role="alert">
      <div class="wrap">
        <div class="pv-top"><Icon name="alert" size={16} /><span class="pv-head">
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
  {#if fwWarn}
    <div class="fw" role="alert" data-testid="fw-warning">
      <details class="wrap fw-in" bind:open={explain}>
        <summary><Icon name="alert" size={20} /><strong>{fwWarn.title}: mods may not work</strong><span class="why">Why?</span></summary>
        <span>{fwWarn.body}</span>
      </details>
    </div>
  {/if}
</div>

<header class="top">
  <a class="brand" href={resolve("/")}>
    <svg viewBox="0 0 26 16" width="26" height="16" aria-hidden="true"><circle cx="7.5" cy="8" r="5.5" /><circle cx="18.5" cy="8" r="5.5" opacity="0.5" /><circle cx="7.5" cy="8" r="1.8" fill="currentColor" stroke="none" /></svg>
    <span>TinkerGlass</span>
    {#if IS_STACK}<small>popi build</small>{:else if SOURCE === "preview"}<small>preview</small>{/if}
  </a>
  <nav aria-label="Pages">
    {#each nav.filter((n) => !n.hide) as n (n.href)}
      <a href={resolve(n.href)} aria-current={here(n.match)}>{n.label}</a>
    {/each}
  </nav>
  <div class="pairs" role="group" aria-label="Goggles">
    {#each shown.slice(0, 3) as p (p.name)}
      <a class="pair" href={resolve(p.name === activeName ? "/app" : "/connect")} aria-current={p.name === activeName ? "true" : undefined}
        title={p.name === activeName ? `${p.name}: open its dashboard` : `${p.name}: connect`}>
        <Icon name={p.usb ? "usb" : "wifi"} size={15} />
        <b>{shortName(p.name)}</b>
        <small>{sub(p)}</small>
      </a>
    {/each}
    {#if live && !activeName}
      <a class="pair" href={resolve("/app")} aria-current="true"><Icon name="usb" size={15} /><b>goggles</b><small>connected</small></a>
    {/if}
    <a class="pair add" href={resolve("/connect")} title="Connect goggles" aria-label="Connect goggles"><Icon name="plus" size={15} />{#if !shown.length && !live}<span>Connect</span>{/if}</a>
  </div>
</header>

<div class="strip" role="status" aria-label="Build and goggles">
  <span>build <b>{facts.version ?? VERSION}</b></span>
  {#if facts.built}<span class="hide-m">built <b>{facts.built.slice(5, 16).replace("T", " ")}</b> UTC</span>{/if}
  {#if facts.sdk}<span class="hide-m">SDK <b>{facts.sdk}</b></span>{/if}
  {#if BUNDLE_SHA256}<span class="hide-m">bundle <b>{BUNDLE_SHA256.slice(0, 8)}</b></span>{/if}
  {#if IS_STACK}
    <span class="warn" title="Open pull requests merged onto main, not a release. Unreviewed, and only partly validated on hardware: use it at your own risk. Try runs it until the goggles restart.">stack build, unreviewed</span>
    {#if STACK_SHA && SOURCE_URL}
      <span data-testid="stack-commit">
        <a href="{SOURCE_URL}/commit/{STACK_SHA}" target="_blank" rel="noopener" title="The stack commit this page was built from"><b>{STACK_SHA.slice(0, 7)}</b></a>
        <a href="{SOURCE_URL}/releases/tag/stack-latest" target="_blank" rel="noopener" title="Latest stack release and its contents">release</a>
      </span>
    {/if}
  {/if}
  {#if live}
    <span class="pairstate"><i class={app.running ? "ok" : "warn"}></i>{shortName(app.pairName || "goggles")}
      <b>{app.status?.version ?? ""}</b>{#if health} {health.loaded}/{health.expected}{/if}{app.status?.ram ? ", until reboot" : ""}</span>
  {:else}
    <span class="pairstate"><i></i>no goggles connected</span>
  {/if}
  <span class="r">
    {#if IS_STACK}
      <label class="switch dev" data-testid="dev-switch" title="On: the alpha mods (Network, Screen Cast, Analog FPV) are listed, and the app gets a terminal and the remote screen">
        <input type="checkbox" role="switch" checked={app.devMode} onchange={(e) => app.setDevMode(e.currentTarget.checked)} />
        <span>developer</span>
      </label>
    {/if}
  </span>
</div>

<main id="main">{@render children()}</main>

<footer class="foot">
  <div class="links">
    <a href={resolve("/about")}>About, credits and licenses</a>
    {#if SOURCE_URL}<a href={SOURCE_URL}>Source: {SOURCE_URL.replace("https://github.com/", "")}</a>{/if}
    <a href={REPO_URL}>Upstream: tinkerglass-org/tinkerglass</a>
    <a href={SITE_URL}>Stable site: tinkerglass.org</a>
    <a href="{REPO_URL}/issues">Issues</a>
    <a href={DISCORD_URL}>Discord</a>
    <button class="link" onclick={() => goto(resolve("/connect"))}>Connect goggles</button>
  </div>
  <!-- toolya's attribution must stay in the footer (its AGPL section 7(b) term, see NOTICE) -->
  <p class="fine">
    tinkerglass {VERSION} is <a href="{REPO_URL}/blob/main/LICENSE">free software</a>, based on
    toolya - <a href="https://toolya.dev">https://toolya.dev</a> and <a href="https://github.com/grom-labs/natartos">natartos</a>,
    not affiliated with, authorized, or endorsed by DJI. No tracking, no CDN, no web fonts.
  </p>
</footer>

<UpdateNotice />

<style>
  .skip { position: absolute; left: -999px; top: 8px; z-index: 20; background: var(--acc); color: var(--accent-ink); padding: 6px 10px; }
  .skip:focus { left: 8px; }
  .banners { position: sticky; top: 0; z-index: 10; }
  .preview { background: var(--warn-soft); color: var(--tx1); font-size: var(--f-m); padding-block: 6px; border-bottom: 2px solid var(--warn); }
  .preview a { color: inherit; }
  .preview .pv-top { display: flex; gap: 8px; align-items: center; }
  .preview .pv-top :global(svg) { color: var(--warn); flex: none; }
  .preview .pv-head { display: flex; flex-direction: column; min-width: 0; }
  .preview .pv-title { color: var(--tx3); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .preview .pv-body { display: block; padding-left: 24px; color: var(--tx2); }
  .fw { background: var(--warn-soft); border-bottom: 2px solid var(--warn); color: var(--tx1); padding-block: 8px; }
  .fw summary { display: flex; gap: 10px; align-items: center; font-weight: inherit; list-style: none; }
  .fw summary::-webkit-details-marker { display: none; }
  .fw summary :global(svg) { flex: none; color: var(--warn); }
  .fw .why { margin-left: auto; font-size: var(--f-s); text-decoration: underline; }
  .fw details[open] .why { display: none; }
  .fw span { display: block; font-size: var(--f-m); max-width: 90ch; padding: 4px 0 2px 30px; color: var(--tx2); }

  .top { position: sticky; top: 0; z-index: 9; background: var(--sunk); border-bottom: 1px solid var(--line); display: flex; align-items: stretch; gap: 20px; padding: 0 20px; min-height: 52px; }
  .brand { display: flex; align-items: center; gap: 8px; color: var(--tx1); text-decoration: none; font-weight: 700; font-size: 1.05rem; white-space: nowrap; font-stretch: condensed; }
  .brand small { font: 400 var(--f-s) var(--f-mono); color: var(--tx3); }
  .brand svg { fill: none; stroke: var(--acc); stroke-width: 1.8; color: var(--acc); }
  nav { display: flex; gap: 2px; align-items: stretch; overflow-x: auto; scrollbar-width: none; }
  nav a { display: flex; align-items: center; padding: 0 11px; color: var(--tx3); text-decoration: none; white-space: nowrap; border-bottom: 2px solid transparent; font-weight: 600; }
  nav a:hover { color: var(--tx1); }
  nav a[aria-current="page"] { color: var(--tx1); border-bottom-color: var(--acc); }
  .pairs { margin-left: auto; display: flex; gap: 6px; align-items: center; min-width: 0; overflow-x: auto; scrollbar-width: none; }
  .pair { flex: none; }
  .brand { flex: none; }
  .pair { display: grid; grid-template-columns: auto auto; column-gap: 7px; align-items: center; padding: 3px 10px; border: 1px solid var(--line2); border-radius: var(--r);
    background: var(--s1); color: var(--tx2); text-decoration: none; font: 600 var(--f-s) var(--f-ui); line-height: 1.2; min-height: 36px; }
  .pair:hover { border-color: var(--tx4); }
  .pair b { color: var(--tx1); font: 700 var(--f-s) var(--f-mono); }
  .pair small { grid-column: 2; font: 400 var(--f-xs) var(--f-mono); color: var(--tx3); }
  .pair :global(svg) { grid-row: span 2; }
  .pair[aria-current="true"] { border-color: var(--acc); background: var(--acc-wash); }
  .pair.add { grid-template-columns: auto auto; color: var(--tx3); border-style: dashed; gap: 6px; }
  .pair.add :global(svg) { grid-row: auto; }

  .strip { display: flex; overflow-x: auto; scrollbar-width: none; background: var(--sunk); border-bottom: 1px solid var(--line);
    font: 400 var(--f-xs)/1.4 var(--f-mono); color: var(--tx3); white-space: nowrap; align-items: stretch; }
  .strip > span { padding: 5px 12px; border-right: 1px solid var(--line); display: flex; align-items: center; gap: 6px; }
  .strip b { color: var(--tx1); font-weight: 500; }
  .strip a { color: var(--tx2); }
  .strip .warn { color: var(--warn); }
  .strip .r { margin-left: auto; border-left: 1px solid var(--line); border-right: 0; }
  .pairstate i { width: 7px; height: 7px; border-radius: 50%; box-shadow: inset 0 0 0 1.5px var(--tx4); }
  .pairstate i.ok { background: var(--ok); box-shadow: none; }
  .pairstate i.warn { box-shadow: inset 0 0 0 2px var(--warn); }
  .dev { gap: 6px; min-height: 0; }

  main { min-height: 62vh; padding-bottom: 40px; }
  .foot { border-top: 1px solid var(--line); background: var(--sunk); padding: 14px 20px; display: grid; gap: 8px; font-size: var(--f-s); color: var(--tx4); }
  .links { display: flex; flex-wrap: wrap; gap: 6px 22px; }
  .foot a, .foot .link { color: var(--tx3); font-weight: 400; }
  .fine { font: 400 var(--f-xs)/1.5 var(--f-mono); color: var(--tx4); max-width: 110ch; }
  .fine a { color: var(--tx3); }
  @media (max-width: 1180px) { .pair small { display: none; } }
  @media (max-width: 760px) {
    .top { flex-wrap: wrap; padding: 6px 12px 0; gap: 6px 12px; }
    nav { order: 3; width: calc(100% + 16px); margin: 0 -8px; }
    nav a { padding: 10px 9px; }
    .pair { padding: 3px 8px; min-height: 40px; }
    .brand small { display: none; }
  }
  @media (pointer: coarse) { .pair { min-height: 44px; } }
</style>
