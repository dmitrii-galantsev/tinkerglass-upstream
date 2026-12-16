<script lang="ts">
  import { onMount } from "svelte";
  import { resolve } from "$app/paths";
  import { app, localModIds, localMods } from "#web/app.svelte.ts";
  import ModCatalog from "#web/components/ModCatalog.svelte";
  import DiscoverBuilds from "#web/components/DiscoverBuilds.svelte";
  import { stackLocalMods } from "#web/stack-install.ts";
  import { isExperimental } from "#core/mod/manifest.ts";
  import { IS_STACK } from "#web/stack.ts";

  let localError = $state("");
  const locals = $derived(
    IS_STACK ? stackLocalMods(app.bundle).filter(m => app.devMode || !isExperimental(m.manifest)) : localMods.map(({ id, directory }) => ({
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
    if (IS_STACK || localModIds.length) void loadLocalMods();
  });
</script>

<svelte:head><title>tinkerglass: mods</title></svelte:head>

<section class="wrap stack page">
  <h1>Mods</h1>
  <div class="row between"><p class="muted">Connect over USB to check compatibility and try mods until restart.</p>
    <a class="btn primary" href={resolve("/app")}>Open app</a></div>
  {#if localError}<div><p role="alert">Local mod details: {localError}</p><button onclick={loadLocalMods}>Retry</button></div>{/if}
  <DiscoverBuilds hasLocal={!!locals.length}>
    {#snippet children(query, channel)}
      <ModCatalog {locals} {query} {channel} stackInstall={IS_STACK} browseAllWhenDisconnected />
    {/snippet}
  </DiscoverBuilds>
</section>

<style>
  .page {
    padding-block: 32px 40px;
  }
</style>
