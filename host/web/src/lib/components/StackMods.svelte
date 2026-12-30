<script lang="ts">
  // The stack site's one list of mods: what is on the goggles, what this site or a release would put there, and the choice.
  import { onMount } from "svelte";
  import { app } from "#web/app.svelte.ts";
  import { catalogChoices } from "#web/mod-catalog.ts";
  import { listKnownMods, type CatalogMod, type KnownMod } from "#web/mod-proxy.ts";
  import { forkNote, plain, tagline } from "#web/stack.ts";
  import type { Preset } from "#web/stack-install.ts";
  import { newer, planRows, SOURCE_LABELS, siteSource, verbFor, type Candidate, type Choice, type Row, type Verb } from "#web/stack-plan.ts";
  import type { BundleMod } from "#core/bundle.ts";
  import { device, targetPlatform } from "#core/contract.ts";
  import type { InstalledMod } from "#core/mod/installed.ts";
  import { REPO_URL, SOURCE_URL } from "#web/site.ts";
  import { requiredIds } from "#core/mod/manifest.ts";
  import facts from "virtual:tg-facts";
  import Icon from "./Icon.svelte";
  import { modIcon } from "#web/mod-icons.ts";

  let { bundled, installed, platform, version, installedVersion, preset = null, requested, selectedLocal, selectedMods, remove, buildIds, disabled = false,
    onsite, onrelease, onkeep, onremove, onselect, verbs = $bindable([]) }: {
    bundled: BundleMod[]; installed: InstalledMod[]; platform: Verb | "Keep"; version: string; installedVersion: string | null; preset?: Preset | null;
    /** this site's mods that will be installed, those another one needs included */
    requested: string[]; selectedLocal: string[]; selectedMods: KnownMod[]; remove: string[]; buildIds: string[]; disabled?: boolean;
    onsite: (id: string) => void; onrelease: (mod: KnownMod) => void; onkeep: (id: string) => void; onremove: (id: string) => void;
    onselect: (ids: string[]) => void;
    /** what the choices do, for the button that carries them out */
    verbs?: (Verb | "Uninstall")[];
  } = $props();

  let known = $state.raw<CatalogMod[]>([]);
  let offline = $state(false);
  let everything = $state(false);
  onMount(() => { void listKnownMods().then((mods) => { known = mods; }, () => { offline = true; }); });

  const repo = facts.repo ?? SOURCE_URL ?? REPO_URL;
  const factOf = (id: string) => facts.mods.find((mod) => mod.id === id);
  const releases = $derived.by(() => {
    const seen = new Set<string>();
    return catalogChoices(known, installed, false, app.fw?.platform ?? targetPlatform(), app.fw?.version ?? "", true, app.bundle?.meta.sdk ?? device.sdk)
      .filter((mod) => { const key = `${mod.source.url} ${mod.id}`; return !seen.has(key) && !!seen.add(key); });
  });
  const rows = $derived(planRows(bundled, installed, releases, (id) => siteSource(factOf(id), repo, facts.head), selectedMods));
  const shown = $derived(preset && !everything ? rows.filter((row) => row.installed || preset.mods.includes(row.id) || choiceOf(row) === "change") : rows);
  // the original has no such setting
  const settings = $derived(rows.filter((row) => candidateOf(row)?.key === "site").flatMap((row) => Object.entries(preset?.config[row.id] ?? {}).map(([key, value]) =>
    ({ key: `${row.id}.${key}`, mod: row.name, label: bundled.find((mod) => mod.manifest.id === row.id)?.manifest.config?.[key]?.label ?? key, value }))));

  let picked = $state<Record<string, string>>({});
  const candidateOf = (row: Row): Candidate | undefined => {
    const release = selectedMods.find((mod) => mod.id === row.id);
    const key = release ? `${release.source.url} ${release.tag}` : requested.includes(row.id) ? "site" : picked[row.id];
    // what is on the goggles from a release goes on with that repository's releases
    const own = row.candidates.find((item) => item.release && row.installed?.kind === item.source.kind);
    return row.candidates.find((item) => item.key === key) ?? own ?? row.candidates[0];
  };
  function choiceOf(row: Row): Choice {
    if (buildIds.includes(row.id)) return "build";
    if (remove.includes(row.id)) return "uninstall";
    if (requested.includes(row.id) || selectedMods.some((mod) => mod.id === row.id)) return "change";
    return row.installed ? "keep" : "skip";
  }
  /** the mods that need this one and will be on the goggles */
  const neededBy = (id: string) => rows.filter((row) => !["skip", "uninstall"].includes(choiceOf(row))).flatMap((row) => {
    const manifest = bundled.find((mod) => mod.manifest.id === row.id)?.manifest;
    return manifest && requiredIds(manifest).includes(id) ? [row.name] : [];
  });
  $effect(() => {
    verbs = rows.flatMap((row): (Verb | "Uninstall")[] => {
      const choice = choiceOf(row), to = candidateOf(row);
      if (choice === "uninstall") return ["Uninstall"];
      if (choice === "build") return [row.installed ? "Switch" : "Install"];
      return choice === "change" && to ? [verbFor(row.installed, to)] : [];
    });
  });

  function put(row: Row, to: Candidate | undefined) {
    if (!to) return;
    if (to.release) onrelease(to.release);
    else onsite(row.id);
  }
  function pick(row: Row, key: string) {
    picked[row.id] = key;
    if (choiceOf(row) === "change") put(row, row.candidates.find((item) => item.key === key));
  }
  const upgrades = $derived(rows.filter((row) => row.installed && row.candidates[0]?.key === "site" && !(!row.outdated && row.installed.kind !== row.candidates[0].source.kind)
    && (row.outdated || newer(row.candidates[0].version, row.installed.version))).map((row) => row.id));
  const wanted = $derived([...new Set([...upgrades, ...rows.filter((row) => !row.installed && row.candidates[0]?.key === "site").map((row) => row.id)])]);
  const same = (a: string[]) => a.length === selectedLocal.length && a.every((id) => selectedLocal.includes(id)) && !selectedMods.length && !remove.length;
  const platformTone = $derived(platform === "Keep" ? "idle" : platform === "Downgrade" ? "warn" : "live");
