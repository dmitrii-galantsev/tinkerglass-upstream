<script lang="ts">
  import { isExperimental, modMaturity, validateManifest } from "#core/mod/manifest.ts";
  import { onMount } from "svelte";
  import { app } from "#web/app.svelte.ts";
  import { IS_STACK } from "#web/site.ts";
  import { modIcon, plain, tagline } from "#web/stack.ts";
  import Icon from "./Icon.svelte";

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
  <div class="grid" class:compact={IS_STACK}>
    {#each catalog.mods as m (m.id)}
      {#if IS_STACK}
        <article class="card mini">
          <h2><span class="mico"><Icon name={modIcon(m)} size={20} /></span><span class="nm">{m.name}</span>
            <span class="pill" class:warn={isExperimental(m)} class:ok={!isExperimental(m)}>{modMaturity(m)}</span></h2>
          <p class="tag">{tagline(m)}</p>
          <details>
            <summary title="Details" aria-label="Details of {m.name}"><Icon name="info" size={16} /></summary>
            <p class="small">{plain(m.summary)}</p>
            {#if m.description}<p class="small muted">{plain(m.description)}</p>{/if}
            {#if m.capabilities?.length}<p class="small">{plain(m.capabilities.join(" · "))}</p>{/if}
            <p class="small muted">Version {m.version}</p>
            <div class="row small links">
              {#if m.links?.source}<a href={m.links.source}>Source</a>{/if}
              {#each m.links?.companions ?? [] as c (c.url)}<a href={c.url}>{c.label}</a>{/each}
            </div>
          </details>
        </article>
      {:else}
        <article class="card">
          <h2>{m.name}</h2>
          <p>{m.summary}</p>
          {#if m.description}<p class="small muted">{m.description}</p>{/if}
          {#if m.capabilities?.length}<p class="small">Does: {m.capabilities.join(" · ")}</p>{/if}
          <p class="small muted">Version {m.version}{m.schema === 2 && m.firmware ? ` · tested on firmware ${m.firmware.join(", ")}` : ""}</p>
          <div class="row small links">
            {#if m.links?.source}<a href={m.links.source}>Source</a>{/if}
            {#each m.links?.companions ?? [] as c (c.url)}<a href={c.url}>{c.label}</a>{/each}
          </div>
        </article>
      {/if}
    {/each}
  </div>
{/if}

<style>
  .grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(300px, 100%), 1fr)); gap: 16px; }
  .compact { grid-template-columns: repeat(auto-fill, minmax(min(260px, 100%), 1fr)); gap: 12px; align-items: start; }
  .mini { gap: 6px; padding: 16px 18px; }
  .mini h2 { display: flex; align-items: center; gap: 8px; flex-wrap: nowrap; font-size: 1.05rem; margin: 0; }
  .nm { min-width: 0; flex: 1; }
  .mini .pill { flex: none; }
  .mico { display: inline-grid; place-items: center; width: 34px; height: 34px; border-radius: 10px; background: var(--surface-2); color: var(--accent); flex: none; }
  .tag { margin: 0; color: var(--muted); }
  summary { cursor: pointer; display: inline-flex; color: var(--muted); padding: 2px 0; }
  .mini :global(p) { margin: 0; }
  details[open] summary { margin-bottom: 6px; }
  @media (pointer: coarse), (max-width: 600px) { .links a { display: inline-flex; align-items: center; min-height: 44px; min-width: 44px; } }
</style>
