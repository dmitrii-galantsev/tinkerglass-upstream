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

<div class="wrap page">
  {#if live}
    {#key live.id}
      <GogglesLive saved={live.saved} found={live.found} close={() => (live = null)} />
    {/key}
  {/if}
  <Connect onremote={(t) => (live = { id: ++seq, ...t })} />
</div>

<style>
  .page { padding-block: 16px 28px; display: grid; gap: 14px; }
</style>
