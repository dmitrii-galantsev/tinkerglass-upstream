<script lang="ts">
  import { onMount } from "svelte";
  import { extraSources, type ExtraSource } from "#web/extra-sources.ts";
  import { sourceFromInput, loadPreferences, savePreferences, sourceList } from "#web/github-feed.ts";
  import type { BuildKind } from "#core/mod/builds.ts";
  import Icon from "./Icon.svelte";

  let { onchange }: { onchange: (list: ExtraSource[]) => void } = $props();
  const defaults = extraSources();
  let prefs = $state<ReturnType<typeof loadPreferences>>({ added: [], hidden: [] });
  let input = $state("");
  let kind = $state<BuildKind>("mod");
  let error = $state("");
  let saved = $state(true);
  onMount(() => {
    prefs = loadPreferences();
    prefs.added = prefs.added.filter(s => !defaults.some(d => d.repository === s.repository));
    onchange(sourceList(prefs));
  });
  function update() {
    error = "";
    saved = savePreferences(prefs);
    onchange(sourceList(prefs));
  }
  function add(e: SubmitEvent) {
    e.preventDefault();
    try {
      const source = sourceFromInput(input, kind);
      if (sourceList(prefs).some(s => s.repository === source.repository)) throw new Error("Already in your sources.");
      prefs.hidden = prefs.hidden.filter(name => name !== source.repository);
      if (!defaults.some(s => s.repository === source.repository)) prefs.added.push(source);
      input = "";
      update();
    } catch (e) { error = (e as Error).message; }
  }
</script>

<details>
  <summary><Icon name="github" size={16} /> GitHub sources ({sourceList(prefs).length})</summary>
  <p class="small muted">Follow other repositories alongside the marketplace. Adding a source does not trust its code.</p>
  {#each [...defaults, ...prefs.added] as source (source.repository)}
    {@const preset = defaults.some(d => d.repository === source.repository)}
    {@const hidden = prefs.hidden.includes(source.repository)}
    <div class="row between small">
      <span><a href={source.url} target="_blank" rel="noopener">{source.repository}</a> {source.kind}{preset ? " (default)" : ""}</span>
      <button class="link" aria-label={`${preset ? hidden ? "Show" : "Hide" : "Remove"} ${source.repository}`} onclick={() => {
        if (!preset) prefs.added = prefs.added.filter(s => s.repository !== source.repository);
        else prefs.hidden = hidden ? prefs.hidden.filter(r => r !== source.repository) : [...prefs.hidden, source.repository];
        update();
      }}>{preset ? hidden ? "Show" : "Hide" : "Remove"}</button>
    </div>
  {/each}
  <form class="row" onsubmit={add}>
    <input type="text" aria-label="Repository" placeholder="owner/repo or GitHub URL" bind:value={input} required />
    <select aria-label="Repository type" bind:value={kind}><option value="mod">Mod</option><option value="platform">Platform</option></select>
    <button>Add source</button>
  </form>
  {#if error}<p role="alert">{error}</p>{/if}
  {#if !saved}<p role="status">Browser storage is unavailable. Changes last until you leave this page.</p>{/if}
</details>

<style>
  details { min-width: 0; overflow-wrap: anywhere; }
  summary { cursor: pointer; font-weight: 620; }
  summary :global(svg) { vertical-align: -3px; }
  .row, p { margin-top: 8px; }
  input { flex: 1 1 240px; min-width: 0; }
  select { width: auto; }
</style>
