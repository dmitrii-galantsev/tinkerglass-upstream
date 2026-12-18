<script lang="ts">
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import Connect from "#web/components/Connect.svelte";

  // a connect started here continues on the goggles' page once the goggles answer
  let started = false;
  $effect(() => {
    if (app.screen === "connecting") started = true;
    else if (started && app.screen !== "start") { started = false; void goto(resolve("/app")); }
  });
</script>

<svelte:head><title>tinkerglass: connect</title></svelte:head>

<div class="wrap page">
  <Connect />
</div>

<style>
  .page { padding-block: 16px 28px; }
</style>
