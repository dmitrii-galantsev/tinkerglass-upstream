<script lang="ts">
  import type { Snippet } from "svelte";
  import { app } from "#web/app.svelte.ts";
  import { modIcon, plain, tagline } from "#web/stack.ts";
  import { siteOrigin } from "#web/provenance.ts";
  import OriginLinks from "./OriginLinks.svelte";
  import { isCore, requiredIds, type Manifest } from "#core/mod/manifest.ts";
  import AuthorLinks from "./AuthorLinks.svelte";
  import type { ModSource } from "#core/mod/source.ts";
  import type { ModTrust } from "#core/mod/trust.ts";
  import type { VersionOption } from "#web/mod-catalog.ts";
  import Icon from "./Icon.svelte";
  import ModFacts from "./ModFacts.svelte";
  import VersionSelect from "./VersionSelect.svelte";

  let { site = false, compatible, previous, included = false, undo = false, id, manifest, version, source, tag, versions = [], versionValue = "", onversion, stars = null, downloads = null, attestations = null, trust, migration, yanked, update, local = false, selected = false, disabled = false, onselect, detailHref, children }: {
    undo?: boolean; site?: boolean; compatible?: boolean; previous?: string; included?: boolean;
    id: string;
    manifest?: Manifest;
    version?: string;
    source?: ModSource;
    tag?: string;
    versions?: VersionOption[];
    versionValue?: string;
    onversion?: (variant: string) => void;
    stars?: number | null;
    downloads?: number | null;
    attestations?: number | null;
    trust?: ModTrust;
    /** an install from before the marketplace or local build: what happens to it */
    migration?: "migrate" | "remove" | "unlisted" | "local-untrusted";
    yanked?: string;
    /** a newer release of this installed mod: its version, and whether it is chosen */
    update?: { version: string; chosen: boolean };
    local?: boolean;
    selected?: boolean;
    disabled?: boolean;
    onselect?: () => void;
    detailHref?: string;
    children?: Snippet;
  } = $props();

  const icon = $derived(modIcon({ id }));
  const action = $derived(included ? "Required" : selected ? previous && !site && !undo ? "Remove" : "Undo" : migration === "remove" ? "Keep" : "Try");
  const name = $derived(manifest?.name ?? id);
</script>

