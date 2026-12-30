<script lang="ts">
  import { onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import Connect from "#web/components/Connect.svelte";
  import GogglesLive from "#web/components/GogglesLive.svelte";
  import type { NetworkGoggles } from "#web/network-discovery.ts";
  import { readRemembered, type RememberedGoggles } from "#web/remembered.ts";

  // a connect started here continues on the goggles' page once the goggles answer
  let started = false;
  $effect(() => {
    if (app.screen === "connecting") started = true;
    else if (started && app.screen !== "start") { started = false; void goto(resolve("/app")); }
  });

  // goggles on the Wi-Fi network, shown on this page: the one this browser was signed in to last
  // reconnects by itself with its remembered token, the others ask for the PIN once
  let live = $state<{ id: number; found?: NetworkGoggles; saved?: RememberedGoggles } | null>(null);
  let seq = 0;
  const hosted = typeof location !== "undefined" && location.origin === "https://tg.popi.tech";
  onMount(() => {
    const last = hosted ? readRemembered()[0] : undefined;
    if (last) live = { id: ++seq, saved: last };
  });
</script>

<svelte:head><title>tinkerglass: connect</title></svelte:head>

<div class="wrap page readable" class:wide={!!live}>
  {#if live}
    {#key live.id}
      <GogglesLive saved={live.saved} found={live.found} close={() => (live = null)} />
    {/key}
  {/if}
  <Connect menu onremote={(t) => (live = { id: ++seq, ...t })} />
</div>

<style>
  .page { padding-block: 16px 28px; display: grid; gap: 14px; --ph: max(220px, calc(100dvh / var(--z) - 300px)); }
  /* with goggles live the page opens up to the picture's size and the screen's height */
  .page.wide { max-width: max(1080px, calc(var(--ph) * 16 / 9 + 430px)); }
  @media (orientation: landscape) and (max-height: 520px) {
    .page { --ph: max(200px, calc(100dvh / var(--z) - 96px - env(safe-area-inset-top, 0px) - env(safe-area-inset-bottom, 0px))); padding-block: 6px 20px; gap: 8px; }
    .page.wide { max-width: none; }
  }
</style>
