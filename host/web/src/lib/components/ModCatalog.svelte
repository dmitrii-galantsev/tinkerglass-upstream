<script lang="ts">
  import { onMount } from "svelte";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import { device } from "#core/contract.ts";
  import type { Manifest, ModMaturity } from "#core/mod/manifest.ts";
  import { listKnownMods, type KnownMod } from "#web/mod-proxy.ts";
  import { catalogReleases, compatibleManifest, compatibleReleases, filterMods, type ListedMod } from "#web/mod-catalog.ts";
  import AvailableMod from "./AvailableMod.svelte";

  type LocalMod = { id: string; directory: string; manifest?: Manifest };
  let { onselect, onversion, selectedTags = {}, disabled = false, selected = [], revision = 0, locals = [], selectedLocal = [], onselectLocal }: {
    onselect?: (url: string, tag: string) => void; onversion?: (url: string, tag: string) => void;
    selectedTags?: Record<string, string>; disabled?: boolean; selected?: string[]; revision?: number;
    locals?: LocalMod[]; selectedLocal?: string[]; onselectLocal?: (id: string) => void;
  } = $props();
  let mods = $state<KnownMod[]>([]);
  let firmwareVersion = $state("");
  let tags = $state<Record<string, string>>({});
  let loading = $state(true);
  let error = $state("");
  let query = $state("");
  let origin = $state<"all" | "local" | "remote">("all");
  let status = $state<"all" | ModMaturity>("all");
  let attested = $state<"all" | "yes" | "no">("all");
  let sort = $state<"name" | "stars" | "downloads" | "attestations" | "author">("name");
  let loadRevision = 0;
  const choices = $derived(firmwareVersion ? compatibleReleases(mods, device.platform, firmwareVersion) : []);
  const available = $derived.by<ListedMod[]>(() => [
    ...locals.filter((mod) => !!firmwareVersion && !!mod.manifest && compatibleManifest(mod.manifest, device.platform, firmwareVersion))
      .map((mod): ListedMod => ({ kind: "local", mod })),
    ...(!loading && !error ? catalogReleases(mods, device.platform, firmwareVersion, { ...tags, ...selectedTags }) : [])
      .map((mod): ListedMod => ({ kind: "remote", mod })),
  ]);
  const visible = $derived(filterMods(available, query, origin, status, sort, attested));

  async function load() {
    const current = ++loadRevision;
    loading = true; error = "";
    try {
      if (current === loadRevision) firmwareVersion = app.fw?.version ?? "";
      const result = await listKnownMods();
      if (current === loadRevision) mods = result;
    } catch (e) {
      if (current === loadRevision) error = e instanceof Error ? e.message : String(e);
    } finally {
      if (current === loadRevision) loading = false;
    }
  }
  onMount(() => { void load(); });
  $effect(() => { if (revision) void load(); });
</script>

<p class="small muted">Remote mods come from third-party sources. Install only mods you trust.</p>
<div class="catalog-controls">
  <label>Search mods
    <input type="search" bind:value={query} placeholder="Name, author, description…" />
  </label>
  <label>Source
    <select bind:value={origin}>
      <option value="all">All sources</option><option value="local">Local</option><option value="remote">Remote</option>
    </select>
  </label>
  <label>Stability
    <select bind:value={status}>
      <option value="all">All mods</option><option value="stable">Stable</option>
      <option value="alpha">Alpha</option><option value="beta">Beta</option><option value="eol">End of life</option>
    </select>
  </label>
  <label>Attestations
    <select bind:value={attested}>
      <option value="all">Any</option><option value="yes">Attested</option><option value="no">Not attested</option>
    </select>
  </label>
  <label>Sort by
    <select bind:value={sort}>
      <option value="name">Name</option><option value="stars">Stars</option><option value="downloads">Downloads</option><option value="attestations">Attestations</option>
      <option value="author">Author</option>
    </select>
  </label>
</div>
{#if loading}<p class="empty small muted" role="status">Loading known mods…</p>
{:else if error}<div class="empty"><p role="alert">{error}</p><button onclick={load}>Retry</button></div>
{/if}
{#if available.length && !visible.length}<p class="empty small muted" role="status">No mods match these filters.</p>{/if}
{#if visible.length}
  <p class="small muted" aria-live="polite">Showing {visible.length} of {available.length} mods.</p>
  <ul class="mods" aria-label="Available mods">
    {#each visible as item (item.kind === "local" ? `local:${item.mod.id}` : `remote:${item.mod.source.url}`)}
      <li>
        {#if item.kind === "local"}
          <AvailableMod id={item.mod.id} manifest={item.mod.manifest} local selected={selectedLocal.includes(item.mod.id)}
            detailHref={resolve("/mod/local/[[dir]]", item.mod.directory ? { dir: encodeURIComponent(item.mod.directory) } : {})}
            {disabled} onselect={onselectLocal ? () => onselectLocal?.(item.mod.id) : undefined} />
        {:else}
          <AvailableMod id={item.mod.id} manifest={item.mod.manifest} source={item.mod.source}
            tag={item.mod.tag} stars={item.mod.stars} downloads={item.mod.downloads} attestations={item.mod.attestations}
            versions={choices.filter((choice) => choice.source.url === item.mod.source.url)}
            onversion={(tag) => { tags = { ...tags, [item.mod.source.url]: tag }; onversion?.(item.mod.source.url, tag); }}
            detailHref={resolve("/mod/[host]/[owner]/[repo]/[tag]", { host: new URL(item.mod.source.url).hostname, owner: item.mod.source.owner, repo: item.mod.source.repo, tag: item.mod.tag })}
            yanked={item.mod.yanked} selected={selected.includes(item.mod.source.url)} {disabled}
            onselect={onselect ? () => onselect?.(item.mod.source.url, item.mod.tag) : undefined}>
            {#if selected.includes(item.mod.source.url) && selectedTags[item.mod.source.url] && selectedTags[item.mod.source.url] !== item.mod.tag}
              <p role="alert">Selected release {selectedTags[item.mod.source.url]} is no longer available or compatible. Select another version.</p>
              <button type="button" {disabled} onclick={() => onversion?.(item.mod.source.url, item.mod.tag)}>Use {item.mod.tag}</button>
            {/if}
          </AvailableMod>
        {/if}
      </li>
    {/each}
  </ul>
{/if}

<style>
  .catalog-controls { display: grid; grid-template-columns: minmax(200px, 2fr) repeat(4, minmax(135px, 1fr)); gap: 12px; }
  .catalog-controls label { display: grid; gap: 5px; font-size: 13px; font-weight: 620; min-width: 0; }
  .catalog-controls input, .catalog-controls select { width: 100%; min-width: 0; }
  .catalog-controls input { font: inherit; font-size: 15px; padding: 9px 11px; border-radius: 10px;
    border: 1px solid var(--line-strong); background: var(--surface); color: var(--ink); }
  @media (max-width: 700px) {
    .catalog-controls { grid-template-columns: repeat(2, minmax(0, 1fr)); }
    .catalog-controls label:first-child { grid-column: 1 / -1; }
    .catalog-controls input { font-size: 16px; }
  }
  .mods { list-style: none; margin: 0; padding: 0; display: grid; gap: 14px;
    grid-template-columns: repeat(auto-fit, minmax(min(290px, 100%), 1fr)); }
  .empty { display: grid; justify-items: start; gap: 10px; padding: 18px; border: 1px dashed var(--line-strong);
    border-radius: var(--r); background: var(--surface); }
</style>
