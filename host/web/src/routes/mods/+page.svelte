<script lang="ts">
  import { onMount } from "svelte";
  import { resolve } from "$app/paths";
  import { app, localModIds, localMods } from "#web/app.svelte.ts";
  import ModCatalog from "#web/components/ModCatalog.svelte";
  import DiscoverBuilds from "#web/components/DiscoverBuilds.svelte";
  import { stackLocalMods } from "#web/stack-install.ts";
  import { isExperimental } from "#core/mod/manifest.ts";
  import { IS_STACK } from "#web/stack.ts";
  import { connection } from "#web/connection.svelte.ts";
  import { loadPreferences, sourceList } from "#web/github-feed.ts";
  import { shortName } from "#web/osd.ts";
  import facts from "virtual:tg-facts";
  let sources = $state(0);
  onMount(() => { sources = sourceList(loadPreferences()).length; });
  const live = $derived(connection.connected && !app.lost);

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
  <div class="pagehead">
    <div class="t"><h1>Get mods</h1>
      <p class="sub"><span>Site mods, releases and anyone's PR builds.</span><span class="m">Try runs from RAM until reboot; Install replaces the persistent version</span></p></div>
    <div class="acts">{#if live}<a class="btn" href={resolve("/app")}>Open {shortName(app.pairName || "goggles")}</a>{:else}<a class="btn primary" href={resolve("/connect")}>Connect goggles</a>{/if}</div>
  </div>
  <section class="plate" aria-label="Sources and target">
    <div class="ro"><span>this site</span><b>{facts.mods.filter((m) => !m.core).length}</b><i>mods in the bundle</i></div>
    <div class="ro"><span>GitHub sources</span><b>{sources}</b><i>saved in this browser</i></div>
    <div class="ro" class:ok={live}><span>target</span><b>{live ? shortName(app.pairName || "goggles") : "none"}</b><i>{live ? `${app.status?.version ?? ""}, USB` : "connect to try or install"}</i></div>
    <div class="ro"><span>firmware</span><b>{live ? app.fw?.version ?? "--" : "--"}</b><i>{live ? (app.fw?.status === "supported" ? "supported" : "untested") : "checked on connect"}</i></div>
  </section>
  {#if localError}<div><p role="alert">Local mod details: {localError}</p><button onclick={loadLocalMods}>Retry</button></div>{/if}
  <DiscoverBuilds hasLocal={!!locals.length}>
    {#snippet children(query, channel)}
      <ModCatalog {locals} {query} {channel} stackInstall={IS_STACK} browseAllWhenDisconnected />
    {/snippet}
  </DiscoverBuilds>
</section>

<style>
  .page {
    padding-block: 20px 40px;
    gap: 16px;
  }
  .plate { margin-bottom: 0; }
</style>
