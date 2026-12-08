<script lang="ts">
  import { app, type MarketplacePreview } from "#web/app.svelte.ts";
  import { fitsRamInstall } from "#core/plan.ts";
  import AddRepository from "./AddRepository.svelte";
  import ModCatalog from "./ModCatalog.svelte";
  import ExperimentalWarning from "./ExperimentalWarning.svelte";
  import ModReview from "./ModReview.svelte";

  let sources = $state<string[]>([]);
  let selectedTags = $state<Record<string, string>>({});
  let files = $state<File[]>([]);
  let remove = $state<string[]>([]);
  let updates = $state(false);
  let busy = $state(false);
  let adding = $state(false);
  let error = $state("");
  let catalogRevision = $state(0);
  let preview = $state<MarketplacePreview | null>(null);
  const installed = $derived((app.status?.mods ?? []).filter((mod) => mod.kind !== "core"));

  function toggleSource(url: string, tag?: string) {
    if (sources.includes(url)) {
      sources = sources.filter((source) => source !== url);
      const { [url]: _removed, ...remaining } = selectedTags;
      selectedTags = remaining;
    } else {
      sources = [...sources, url];
      if (tag) selectedTags = { ...selectedTags, [url]: tag };
    }
    preview = null;
  }
  function addSource(url: string, tag: string) {
    sources = [...sources, url];
    selectedTags = { ...selectedTags, [url]: tag };
    preview = null;
    catalogRevision++;
  }
  function selectVersion(url: string, tag: string) {
    selectedTags = { ...selectedTags, [url]: tag };
    preview = null;
  }
  async function prepare() {
    busy = true; error = ""; preview = null;
    try { preview = await app.previewMarketplace(sources, remove, updates, files, selectedTags); }
    catch (e) { error = e instanceof Error ? e.message : String(e); }
    finally { busy = false; catalogRevision++; }
  }
  function apply(ram: boolean) {
    if (!preview) return;
    const selected = preview.prepared.plan.mods.filter((mod) => !mod.manifest.id.startsWith("core."))
      .map((mod) => mod.manifest.id);
    void app.install(selected, { ram, marketplace: preview });
  }
</script>

<div class="install-page">
  <header class="card intro">
    <span class="eyebrow">Mod marketplace</span>
    <div class="row between">
      <h2>Install mods</h2>
      {#if app.status?.installed}<button class="ghost" onclick={() => { app.screen = "overview"; }} disabled={!!app.busy}>Cancel</button>{/if}
    </div>
    <p class="muted">Choose mods, then preview your changes before installing or trying them.</p>
    {#if !app.status?.installed}<ExperimentalWarning />{/if}
    {#if app.legacy?.running}
      <p class="note warn" role="alert">natartos is running. Restart the goggles before installing.</p>
    {:else if app.legacy?.present}
      <p class="note plain">Installing replaces natartos. A temporary install leaves it alone.</p>
    {/if}
    <p class="small muted">Mods run with device privileges. Check each repository or ZIP before installing. Settings and data are preserved.</p>
  </header>

  <section class="section" aria-labelledby="marketplace-heading">
    <div class="section-heading">
      <div><h3 id="marketplace-heading">Available mods</h3><p class="small muted">Browse remote mods or add your own.</p></div>
      {#if sources.length}<span class="pill accent">{sources.length} selected</span>{/if}
    </div>
    <ModCatalog onselect={toggleSource} onversion={selectVersion} {selectedTags} disabled={busy || adding || updates} selected={sources} revision={catalogRevision} />
  </section>

  <AddRepository {sources} disabled={busy || !!app.busy || updates} onadd={addSource} onremove={toggleSource} onbusychange={(value) => { adding = value; }} />

  <section class="card options" aria-labelledby="zip-heading">
    <div>
      <h3 id="zip-heading">Add Mod from ZIP file</h3>
      <p class="small muted">Choose mod release ZIPs not listed above.</p>
    </div>
    <label class="source-input">Mod ZIP files
      <input type="file" accept=".zip,application/zip" multiple disabled={busy || adding || updates}
        onchange={(e) => { files = Array.from(e.currentTarget.files ?? []); preview = null; }} />
    </label>
  </section>

  <section class="card options" aria-labelledby="changes-heading">
    <div><h3 id="changes-heading">Manage installed mods</h3><p class="small muted">Update existing sources or select mods to remove.</p></div>
    <label class="check"><input type="checkbox" bind:checked={app.allowUnattested} onchange={() => { preview = null; }} disabled={busy || adding} />
      Allow mods without a valid GitHub attestation (not recommended)</label>
    <label class="check"><input type="checkbox" bind:checked={updates} onchange={() => { preview = null; }} disabled={busy || adding || !!sources.length || !!files.length} /> Update installed sources</label>
    {#if installed.length}
      <p class="small muted">Legacy mods need an explicit repository URL, ZIP, or removal.</p>
      <div class="remove-list">
        {#each installed as mod (mod.id)}
          <label class="check"><input type="checkbox" checked={remove.includes(mod.id)} disabled={busy || adding}
            onchange={(e) => { remove = e.currentTarget.checked ? [...remove, mod.id] : remove.filter((id) => id !== mod.id); preview = null; }} />
            Remove {mod.id} {mod.version}</label>
        {/each}
      </div>
    {/if}
  </section>

  <section class="card options" aria-labelledby="review-heading">
    <div><h3 id="review-heading">Review changes</h3><p class="small muted">Check the exact plan before anything is installed.</p></div>
    <div><button class="primary" onclick={prepare} disabled={busy || adding || !!app.busy}>Preview changes</button></div>
    {#if error}<p role="alert">{error}</p>{/if}
    {#if preview}
    <ModReview prepared={preview.prepared} />
    <p class="small muted">Installation uses the releases and ZIPs prepared for this preview.</p>
    <p class="small">Boot start: {preview.bootStart ? "keep armed on persistent install" : "off"}; temporary installs never arm boot start.</p>
    {#if preview.snapshot?.ram}<p role="alert">End the temporary install and preview again before installing persistently.</p>{/if}
    {#if !fitsRamInstall(preview.prepared.plan)}<p role="alert">This plan exceeds the RAM install size limit.</p>{/if}
    <div class="row">
      <button onclick={() => apply(false)} disabled={busy || adding || !!app.busy || !!app.legacy?.running || !!preview.snapshot?.ram}>Install this plan</button>
      <button onclick={() => apply(true)} disabled={busy || adding || !!app.busy || !!app.legacy?.running || !fitsRamInstall(preview.prepared.plan)}>Try until restart</button>
    </div>

    {/if}
  </section>
</div>

<style>
  .install-page, .section { display: grid; gap: 18px; min-width: 0; }
  .intro, .options { gap: 14px; }
  .section-heading { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 10px; }
  .section-heading p, .options h3 + p { margin-top: 5px; }
  .source-input { display: grid; gap: 6px; min-width: 0; font-weight: 620; }
  input[type="file"] { width: 100%; min-width: 0; }
  .remove-list { display: grid; gap: 6px; }
</style>
