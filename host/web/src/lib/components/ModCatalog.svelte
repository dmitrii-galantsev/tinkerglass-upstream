<script lang="ts">
  import { isExperimental, modMaturity, validateManifest } from "#core/mod/manifest.ts";
  import { onMount } from "svelte";
  import { app } from "#web/app.svelte.ts";
  import { IS_STACK } from "#web/site.ts";

  let { found }: { found: Record<string, unknown> } = $props();
  // the stack site lists alpha mods while Developer mode is on (its default there); the first render matches the prerendered page
  let mounted = $state(false);
  onMount(() => { mounted = true; });
  const dev = $derived(IS_STACK && (mounted ? app.devMode : true));
  const catalog = $derived.by(() => {
    try {
      return {
        mods: Object.entries(found).map(([path, value]) => validateManifest(value, path))
          .filter((m) => dev || !isExperimental(m)).sort((a, b) => a.name.localeCompare(b.name)),
        error: null,
      };
    } catch (error) {
      return { mods: [], error: error instanceof Error ? error.message : String(error) };
    }
  });
</script>

{#if catalog.error}
  <div class="note bad" role="alert">{catalog.error}</div>
{:else}
  <div class="grid">
    {#each catalog.mods as m (m.id)}
      <article class="card">
        <h2>{m.name}{#if dev && isExperimental(m)} <span class="pill warn" style="margin-left: 8px; vertical-align: middle">{modMaturity(m)}</span>{/if}</h2>
        <p>{m.summary}</p>
        {#if m.description}<p class="small muted">{m.description}</p>{/if}
        {#if m.capabilities?.length}<p class="small">Does: {m.capabilities.join(" · ")}</p>{/if}
        <p class="small muted">Version {m.version}{m.schema === 2 && m.firmware ? ` · tested on firmware ${m.firmware.join(", ")}` : ""}</p>
        <div class="row small links">
          {#if m.links?.source}<a href={m.links.source}>Source</a>{/if}
          {#each m.links?.companions ?? [] as c (c.url)}<a href={c.url}>{c.label}</a>{/each}
        </div>
      </article>
    {/each}
  </div>
{/if}

<style>
  .grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(300px, 100%), 1fr)); gap: 16px; }
  @media (pointer: coarse), (max-width: 600px) { .links a { display: inline-flex; align-items: center; min-height: 44px; min-width: 44px; } }
</style>
