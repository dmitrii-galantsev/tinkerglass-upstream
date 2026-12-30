<script lang="ts">
  import type { Snippet } from "svelte";
  import { app } from "#web/app.svelte.ts";
  import { forkNote, plain, tagline } from "#web/stack.ts";
  import { siteSource, SOURCE_LABELS } from "#web/stack-plan.ts";
  import { REPO_URL, SOURCE_URL } from "#web/site.ts";
  import facts from "virtual:tg-facts";
  import OriginLinks from "./OriginLinks.svelte";
  import { isCore, requiredIds, type Manifest } from "#core/mod/manifest.ts";
  import AuthorLinks from "./AuthorLinks.svelte";
  import type { ModSource } from "#core/mod/source.ts";
  import { isTrusted, type ModTrust } from "#core/mod/trust.ts";
  import { updateBadge, type CardUpdate, type VersionOption } from "#web/mod-catalog.ts";
  import Icon from "./Icon.svelte";
  import { modIcon } from "#web/mod-icons.ts";
  import ModFacts from "./ModFacts.svelte";
  import VersionSelect from "./VersionSelect.svelte";

  let { site = false, compatible, previous, included = false, undo = false, id, manifest, version, source, tag, versions = [], versionValue = "", onversion, repositories = [], repository = "", onrepository, stars = null, downloads = null, attestations = null, trust, origin, replaces, migration, yanked, update, local = false, selected = false, disabled = false, onselect, detailHref, ondetails, compact = false, children, platforms = [], platform = "", onplatform, platformBadges = false }: {
    undo?: boolean; site?: boolean; compatible?: boolean; previous?: string; included?: boolean; compact?: boolean;
    platforms?: VersionOption[];
    platform?: string;
    onplatform?: (id: string) => void;
    platformBadges?: boolean;
    id: string;
    manifest?: Manifest;
    version?: string;
    source?: ModSource;
    tag?: string;
    versions?: VersionOption[];
    versionValue?: string;
    /** every repository that lists this mod; offered only when there is more than one */
    repositories?: VersionOption[];
    repository?: string;
    onrepository?: (url: string) => void;
    onversion?: (variant: string) => void;
    stars?: number | null;
    downloads?: number | null;
    attestations?: number | null;
    trust?: ModTrust;
    /** the repository's owner, when the name alone could mislead (sourceLabel) */
    origin?: string;
    /** the owner of the repository of an installed mod with this ID that installing this replaces */
    replaces?: string;
    /** an install from before the marketplace or local build: what happens to it */
    migration?: "migrate" | "remove" | "unlisted" | "incompatible";
    yanked?: string;
    /** a newer release or local build of this installed mod: its version, and whether it is chosen */
    update?: CardUpdate;
    local?: boolean;
    selected?: boolean;
    disabled?: boolean;
    onselect?: () => void;
    detailHref?: string;
    /** a plain click on the name shows the details in a dialog; a new tab or window opens `detailHref` */
    ondetails?: () => void;
    children?: Snippet;
  } = $props();

  const icon = $derived(modIcon(id));
  const action = $derived(included ? "Required" : selected ? previous && !site && !undo ? "Uninstall" : "Skip" : migration === "remove" ? "Keep" : "Install");
  const name = $derived(manifest?.name ?? id);
  const built = $derived(siteSource(facts.mods.find((mod) => mod.id === id), facts.repo ?? SOURCE_URL ?? REPO_URL, facts.head));
</script>

