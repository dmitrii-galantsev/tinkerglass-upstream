<script lang="ts">
  import { onDestroy, onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { app, localMods, type MarketplacePreview } from "#web/app.svelte.ts";
  import { isCore, isExperimental, requiredIds } from "#core/mod/manifest.ts";
  import { device } from "#core/contract.ts";
  import { IS_STACK, tagline } from "#web/stack.ts";
  import { canPersistStack, stackChoices, stackLocalMods, toggleBundle, withBundleDependencies } from "#web/stack-install.ts";
  import { fitsRamInstall } from "#core/plan.ts";
  import { buildLabel } from "#core/mod/builds.ts";
  import type { KnownMod } from "#core/mod/proxy.ts";
  import type { InstalledMods } from "#core/mod/installed.ts";
  import {
    DEFAULT_MODS,
    addBuildSelection,
    buildSelectionKey,
    compatibleManifest,
    dropBuildsForMod,
    isLegacyMod,
    marketplaceSelection,
    modSelectionKey,
    modVariantKey,
    removeBuildSelection,
    setPlatformMods,
    type SelectedBuild,
  } from "#web/mod-catalog.ts";
  import AddFromGitHub from "./AddFromGitHub.svelte";
  import ModCatalog from "./ModCatalog.svelte";
  import ErrorNote from "./ErrorNote.svelte";
  import ExperimentalWarning from "./ExperimentalWarning.svelte";
  import ModReview from "./ModReview.svelte";
  import UsbClaimNote from "./UsbClaimNote.svelte";

  let selectedMods = $state<KnownMod[]>([]);
  let selectedLocal = $state<string[]>([]);
  let builds = $state<SelectedBuild[]>([]);
  let files = $state<File[]>([]);
  let remove = $state<string[]>([]);
  let busy = $state(false);
  let adding = $state(false);
  let error = $state("");
  let notice = $state("");
  let catalogRevision = $state(0);
  let preview = $state<MarketplacePreview | null>(null);
  let snapshot = $state<InstalledMods | null>(null);
  let snapshotLoading = $state(true);
  let snapshotError = $state("");
  let browse = $state(!IS_STACK);
  const installed = $derived(snapshot?.mods ?? []);
  const bundled = $derived(IS_STACK && app.bundle ? stackChoices(app.bundle) : []);
  const requested = $derived(withBundleDependencies(bundled, selectedLocal, [
    ...installed.map((mod) => mod.id), ...selectedMods.map((mod) => mod.id), ...remove,
  ]));
  const installedIds = $derived(installed.map((mod) => mod.id));
  const buildLabels = $derived(Object.fromEntries(
    (preview?.builds ?? []).filter((build) => build.modId).map((build) => [build.modId!, build.label]),
  ));
  const platformBuildInfo = $derived.by(() => {
    const build = preview?.builds.find((item) => item.modId === null);
    return build ? { label: build.label, runUrl: build.runUrl, sha256: build.sha256 } : undefined;
  });
  const locals = $derived(IS_STACK ? stackLocalMods(app.bundle) : localMods.map(({ id, directory }) => ({
      id,
      directory,
      manifest: app.bundle?.meta.mods.find((mod) => mod.manifest.id === id)
        ?.manifest,
    })));
  const selected = $derived(selectedMods.map(modSelectionKey));
  const selectedVariants = $derived(
    Object.fromEntries(
      selectedMods.map((mod) => [modSelectionKey(mod), modVariantKey(mod)]),
    ),
  );
  const sources = $derived([
    ...new Set(selectedMods.map((mod) => mod.source.url)),
  ]);

  async function loadInstalled() {
    snapshotLoading = true;
    snapshotError = "";
    try {
      if (IS_STACK) await app.loadBundle();
      snapshot = await app.installedSnapshot();
      notice = "";
      const trial = app.platformTrial;
      if (trial && snapshot?.ram && snapshot.version === trial.build.platform!.version) {
        const key = buildSelectionKey(trial.build);
        if (!builds.some((item) => item.key === key)) {
          const selection: SelectedBuild = {
            key, build: trial.build, ...(trial.pull ? { pull: trial.pull } : {}),
            label: buildLabel(trial.build, trial.pull), mods: trial.mods,
          };
          builds = [...builds.filter((item) => item.build.kind !== "platform"), selection];
        }
      } else if (trial) {
        app.platformTrial = null;
      }
      if (snapshot?.ram && !app.platformTrial && /-pr-\d+-[0-9a-f]{7}$/.test(snapshot.version)) {
        const site = (await app.loadBundle().catch(() => null))?.meta.version;
        if (site !== snapshot.version)
          notice = `The goggles run a temporary platform ${snapshot.version}; this plan replaces it with ${site ? `the site's ${site}` : "the site's platform"}. Paste the PR again to keep it.`;
      }
    } catch (e) {
      snapshotError = e instanceof Error ? e.message : String(e);
    } finally {
      snapshotLoading = false;
    }
  }
  onMount(() => {
    void loadInstalled();
    if (!IS_STACK && localMods.length) void app.loadBundle().catch(() => {});
  });
  onDestroy(() => {
    void app.releaseMarketplace();
  });

  function toggleMod(mod: KnownMod, isSelected: boolean) {
    if (IS_STACK && isSelected && selectedMods.some((item) => item.id === mod.id)) {
      keepVersion(mod.id);
      return;
    }
    const next = marketplaceSelection(
      mod,
      isSelected,
      installed,
      selectedMods,
      remove,
    );
    selectedMods = next.requests;
    remove = next.removed;
    selectedLocal = selectedLocal.filter((id) => id !== mod.id);
    const dropped = dropBuildsForMod({ selectedMods, selectedLocal, remove, builds }, mod.id);
    builds = dropped.builds;
    preview = null;
  }
  function toggleLocal(id: string) {
    if (IS_STACK) {
      const next = toggleBundle(id, selectedLocal, remove);
      selectedLocal = next.selected;
      remove = next.removed;
      selectedMods = selectedMods.filter((item) => item.id !== id);
      preview = null;
      error = "";
      return;
    }
    const wasSelected = selectedLocal.includes(id);
    selectedLocal = wasSelected
      ? selectedLocal.filter((item) => item !== id)
      : [...selectedLocal, id];
    selectedMods = selectedMods.filter((item) => item.id !== id);
    remove =
      wasSelected && installed.some((item) => item.id === id)
        ? [...new Set([...remove, id])]
        : remove.filter((item) => item !== id);
    const dropped = dropBuildsForMod({ selectedMods, selectedLocal, remove, builds }, id);
    builds = dropped.builds;
    preview = null;
  }
  function selectVersion(mod: KnownMod) {
    const key = modSelectionKey(mod);
    const previous = installed.find(
      (item) =>
        item.id === mod.id && item.release?.identity.source === mod.source.url,
    );
    if (
      selected.includes(key) ||
      (previous && !remove.includes(mod.id) && !selectedLocal.includes(mod.id))
    ) {
      selectedMods = selectedMods.filter((item) => item.id !== mod.id);
      if (
        !previous?.release ||
        previous.release.identity.tag !== mod.tag ||
        previous.release.identity.sha256 !== mod.sha256
      )
        selectedMods = [...selectedMods, mod];
    }
    if (selectedMods.some((item) => item.id === mod.id)) {
      const dropped = dropBuildsForMod({ selectedMods, selectedLocal, remove, builds }, mod.id);
      builds = dropped.builds;
      selectedMods = dropped.selectedMods;
      selectedLocal = dropped.selectedLocal;
      remove = dropped.remove;
    }
    preview = null;
  }
  function addMods(mods: KnownMod[]) {
    let state = { selectedMods, selectedLocal, remove, builds };
    for (const mod of mods) {
      state = {
        selectedMods: [...state.selectedMods.filter((item) => item.id !== mod.id), mod],
        selectedLocal: state.selectedLocal.filter((id) => id !== mod.id),
        remove: state.remove.filter((id) => id !== mod.id),
        builds: state.builds,
      };
      state = dropBuildsForMod(state, mod.id);
    }
    selectedMods = state.selectedMods;
    selectedLocal = state.selectedLocal;
    remove = state.remove;
    builds = state.builds;
    preview = null;
    catalogRevision++;
  }
  function addBuild(selection: SelectedBuild) {
    const state = addBuildSelection({ selectedMods, selectedLocal, remove, builds }, selection);
    selectedMods = state.selectedMods;
    selectedLocal = state.selectedLocal;
    remove = state.remove;
    builds = state.builds;
    preview = null;
  }
  function removeBuild(key: string) {
    const item = builds.find((build) => build.key === key);
    if (item?.build.kind === "platform" && app.platformTrial &&
        buildSelectionKey(app.platformTrial.build) === key) app.platformTrial = null;
    const state = removeBuildSelection({ selectedMods, selectedLocal, remove, builds }, key);
    selectedMods = state.selectedMods;
    selectedLocal = state.selectedLocal;
    remove = state.remove;
    builds = state.builds;
    preview = null;
  }
  function buildMods(key: string, mods: string[]) {
    const state = setPlatformMods({ selectedMods, selectedLocal, remove, builds }, key, mods);
    selectedMods = state.selectedMods;
    selectedLocal = state.selectedLocal;
    remove = state.remove;
    builds = state.builds;
    preview = null;
  }
  function removeSource(url: string) {
    selectedMods = selectedMods.filter((mod) => mod.source.url !== url);
    preview = null;
  }
  function keepVersion(id: string) {
    selectedMods = selectedMods.filter((mod) => mod.id !== id);
    selectedLocal = selectedLocal.filter((item) => item !== id);
    remove = remove.filter((item) => item !== id);
    preview = null;
    error = "";
  }
  function changeInstalled(id: string, removing: boolean) {
    keepVersion(id);
    if (removing) remove = [...remove, id];
  }
  async function prepare() {
    busy = true;
    error = "";
    preview = null;
    try {
      preview = await app.previewMarketplace(
        selectedMods,
        remove,
        files,
        snapshot,
        requested,
        builds,
      );
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      busy = false;
      catalogRevision++;
    }
  }
  function apply(ram: boolean) {
    if (!preview) return;
    const selected = preview.prepared.plan.mods
      .filter((mod) => !mod.manifest.id.startsWith("core."))
      .map((mod) => mod.manifest.id);
    void app.install(selected, {
      ram,
      marketplace: preview,
      downgrade: !!preview.downgrade,
    });
  }
</script>

<div class="install-page">
  <header class="card intro">
    <div class="heading">
      <span class="eyebrow">{IS_STACK ? "Preview build" : "Marketplace"}</span>
      <h2>{installed.length ? "Install or remove mods" : "Install mods"}</h2>
      <p class="muted">
        {IS_STACK ? "Choose the builds to add or replace. Installed mods stay unless you remove or replace them. Review the plan before installing." : "Check mods to install or keep them, uncheck installed mods to remove them, then review the plan."}
      </p>
    </div>
    {#if !app.status?.installed}<ExperimentalWarning />{/if}
    {#if app.legacy?.running}
      <p class="note warn" role="alert">
        natartos is running. Restart the goggles before installing.
      </p>
    {:else if app.legacy?.present}
      <p class="note plain">
        Installing replaces natartos. A temporary install leaves it alone.
      </p>
    {/if}
    <p class="note info">
      Mods run with device privileges. Check each repository, build or ZIP before
      installing. Settings and data are kept.
    </p>
    {#if notice}<p class="note warn">{notice}</p>{/if}
  </header>

  <section class="section" aria-labelledby="marketplace-heading">
    <div class="section-heading">
      <h3 id="marketplace-heading">Available mods</h3>
    </div>
    {#if !IS_STACK}<p class="small muted">
      Click on a title for details and manifest.
    </p>{/if}
    {#if !IS_STACK && installed.some(isLegacyMod)}
      <p class="note info">
        Some installed mods predate the marketplace. Each one is selected with
        the release of the same mod and will be migrated to it; unselect a mod
        to remove it instead.
      </p>
    {/if}
    {#if snapshotLoading}<p class="small muted" role="status">
        Loading installed mods…
      </p>
    {:else if snapshotError}<ErrorNote
        title="Could not read the installed mods"
        text={snapshotError}
        onretry={loadInstalled}
      />
    {:else}
      {#if IS_STACK}
        <section class="card options" aria-label="Site bundle">
          <h3>From this site</h3>
          {#each bundled as { manifest } (manifest.id)}
            {@const compatible = compatibleManifest(manifest, device.platform, app.fw?.version ?? "", false, app.bundle?.meta.sdk)}
            {@const prior = installed.find((mod) => mod.id === manifest.id)}
            {@const dependencies = requiredIds(manifest).filter((id) => !isCore(id))}
            {@const included = requested.includes(manifest.id) && !selectedLocal.includes(manifest.id)}
            <label class="bundle-choice">
              <input type="checkbox" aria-label={`Use bundled ${manifest.name}`} aria-describedby={`bundle-${manifest.id}`}
                checked={requested.includes(manifest.id)} disabled={included || !compatible || busy || adding}
                onchange={() => toggleLocal(manifest.id)} />
              <span class="heading" id={`bundle-${manifest.id}`}>
                <strong>{manifest.name} {manifest.version}{isExperimental(manifest) ? " (experimental)" : ""}</strong>
                <span class="small muted">{tagline(manifest)}{prior ? `. Replaces installed ${prior.version} if different.` : ""}</span>
                {#if !compatible}<span class="small">Unavailable for this firmware or SDK.</span>{/if}
                {#if included}<span class="small">Included as a dependency</span>{/if}
                {#if dependencies.length}<span class="small">Requires: {dependencies.join(", ")}</span>{/if}
                {#if manifest.schema === 3 && manifest.conflicts}
                  {#each Object.entries(manifest.conflicts) as [id, range] (id)}
                    <span class="small">Conflicts with {id}{range === "*" ? "" : ` ${range}`}{installed.some((mod) => mod.id === id) && !remove.includes(id) ? " (installed)" : ""}</span>
                  {/each}
                {/if}
              </span>
            </label>
          {:else}
            <p>This build has no bundled mods.</p>
          {/each}
        </section>
        {#if installed.length}
          <section class="card options" aria-label="Installed mods">
            <h3>On the goggles</h3>
            {#each installed as mod (mod.id)}
              {@const replacement = selectedLocal.includes(mod.id) || selectedMods.some((item) => item.id === mod.id)}
              {@const removing = remove.includes(mod.id)}
              <div class="row between">
                <span class="heading">
                  <strong>{mod.id} {mod.version}</strong>
                  <span class="small muted">{removing ? "Remove" : replacement ? "Replacement selected" : isLegacyMod(mod) ? "Legacy: choose a replacement or remove explicitly" : mod.local ? "Keep installed local build" : "Keep installed release"}</span>
                </span>
                <button disabled={busy || adding} aria-label={`${removing ? "Undo removal of" : replacement ? "Undo replacement of" : "Remove"} ${mod.id}`}
                  onclick={() => changeInstalled(mod.id, !removing && !replacement)}>
                  {removing ? "Undo removal" : replacement ? "Undo replacement" : "Remove"}
                </button>
              </div>
            {/each}
          </section>
        {/if}
        <button aria-expanded={browse} onclick={() => (browse = !browse)} disabled={busy || adding}>
          {browse ? "Hide marketplace" : "Browse marketplace releases"}
        </button>
      {/if}
      {#if browse}
      <ModCatalog
        recommended={IS_STACK || app.status?.installed ? [] : DEFAULT_MODS}
        stackInstall={IS_STACK}
        onselect={toggleMod}
        onversion={selectVersion}
        onkeep={keepVersion}
        {selectedVariants}
        disabled={busy || adding}
        {selected}
        {installed}
        {locals}
        {selectedLocal}
        onselectLocal={toggleLocal}
        removed={remove}
        onselectInstalled={IS_STACK ? undefined : changeInstalled}
        revision={catalogRevision}
      />
      {/if}
    {/if}
  </section>

  <AddFromGitHub
    {sources}
    {builds}
    {installedIds}
    disabled={busy || !!app.busy || snapshotLoading || !!snapshotError}
    onadd={addMods}
    onremove={removeSource}
    onaddbuild={addBuild}
    onremovebuild={removeBuild}
    onbuildmods={buildMods}
    onbusychange={(value) => {
      adding = value;
    }}
  />

  {#if app.allowUntrusted}<section
      class="card options"
      aria-labelledby="zip-heading"
    >
      <div>
        <h3 id="zip-heading">Add Mod from ZIP file</h3>
        <p class="small muted">Choose mod release ZIPs not listed above.</p>
      </div>
      <label class="source-input">
        Mod ZIP files
        <input
          type="file"
          accept=".zip,application/zip"
          multiple
          disabled={busy || adding}
          onchange={(e) => {
            files = Array.from(e.currentTarget.files ?? []);
            preview = null;
          }}
        />
      </label>
    </section>{/if}

  {#if !preview}
    <section class="card options" aria-labelledby="review-heading">
      <div class="heading">
        <span class="eyebrow">Next step</span>
        <h2 id="review-heading">Review changes</h2>
        <p class="small muted">Check the exact plan before anything is installed.</p>
      </div>
      {#if selectedLocal.length}<p class="small muted">
          {IS_STACK ? "These mods come from this site's preview bundle." : "Local checkouts can only be tried until restart."}
        </p>{/if}
      <div class="row">
        <button
          class="primary"
          onclick={prepare}
          disabled={busy ||
            adding ||
            !!app.busy ||
            snapshotLoading ||
            !!snapshotError}
        >
          Preview
        </button>
        {#if app.status?.installed}<button
            class="ghost"
            onclick={() => {
              app.screen = "overview";
              void goto(resolve("/app"));
            }}
            disabled={busy || adding || !!app.busy}
          >
            Cancel
          </button>{/if}
      </div>
      {#if error}<ErrorNote
          title="Could not prepare the preview"
          text={error}
          ondismiss={() => {
            error = "";
          }}
          scroll
        />{/if}
      {#if app.claimError !== null}<UsbClaimNote scroll />{/if}
      {#if app.error}<ErrorNote
          text={app.error}
          ondismiss={() => {
            app.error = null;
          }}
          scroll
        />{/if}
    </section>
  {:else}
    <section class="card options" aria-label="Prepared plan">
      {#if preview.downgrade}
        <p class="note warn" role="alert">
          Platform downgrade: {preview.downgrade.from} → {preview.downgrade.to}.
          Review the retained mods before installing.
        </p>
      {/if}
      <ModReview
        prepared={preview.prepared}
        origins={preview.origins}
        currentOrigins={preview.snapshot?.origins}
        localIds={requested}
        trustedIds={preview.trustedIds}
        {buildLabels}
        platformBuild={platformBuildInfo}
        currentVersion={preview.snapshot?.version ?? null}
        downgrade={!!preview.downgrade}
        endsTry={!IS_STACK && !!preview.snapshot?.ram}
      />
      {#if preview.ramOnly}<p class="small muted">Platform builds can only be tried until restart.</p>{/if}
      <div class="row">
        {#if IS_STACK && !canPersistStack(preview.snapshot)}
          <p class="note warn" role="alert">To install permanently, cancel this preview, end the temporary install in Overview and review the permanent mods first.</p>
        {:else if (!preview.localBuild || IS_STACK) && !preview.ramOnly}<button
            class:primary={!preview.downgrade}
            class:danger={!!preview.downgrade}
            onclick={() => apply(false)}
            disabled={busy ||
              adding ||
              !!app.busy ||
              !!app.legacy?.running}
          >
            {preview.downgrade
              ? "Downgrade permanently"
              : preview.snapshot?.ram
                ? "End try and install this plan"
                : "Install this plan"}
          </button>{/if}
        <button
          onclick={() => apply(true)}
          disabled={busy ||
            adding ||
            !!app.busy ||
            !!app.legacy?.running ||
            !fitsRamInstall(preview.prepared.plan)}
        >
          Try until restart
        </button>
        <button
          class="ghost"
          onclick={() => {
            preview = null;
          }}
          disabled={busy || !!app.busy}
        >
          Cancel
        </button>
      </div>
      {#if !fitsRamInstall(preview.prepared.plan)}<ErrorNote
          title="Too large for a temporary install"
          text="This plan exceeds the RAM install size limit."
        />{/if}
      {#if app.claimError !== null}<UsbClaimNote scroll />{/if}
      {#if app.error}<ErrorNote
          text={app.error}
          ondismiss={() => {
            app.error = null;
          }}
          scroll
        />{/if}
    </section>
  {/if}
</div>

<style>
  .bundle-choice { display: flex; align-items: start; gap: 12px; cursor: pointer; overflow-wrap: anywhere; }
  .bundle-choice:has(:disabled) { cursor: default; opacity: 0.75; }
  .install-page,
  .section {
    display: grid;
    gap: 18px;
    min-width: 0;
  }
  .intro,
  .options {
    gap: 14px;
  }
  .section-heading {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: 10px;
  }
  .options h3 + p {
    margin-top: 5px;
  }
  .heading {
    display: grid;
    gap: 6px;
  }
  .heading p {
    margin: 0;
  }
  .source-input {
    display: grid;
    gap: 6px;
    min-width: 0;
    font-weight: 620;
  }
  input[type="file"] {
    width: 100%;
    min-width: 0;
  }
</style>
