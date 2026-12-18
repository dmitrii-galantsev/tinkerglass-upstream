<script lang="ts">
  import type { InstalledMods } from "#core/mod/installed.ts";
  import type { Manifest } from "#core/mod/manifest.ts";
  import { modIcon } from "#web/stack.ts";
  import Icon from "../Icon.svelte";
  import ModCard from "../ModCard.svelte";

  let { mods, snapshot, error = "", oninstall }: {
    mods: { id: string; version: string; manifest?: Manifest }[];
    snapshot: InstalledMods | null;
    error?: string;
    oninstall: () => void;
  } = $props();

  let selectedId = $state<string | null>(null);
  let dirtyMods = $state<Record<string, boolean>>({});

  const hasConfig = (manifest?: Manifest) => !!manifest?.config && Object.keys(manifest.config).length > 0;
  $effect(() => {
    if (!mods.length) { selectedId = null; return; }
    if (selectedId && mods.some((m) => m.id === selectedId)) return;
    const withSettings = mods.find((m) => m.id !== "screencast" && hasConfig(m.manifest));
    selectedId = (withSettings ?? mods[0]).id;
  });
</script>

{#if mods.length}
  <div class="mods-list" role="listbox" aria-label="Installed mods">
    {#each mods as m (m.id)}
      {@const active = m.id === selectedId}
      <button type="button" class="modtab" class:active role="option" aria-selected={active}
        onclick={() => (selectedId = m.id)}>
        <Icon name={modIcon({ id: m.id })} size={15} />
        <span class="name">{m.manifest?.name ?? m.id}</span>
        {#if dirtyMods[m.id]}
          <span class="unsaved-dot" title="Unsaved changes" aria-label="Unsaved changes"></span>
        {/if}
      </button>
    {/each}
  </div>
  {#if error}<p class="small err" role="alert">Installed mod metadata: {error}</p>{/if}
  <div class="panes">
    {#each mods as m (m.id)}
      <div class="pane" class:hidden={m.id !== selectedId}>
        <ModCard id={m.id} version={m.version} manifest={m.manifest} snapshot={snapshot}
          active={m.id === selectedId}
          ondirty={(d) => { if (!!dirtyMods[m.id] !== d) dirtyMods[m.id] = d; }} />
      </div>
    {/each}
  </div>
{:else}
  <div class="empty">
    <p class="small muted">No mods installed yet.</p>
    <button type="button" onclick={oninstall}><Icon name="puzzle" size={16} /> Add mods</button>
  </div>
{/if}

<style>
  .mods-list { display: flex; flex-wrap: wrap; gap: 6px; margin-bottom: 12px; }
  .modtab {
    min-height: 36px; padding: 6px 11px; border-radius: 999px; border: 1px solid var(--line);
    background: var(--surface-2); color: var(--ink); font: 620 13px/1.1 var(--f-ui); gap: 6px;
  }
  .modtab:hover:not(:disabled) { border-color: var(--accent); color: var(--accent); background: var(--surface); }
  .modtab.active { border-color: var(--accent); background: var(--accent-soft); color: var(--accent); }
  .modtab .name { max-width: 18ch; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .unsaved-dot { width: 7px; height: 7px; border-radius: 50%; background: var(--warn); flex: none; }
  .panes { min-width: 0; }
  .pane { min-width: 0; }
  .pane.hidden { display: none; }
  .err { margin: 0 0 10px; color: var(--bad); }
  .empty { display: grid; gap: 10px; justify-items: start; }
  .empty p { margin: 0; }
  /* the app's wide card header is a five-column table on desktop: this side column stacks it like a phone */
  .pane :global(article.available) { display: flex !important; flex-direction: column; align-items: stretch !important; gap: 6px; }
  .pane :global(article.available > .top) { display: flex !important; align-items: flex-start; gap: 10px; }
</style>