<article class="available" class:selected class:update={!!update && update.local !== "older"} class:compact>
  <div class="top">
    <span class="mod-icon"><Icon name={icon} size={22} /></span>
    <div class="heading">
      <h3>{#if detailHref}<a href={detailHref} onclick={(e) => {
        if (!ondetails || e.button !== 0 || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
        e.preventDefault();
        ondetails();
      }}>{name}</a>{:else}{name}{/if}</h3>
      {#if origin}<p class="origin" class:untrusted={!!trust && !isTrusted(trust)}>from {#if source}<a href={source.url} title={source.url}
        target="_blank" rel="noopener noreferrer">{origin}</a>{:else}<strong>{origin}</strong>{/if}</p>{/if}
      {#if manifest?.authors?.length}<p class="byline">by <AuthorLinks authors={manifest.authors} /></p>{/if}
    </div>
    {#if onselect}
      <button class="act" onclick={onselect} disabled={disabled || (yanked !== undefined && !selected)}
        aria-pressed={selected} aria-label={`${action} ${name}`}>{action}</button>
    {/if}
  </div>

  {#if manifest}
    <p class="summary">{plain(site ? tagline(manifest) : manifest.summary)}</p>
    {#if compatible !== undefined}
      <div class="small muted">
        <strong>{site ? SOURCE_LABELS[built.kind] : local ? "Local" : trust?.org ? "tinkerglass-org" : trust?.maintainer ? "Trusted maintainer" : "Not reviewed"}</strong>
        {#if site}{#if built.kind !== "original" && forkNote(id)}, {forkNote(id)}{/if}{:else if local}, not reviewed{/if}
        {#if app.fw?.version}, {compatible ? "Compatible" : "Incompatible firmware or SDK"}{/if}
        {#if previous}, installed v{previous}{/if}
      </div>
      {#if site && app.bundle}
        <a class="small" href={built.href} target="_blank" rel="noopener">{built.repository}</a>
        {#if app.bundle.meta.built}<span class="small muted">Built {app.bundle.meta.built.slice(0,10)}</span>{/if}
        <details class="small"><summary>Details</summary>
          <p>{plain(manifest.summary)}</p>
          {#if manifest.description}<p>{plain(manifest.description)}</p>{/if}
          {#if manifest.capabilities?.length}<p>{plain(manifest.capabilities.join(", "))}</p>{/if}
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
    {#if repositories.length > 1}<VersionSelect label="Repository" name="repository" options={repositories} value={repository} onchange={onrepository} {disabled} />{/if}
    <VersionSelect label="Platform" name="platform" options={platforms} value={platform} onchange={onplatform} {disabled} />
    {#if site || !versions.length}<strong class="small">v{manifest.version}</strong>{:else}
    <VersionSelect options={versions} value={versionValue} onchange={onversion} {disabled}>
      {#snippet note()}{#if update}<span class="badge">{updateBadge(update)}</span>{/if}{/snippet}
    </VersionSelect>{/if}
    <ModFacts {manifest} {source} {tag} {stars} {downloads} {attestations} {trust} local={local && !site} platforms={platformBadges} />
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
        : migration === "incompatible" ? "Built for another tinkerglass version and not in the marketplace. It will be removed."
        : "Not in the marketplace. Choose Remove to uninstall."}
    </p>
  {/if}

  {#if replaces}
    <p class="migration warn" role="note">
      <Icon name="alert" size={14} />
      Same mod ID as the installed one from {replaces}: installing this replaces it
    </p>
  {/if}

  {#if yanked !== undefined}<p class="yanked" role="alert">Yanked{yanked ? `: ${yanked}` : ""}</p>{/if}

  {@render children?.()}
</article>

<style>
  /* one row per mod in a dense list: name, summary, version and facts, action; details wrap below */
  .available { position: relative; display: flex; flex-direction: column; gap: 6px; min-width: 0; padding: 12px 14px;
    border-bottom: 1px solid var(--line); background: var(--s1); overflow-wrap: anywhere; font-size: 14px; }
  .available:hover { background: var(--s2); }
  .badge { padding: 2px 8px; border-radius: 999px; background: var(--accent-soft); color: var(--accent); font: 650 11px/1.4 var(--f-ui); }
  .available.selected { background: var(--accent-soft); box-shadow: inset 3px 0 var(--accent); }
  .available.update { box-shadow: inset 2px 0 var(--warn); }
  .top { display: flex; align-items: flex-start; gap: 10px; }
  .mod-icon { display: grid; place-items: center; flex: none; width: 26px; height: 26px; color: var(--acc); }
  .heading { display: grid; gap: 1px; flex: 1; min-width: 0; }
  .act { flex: none; min-width: 64px; }
  .act[aria-pressed="true"] { border-color: var(--acc); color: var(--acc); background: transparent; }
  summary { cursor: pointer; }
  h3 { font-size: var(--f-m); font-weight: 700; }
  h3 a { color: inherit; text-decoration: none; }
  h3 a:hover { text-decoration: underline; text-decoration-color: var(--acc); }
  .summary { color: var(--tx2); line-height: 1.4; font-size: var(--f-s); }
  .byline { color: var(--tx3); font: 400 12px/1.4 var(--f-ui); }
  .origin { color: var(--muted); font-size: 13px; }
  .origin.untrusted { color: var(--bad); }
  .origin a, .origin strong { color: inherit; font-weight: 600; text-decoration: none; }
  .origin a:hover { text-decoration: underline; }
  .meta { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
  .facts { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
  .fact { padding: 2px 8px; border: 1px solid var(--line); border-radius: 999px; background: var(--surface-2); color: var(--muted); font: 500 11.5px/1.4 var(--f-ui); }
  .migration { display: flex; align-items: center; gap: 6px; padding: 6px 10px; border-radius: 8px; background: var(--surface-2); border-left: 3px solid var(--accent); color: var(--ink); font-size: 13px; }
  .migration.warn { border-left-color: var(--warn); color: var(--warn); }
  .yanked { padding: 6px 10px; border-radius: 8px; background: var(--bad-soft); border-left: 3px solid var(--bad); color: var(--bad); font-size: 13px; }
  @media (min-width: 900px) {
    .available { display: grid; grid-template-columns: 26px minmax(150px, 1.1fr) minmax(0, 1.7fr) minmax(190px, 1fr) auto; column-gap: 12px; row-gap: 4px; align-items: center; }
    .top { display: contents; }
    .mod-icon { grid-column: 1; grid-row: 1; }
    .heading { grid-column: 2; grid-row: 1; }
    .summary { grid-column: 3; grid-row: 1; }
    .meta { grid-column: 4; grid-row: 1; }
    .act { grid-column: 5; grid-row: 1; }
    .available > :global(:not(.top):not(.summary):not(.meta)) { grid-column: 2 / 6; }
  }
  .available.compact { display: block; padding: 0; border: 0; background: transparent; box-shadow: none; }
  .available.compact:hover { background: transparent; }
  .available.compact > .top, .available.compact > .summary, .available.compact > .meta { display: none; }
</style>
