<script lang="ts">
  import { resolve } from "$app/paths";
  import { onMount } from "svelte";
  import { app, localModIds, localMods } from "#web/app.svelte.ts";
  import ModCatalog from "#web/components/ModCatalog.svelte";

  let localError = $state("");
  const locals = $derived(localMods.map(({ id, directory }) => ({
    id, directory, manifest: app.bundle?.meta.mods.find((mod) => mod.manifest.id === id)?.manifest,
  })));

  async function loadLocalMods() {
    localError = "";
    try { await app.loadBundle(); }
    catch (e) { localError = e instanceof Error ? e.message : String(e); }
  }
  onMount(() => { if (localModIds.length) void loadLocalMods(); });
</script>

<svelte:head><title>tinkerglass — mods</title></svelte:head>

<section class="wrap stack page">
  <h1>Mods</h1>
  <p class="muted">{localModIds.length ? "Browse local checkouts and remote mods." : "Mods live in separate repositories."} The display and menu services are part of every install.</p>
  <div><a class="btn primary" href={resolve("/app")}>Install from the app</a></div>
  <h2>Known mods</h2>
  {#if localError}<div><p role="alert">Local mod details: {localError}</p><button onclick={loadLocalMods}>Retry</button></div>{/if}
  <ModCatalog {locals} />
</section>

<style>
  .page { padding-block: 32px 40px; }
</style>
