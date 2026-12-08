<script lang="ts">
  import { app, localModIds, localMods, type LocalPreview } from "#web/app.svelte.ts";
  import { device } from "#core/contract.ts";
  import { modMaturity } from "#core/mod/manifest.ts";
  import { compatibleManifest } from "#web/mod-catalog.ts";
  import AddRepository from "./AddRepository.svelte";
  import ExperimentalWarning from "./ExperimentalWarning.svelte";
  import ModCatalog from "./ModCatalog.svelte";
  import ModReview from "./ModReview.svelte";

  const initialBundle = app.bundle;
  let selected = $state(localModIds.filter((id) =>
    initialBundle?.meta.mods.some((mod) => mod.manifest.id === id && modMaturity(mod.manifest) !== "eol" &&
      compatibleManifest(mod.manifest, device.platform, app.fw?.version ?? "")),
  ));
  let sources = $state<string[]>([]);
  let selectedTags = $state<Record<string, string>>({});
  let catalogRevision = $state(0);
  let preview = $state<LocalPreview | null>(null);
  let busy = $state(false);
  let adding = $state(false);
  let error = $state("");
  const locals = $derived(localMods.map(({ id, directory }) => ({
    id, directory, manifest: app.bundle?.meta.mods.find((mod) => mod.manifest.id === id)?.manifest,
  })));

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

  function toggleLocal(id: string) {
    selected = selected.includes(id) ? selected.filter((item) => item !== id) : [...selected, id];
    preview = null;
  }

  async function prepare() {
    busy = true;
    error = "";
    preview = null;
    try { preview = await app.previewLocal(selected, sources, selectedTags); }
    catch (e) { error = e instanceof Error ? e.message : String(e); }
    finally { busy = false; catalogRevision++; }
  }

  function apply() {
    if (!preview) return;
    const mods = preview.prepared.plan.mods.filter((mod) => !mod.manifest.id.startsWith("core."))
      .map((mod) => mod.manifest.id);
    void app.install(mods, { ram: true, local: preview });
  }
</script>

<div class="install-page">
  <header class="card intro">
    <span class="eyebrow">Temporary install</span>
    <div class="row between">
      <h2>Mods</h2>
      {#if app.status?.installed}<button class="ghost" onclick={() => { app.screen = "overview"; }} disabled={!!app.busy}>Cancel</button>{/if}
    </div>
    {#if !app.status?.installed}<ExperimentalWarning />{/if}
    <p class="muted">Mods run with device privileges from RAM until restart. Other installed remote mods are downloaded; ZIP mods are read from the goggles.</p>
    {#if app.legacy?.running}<p class="note warn" role="alert">natartos is running. Restart the goggles before trying mods.</p>{/if}
  </header>

  <section class="section" aria-labelledby="local-heading">
    <div class="section-heading">
      <h3 id="local-heading">Available mods</h3>
      <span class="pill accent">{selected.length + sources.length} selected</span>
    </div>
    <ModCatalog onselect={toggleSource} onversion={selectVersion} {selectedTags} disabled={busy || adding} selected={sources} revision={catalogRevision}
      {locals} selectedLocal={selected} onselectLocal={toggleLocal} />
  </section>

  <AddRepository {sources} disabled={busy || !!app.busy} onadd={addSource} onremove={toggleSource} onbusychange={(value) => { adding = value; }} />

  <section class="card options" aria-labelledby="local-review-heading">
    <div><h3 id="local-review-heading">Review temporary install</h3><p class="small muted">Check the exact plan before trying it on the goggles.</p></div>
    <label class="check"><input type="checkbox" bind:checked={app.allowUnattested} onchange={() => { preview = null; }} disabled={busy || adding} />
      Allow mods without a valid GitHub attestation (not recommended)</label>
    {#if !selected.length}<p class="small muted">Select at least one local mod for a temporary install.</p>{/if}
    <div><button class="primary" onclick={prepare} disabled={busy || adding || !!app.busy || !selected.length}>Preview temporary install</button></div>
    {#if error}<p role="alert">{error}</p>{/if}
    {#if preview}
    <ModReview prepared={preview.prepared} />
    <button onclick={apply} disabled={busy || adding || !!app.busy || !!app.legacy?.running}>Try until restart</button>
    {/if}
  </section>
</div>

<style>
  .install-page, .section { display: grid; gap: 18px; min-width: 0; }
  .intro, .options { gap: 14px; }
  .section-heading { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 10px; }
  .options h3 + p { margin-top: 5px; }
</style>