<article class="available" class:selected class:update={!!update}>
  <div class="top">
    <span class="mod-icon"><Icon name={icon} size={22} /></span>
    <div class="heading">
      <h3>{#if detailHref}<a href={detailHref} target={onselect ? "_blank" : undefined}
        rel={onselect ? "noopener" : undefined} aria-label={onselect ? `${name} details (opens in a new tab)` : undefined}>{name}</a>{:else}{name}{/if}</h3>
      {#if manifest?.authors?.length}<p class="byline">by <AuthorLinks authors={manifest.authors} /></p>{/if}
    </div>
    {#if onselect}
      <button class="try" onclick={onselect} disabled={disabled || (yanked !== undefined && !selected)}
        aria-pressed={selected} aria-label={`${action} ${name}`}>{action}</button>
    {/if}
  </div>

  {#if manifest}
    <p class="summary">{plain(site ? tagline(manifest) : manifest.summary)}</p>
    {#if compatible !== undefined}
      <div class="small muted">
        <strong>{site ? "This site" : local ? "Local" : trust?.org ? "tinkerglass-org" : trust?.maintainer ? "Trusted maintainer" : "Not reviewed"}</strong>
        {#if site || local} · Not reviewed{/if}
        {#if app.fw?.version} · {compatible ? "Compatible" : "Incompatible firmware or SDK"}{/if}
        {#if previous} · Installed v{previous}{/if}
      </div>
      {#if site && app.bundle}
        <OriginLinks origin={siteOrigin(app.bundle)} />
        {#if app.bundle.meta.built}<span class="small muted">Built {app.bundle.meta.built.slice(0,10)}</span>{/if}
        <details class="small"><summary>Details</summary>
          <p>{plain(manifest.summary)}</p>
          {#if manifest.description}<p>{plain(manifest.description)}</p>{/if}
          {#if manifest.capabilities?.length}<p>{plain(manifest.capabilities.join(" · "))}</p>{/if}
          {#each manifest.links?.companions ?? [] as c}<a href={c.url}>{c.label}</a>{/each}
        </details>
        {@const deps = requiredIds(manifest).filter(id => !isCore(id))}
        {#if deps.length}<p class="small">Requires: {deps.join(", ")}</p>{/if}
        {#each Object.entries(manifest.conflicts ?? {}) as [id, range]}
          <p class="small">Conflicts with {id}{range === "*" ? "" : ` ${range}`}{app.status?.mods?.some(m => m.id === id) ? " (installed)" : ""}</p>
        {/each}
      {:else if source && tag}<OriginLinks release={{ source: source.url, tag }} />{/if}
    {/if}
    <div class="meta">
    {#if site || !versions.length}<strong class="small">v{manifest.version}</strong>{:else}
    <VersionSelect options={versions} value={versionValue} onchange={onversion} {disabled}>
      {#snippet note()}{#if update}<span class="badge">{update.chosen ? `updating to ${update.version}` : `${update.version} available`}</span>{/if}{/snippet}
    </VersionSelect>{/if}
    <ModFacts {manifest} {source} {tag} {stars} {downloads} {attestations} {trust} />
    </div>
  {:else}
    <p class="small muted">Mod details unavailable in the current bundle.</p>
    {#if version}<div class="facts"><span class="fact">v{version}</span></div>{/if}
  {/if}

  {#if migration}
    <p class="migration" class:warn={migration !== "migrate"} role="status">
      <Icon name={migration === "migrate" ? "refresh" : "alert"} size={14} />
      {migration === "migrate" ? "Will be migrated to this marketplace release"
        : migration === "remove" ? "Will be removed"
        : migration === "local-untrusted" ? "Installed locally. Choose a release to replace it or remove it."
        : "Not in the marketplace. Choose Remove to uninstall."}
    </p>
  {/if}

  {#if yanked !== undefined}<p class="yanked" role="alert">Yanked{yanked ? `: ${yanked}` : ""}</p>{/if}

  {@render children?.()}
</article>

<style>
  .available { position: relative; display: flex; flex-direction: column; gap: 10px; min-width: 0; height: 100%; padding: 18px;
    border: 1px solid var(--line); border-radius: var(--r); background: var(--surface);
    overflow-wrap: anywhere; transition: border-color 0.15s, box-shadow 0.15s; }
  .available:hover { border-color: var(--line-strong); }
  .badge { padding: 1px 6px; line-height: 1.2; border-radius: 5px; background: #f28c28; color: #1f1100; font-size: 11px; font-weight: 700; }
  .available.selected { border-color: color-mix(in srgb, var(--accent) 70%, var(--line)); }
  .available.update { border-color: color-mix(in srgb, #f28c28 70%, var(--line)); background: color-mix(in srgb, #f28c28 7%, var(--surface)); }
  .top { display: flex; align-items: flex-start; gap: 12px; }
  .mod-icon { display: grid; place-items: center; flex: none; width: 42px; height: 42px; border-radius: 12px;
    color: var(--accent); background: var(--accent-soft); }
  .heading { display: grid; gap: 4px; flex: 1; min-width: 0; }
  .try { flex: none; min-width: 66px; color: var(--accent); }
  .try[aria-pressed="true"] { background: var(--accent-soft); }
  summary { cursor: pointer; }
  h3 { font-size: 17px; }
  h3 a { color: inherit; text-decoration: none; }
  h3 a:hover { color: var(--accent); text-decoration: underline; }
  .summary { color: var(--muted); line-height: 1.5; }
  .byline { color: var(--muted); font-size: 13px; }
  .meta { display: grid; grid-template-columns: minmax(0, 1fr); gap: 8px; margin-top: auto; }
  .facts { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
  .fact { padding: 4px 9px; border-radius: 6px; background: var(--surface-2); color: var(--muted); font-size: 12px; font-weight: 600; }
  .migration { display: flex; align-items: center; gap: 6px; padding: 8px 10px; border-radius: var(--r-sm); background: var(--accent-soft); color: var(--accent); font-size: 13px; font-weight: 600; }
  .migration.warn { background: var(--warn-soft); color: var(--warn); }
  .yanked { padding: 10px 12px; border-radius: var(--r-sm); background: var(--bad-soft); color: var(--bad); font-size: 13px; }
  @media (max-width: 600px) {
    .available { padding: 14px; }
    .top { flex-wrap: wrap; }
    .heading { flex-basis: 110px; }
  }
</style>
