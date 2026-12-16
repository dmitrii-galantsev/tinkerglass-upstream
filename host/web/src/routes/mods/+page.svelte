<script lang="ts">
  import { onMount } from "svelte";
  import { resolve } from "$app/paths";
  import { app, localModIds, localMods } from "#web/app.svelte.ts";
  import ModCatalog from "#web/components/ModCatalog.svelte";
  import StackModCatalog from "#web/components/StackModCatalog.svelte";
  import { IS_STACK } from "#web/stack.ts";

  const found = import.meta.glob("../../../../../mods/*/mod.json", { eager: true, import: "default" });

  let localError = $state("");
  const locals = $derived(
    localMods.map(({ id, directory }) => ({
      id,
      directory,
      manifest: app.bundle?.meta.mods.find((mod) => mod.manifest.id === id)
        ?.manifest,
    })),
  );

  async function loadLocalMods() {
    localError = "";
    try {
      await app.loadBundle();
    } catch (e) {
      localError = e instanceof Error ? e.message : String(e);
    }
  }
  onMount(() => {
    if (localModIds.length) void loadLocalMods();
  });
</script>

<svelte:head><title>tinkerglass — mods</title></svelte:head>

<section class="wrap stack page">
  <h1>Mods</h1>
  {#if IS_STACK}
    <p class="muted">Every mod is built from this project's source and installed from the app. The display and menu services are part of every install.</p>
    <StackModCatalog {found} />
    <div><a class="btn primary" href={resolve("/app")}>Install from the app</a></div>
  {:else}
    {#if localError}<div>
        <p role="alert">Local mod details: {localError}</p>
        <button onclick={loadLocalMods}>Retry</button>
      </div>{/if}
    <ModCatalog {locals} browseAllWhenDisconnected />
  {/if}
</section>

<style>
  .page {
    padding-block: 32px 40px;
  }
</style>
