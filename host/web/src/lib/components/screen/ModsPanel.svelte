<script lang="ts">
  import { resolve } from "$app/paths";
  import type { InstalledMods } from "#core/mod/installed.ts";
  import type { Manifest } from "#core/mod/manifest.ts";
  import { modIcon } from "#web/stack.ts";
  import Icon from "../Icon.svelte";
  import ModCard from "../ModCard.svelte";

  let { mods, snapshot, error = "", oninstall }: {
    mods: { id: string; version: string; manifest?: Manifest; panel?: boolean }[];
    snapshot: InstalledMods | null;
    error?: string;
    oninstall: () => void;
  } = $props();

  let selectedId = $state<string | null>(null);
  let dirtyMods = $state<Record<string, boolean>>({});

  const selected = $derived(mods.find((m) => m.id === selectedId) ?? null);
  const hasConfig = (manifest?: Manifest) => !!manifest?.config && Object.keys(manifest.config).length > 0;
  $effect(() => {
    if (!mods.length) { selectedId = null; return; }
    if (selectedId && mods.some((m) => m.id === selectedId)) return;
    const withSettings = mods.find((m) => m.id !== "screencast" && hasConfig(m.manifest));
    selectedId = (withSettings ?? mods[0]).id;
  });
</script>

{#if mods.length}
  <div class="mods-list" role="group" aria-label="Installed mods">
    {#each mods as m (m.id)}
      {@const active = m.id === selectedId}
      <button type="button" class="modtab" class:active aria-pressed={active}
        onclick={() => (selectedId = m.id)}>
        <Icon name={modIcon({ id: m.id })} size={15} />
        <span class="name">{m.manifest?.name ?? m.id}</span>
        {#if dirtyMods[m.id]}
          <span class="unsaved-dot" title="Unsaved changes" aria-label="Unsaved changes"></span>
        {/if}
      </button>
    {/each}
  </div>
  {#if selected?.panel}
    <div class="panel-link small">
      <span class="muted">Custom panel</span>
      <a href={`${resolve("/app")}#mods`} title="Open this mod's custom panel in the App"><Icon name="external" size={13} /> Open in App</a>
    </div>
  {/if}
  {#if error}<p class="small err" role="alert">Installed mod metadata: {error}</p>{/if}
  <div class="panes">
    {#each mods as m (m.id)}
      <div class="pane" class:hidden={m.id !== selectedId}>
        <ModCard id={m.id} version={m.version} manifest={m.manifest} snapshot={snapshot}
          active={m.id === selectedId} compact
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
  .mods-list { display: flex; flex-wrap: wrap; gap: 4px; margin-bottom: 8px; }
  .modtab {
    min-height: 32px; padding: 4px 9px; border-radius: 999px; border: 1px solid var(--line);
    background: var(--surface-2); color: var(--ink); font: 620 13px/1.1 var(--f-ui); gap: 6px;
  }
  .modtab:hover:not(:disabled) { border-color: var(--accent); color: var(--accent); background: var(--surface); }
  .modtab.active { border-color: var(--accent); background: var(--accent-soft); color: var(--accent); }
  .modtab .name { max-width: 18ch; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .unsaved-dot { width: 7px; height: 7px; border-radius: 50%; background: var(--warn); flex: none; }
  .panel-link { display: flex; flex-wrap: wrap; align-items: center; gap: 4px 10px; margin: 0 0 6px; }
  .panel-link a { display: inline-flex; align-items: center; gap: 4px; font-weight: 600; }
  .panes { min-width: 0; }
  .pane { min-width: 0; }
  .pane.hidden { display: none; }
  .err { margin: 0 0 10px; color: var(--bad); }
  .empty { display: grid; gap: 10px; justify-items: start; }
  .empty p { margin: 0; }
  @media (pointer: coarse), (max-width: 600px) {
    .modtab { min-height: 44px; }
  }
</style>
