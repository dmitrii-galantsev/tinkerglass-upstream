<script lang="ts">
  import { resolve } from "$app/paths";
  import ModCatalog from "#web/components/ModCatalog.svelte";
  import StackModCatalog from "#web/components/StackModCatalog.svelte";
  import { IS_STACK } from "#web/stack.ts";

  const found = import.meta.glob("../../../../../mods/*/mod.json", { eager: true, import: "default" });
</script>

<svelte:head><title>tinkerglass — mods</title></svelte:head>

<section class="wrap stack page">
  <h1>Mods</h1>
  {#if !IS_STACK}<p class="muted">Every mod is built from this project's source and installed from the app. The display and menu services are part of every install.</p>{/if}
  {#if IS_STACK}<StackModCatalog {found} />{:else}<ModCatalog {found} />{/if}
  <div><a class="btn primary" href={resolve("/app")}>Install from the app</a></div>
</section>

<style>
  .page { padding-block: 32px 40px; }
</style>