</script>

{#snippet origin(to: Candidate, named: boolean)}
  {#if named}<a class="repo" href={to.source.href} target="_blank" rel="noopener" title={to.source.repository} aria-label={`Source: ${to.source.repository}`}><Icon name="github" size={16} /></a>
  {:else}<a class="from {to.source.kind}" href={to.source.href} target="_blank" rel="noopener" title={to.source.repository}>{SOURCE_LABELS[to.source.kind]}</a>{/if}
{/snippet}

<div class="tools">
  <p class="legend"><span class="from original">Original</span> as tinkerglass-org released it. <span class="from fork">Fork</span> the same mod with changes made for this site.</p>
  {#if preset && !everything}
    <button class="link" onclick={() => { everything = true; }}>Show all mods</button>
  {:else}
    <div class="seg" role="group" aria-label="Select">
      <button aria-pressed={same([])} {disabled} onclick={() => onselect([])}>None</button>
      {#if installed.length}<button aria-pressed={!!upgrades.length && same(upgrades)} disabled={disabled || !upgrades.length} onclick={() => onselect(upgrades)}>Upgrades{upgrades.length ? ` (${upgrades.length})` : ""}</button>{/if}
      <button aria-pressed={wanted.length !== upgrades.length && same(wanted)} {disabled} onclick={() => onselect(wanted)}>All mods</button>
    </div>
  {/if}
</div>

<div class="rows" role="table" aria-label="Mods">
  <div class="r head" role="row"><span role="columnheader">Mod</span><span role="columnheader">On the goggles</span><span role="columnheader">Available</span><span role="columnheader">What to do</span></div>
  <div class="r" role="row" data-mod="platform">
    <div class="who" role="cell"><Icon name="chip" size={20} /><div><b>tinkerglass</b><span>the platform every mod needs</span></div></div>
    <div class="on" role="cell"><i>On the goggles</i>{installedVersion ?? "Not installed"}</div>
    <div class="to" role="cell"><i>Available</i>{version}</div>
    <div class="do" role="cell"><span class="st {platformTone}">{platform === "Keep" ? "Up to date" : platform === "Switch" ? "Another build, comes with any change" : `${platform}, comes with any change`}</span></div>
  </div>
  {#each shown as row (row.id)}
    {@const choice = choiceOf(row)}
    {@const to = candidateOf(row)}
    {@const needs = neededBy(row.id)}
    {@const verb = to ? verbFor(row.installed, to) : null}
    <div class="r" role="row" class:changed={choice === "change" || choice === "build"} class:gone={choice === "uninstall"} data-mod={row.id}>
      <div class="who" role="cell"><Icon name={modIcon(row.id)} size={20} /><div><b>{row.name}</b><span>{plain(tagline(row))}</span></div></div>
      <div class="on" role="cell"><i>On the goggles</i>
        {#if row.installed}<span>{row.installed.version}</span>{#if row.installed.kind}<span class="small muted">{SOURCE_LABELS[row.installed.kind]}</span>{/if}
        {:else}<span class="muted">Not installed</span>{/if}</div>
      <div class="to" role="cell"><i>Available</i>
        {#if to}
          {#if row.candidates.length > 1}
            <select aria-label={`Version of ${row.name}`} value={to.key} {disabled} onchange={(e) => pick(row, e.currentTarget.value)}>
              {#each row.candidates as item (item.key)}<option value={item.key}>{item.version} {SOURCE_LABELS[item.source.kind].toLowerCase()}</option>{/each}
            </select>
          {:else}<span>{to.version}</span>{/if}
          {@render origin(to, row.candidates.length > 1)}
          {#if to.key === "site" && to.source.kind !== "original" && forkNote(row.id)}<span class="small muted note-line">{forkNote(row.id)}</span>{/if}
        {:else}<span class="muted">Not on this site</span>{/if}</div>
      <div class="do" role="cell">
        <div class="seg" role="group" aria-label={`What to do with ${row.name}`}>
          {#if row.installed}
            <button aria-pressed={choice === "keep"} disabled={disabled || row.outdated} onclick={() => onkeep(row.id)}>Keep</button>
          {:else}
            <button aria-pressed={choice === "skip"} disabled={disabled || !!needs.length} onclick={() => onkeep(row.id)}>Skip</button>
          {/if}
          {#if verb && (verb !== "Reinstall" || row.outdated || choice === "change")}<button class:warn={verb === "Downgrade"} aria-pressed={choice === "change"} {disabled} onclick={() => put(row, to)}>{verb}</button>{/if}
          {#if row.installed}<button class="bad" aria-pressed={choice === "uninstall"} disabled={disabled || !!needs.length} onclick={() => onremove(row.id)}>Uninstall</button>{/if}
        </div>
        {#if choice === "build"}<span class="small muted">GitHub build chosen below</span>
        {:else if needs.length}<span class="small muted">{needs.join(", ")} {needs.length === 1 ? "needs" : "need"} it</span>
        {:else if row.outdated}<span class="small muted">Too old to stay as it is</span>{/if}
      </div>
    </div>
  {/each}
  {#each settings as item (item.key)}
    <div class="r changed" role="row" data-setting={item.key}>
      <div class="who" role="cell"><Icon name="settings" size={20} /><div><b>{item.label}</b><span>{item.mod} setting</span></div></div>
      <div class="on" role="cell"></div>
      <div class="to" role="cell"><i>Value</i>{item.value}</div>
      <div class="do" role="cell"><span class="st live">Set</span></div>
    </div>
  {/each}
</div>
{#if offline}<p class="pf">Releases of the originals could not be loaded, so only this site's builds are listed.</p>{/if}

<style>
  .tools { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 10px 20px; padding: 12px 20px; border-bottom: 1px solid var(--line); }
  .legend { margin: 0; font-size: 13px; color: var(--muted); display: flex; flex-wrap: wrap; align-items: center; gap: 4px 8px; }
  .from { padding: 1px 8px; border-radius: 999px; font-size: 12px; font-weight: 650; white-space: nowrap; text-decoration: none; border: 1px solid var(--line-strong); color: var(--muted); }
  .from.fork { border-color: transparent; background: var(--accent-soft); color: var(--accent); }
  .repo { display: inline-flex; padding: 6px; margin: -6px 0; color: var(--muted); }
  .repo:hover { color: var(--ink); }
  a.from:hover { text-decoration: underline; }
  .r { display: grid; grid-template-columns: minmax(190px, 1.25fr) minmax(110px, 0.7fr) minmax(190px, 1.25fr) 280px; gap: 6px 18px; align-items: center;
    padding: 11px 20px; border-bottom: 1px solid var(--line); }
  .head { padding-block: 8px; background: var(--surface-2); font: 650 12px/1.3 var(--f-ui); letter-spacing: 0.04em; text-transform: uppercase; color: var(--muted); }
  .changed { background: color-mix(in srgb, var(--accent-soft) 45%, transparent); box-shadow: inset 3px 0 var(--accent); }
  .gone { background: color-mix(in srgb, var(--bad-soft) 60%, transparent); box-shadow: inset 3px 0 var(--bad); }
  .gone .who b { text-decoration: line-through; }
  .who { display: flex; align-items: center; gap: 12px; min-width: 0; }
  .who > :global(svg) { flex: none; color: var(--accent); }
  .who b { display: block; color: var(--ink); }
  .who span { display: block; font-size: 12.5px; color: var(--muted); }
  .on, .to { display: flex; flex-wrap: wrap; align-items: center; gap: 3px 8px; min-width: 0; font-size: 14px; overflow-wrap: anywhere; font-variant-numeric: tabular-nums; }
  .on i, .to i { display: none; }
  .note-line { flex-basis: 100%; }
  .to select { width: auto; max-width: 100%; min-height: 34px; padding-block: 4px; font-size: 13.5px; }
  .do { display: grid; justify-items: end; gap: 4px; text-align: right; }
  .do .st { white-space: normal; }
  .seg button { min-height: 34px; padding-inline: 13px; }
  .seg button.warn[aria-pressed="true"] { background: var(--warn); color: var(--bg); }
  .seg button.bad[aria-pressed="true"] { background: var(--bad); color: var(--bg); }
  @media (max-width: 900px) {
    .head { display: none; }
    .r { grid-template-columns: minmax(0, 0.8fr) minmax(0, 1.2fr); gap: 8px 14px; align-items: start; padding-inline: 14px; }
    .who, .do { grid-column: 1 / -1; }
    .do { justify-items: start; text-align: left; }
    .on i, .to i { display: block; flex-basis: 100%; font: 400 12px/1.3 var(--f-ui); color: var(--muted); }
    .tools { padding-inline: 14px; }
  }
</style>
