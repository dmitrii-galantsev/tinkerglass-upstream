<script lang="ts">
  import { onDestroy, onMount, tick } from "svelte";
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { app, localMods, type MarketplacePreview } from "#web/app.svelte.ts";
  import { device } from "#core/contract.ts";
  import { IS_STACK } from "#web/stack.ts";
  import { presetOf, stackChoices, stackDefaults, stackLocalMods, toggleBundle, withBundleDependencies } from "#web/stack-install.ts";
  import type { KnownMod } from "#core/mod/proxy.ts";
  import type { InstalledMods } from "#core/mod/installed.ts";
  import {
    DEFAULT_MODS,
    addBuildSelection,
    keepInstalled, chooseReleases, toggleRelease, changeVersion, type TrySelection,
    isLegacyMod,
    needsReplacement,
    localCheckoutSha256,
    modSelectionKey,
    modVariantKey,
    removeBuildSelection,
    setPlatformMods,
    type SelectedBuild,
  } from "#web/mod-catalog.ts";
  import DiscoverBuilds from "./DiscoverBuilds.svelte";
  import SelectedBuilds from "./SelectedBuilds.svelte";
  import OriginLinks from "./OriginLinks.svelte";
  import StackMods from "./StackMods.svelte";
  import type { TryContext } from "#web/try-flow.ts";
  import ModCatalog from "./ModCatalog.svelte";
  import ErrorNote from "./ErrorNote.svelte";
  import ExperimentalWarning from "./ExperimentalWarning.svelte";
  import InstallSpace from "./InstallSpace.svelte";
  import ModReview from "./ModReview.svelte";
  import UsbClaimNote from "./UsbClaimNote.svelte";
  import UsbHeld from "./UsbHeld.svelte";
  import Icon from "./Icon.svelte";
  import { platformVerb, summarize, type Verb } from "#web/stack-plan.ts";

  let selectedMods = $state<KnownMod[]>([]);
  let selectedLocal = $state<string[]>([]);
  let builds = $state<SelectedBuild[]>([]);
  let files = $state<File[]>([]);
  let remove = $state<string[]>([]);
  let busy = $state(false);
  let adding = $state(false);
  let error = $state("");
  let catalogRevision = $state(0);
  let preview = $state<MarketplacePreview | null>(null);
  let snapshot = $state<InstalledMods | null>(null);
  let snapshotLoading = $state(true);
  let snapshotError = $state("");
  let tray = $state(false);
  let review = $state<HTMLElement>();
  let reviewButton = $state<HTMLButtonElement>();
  const buildIds = $derived(builds.flatMap(item => item.build.mod ? [item.build.mod.manifest.id] : item.mods));
  const installed = $derived(snapshot?.mods ?? []);
  const bundled = $derived(IS_STACK && app.bundle ? stackChoices(app.bundle) : []);
  const requested = $derived(withBundleDependencies(bundled, selectedLocal, [
    ...installed.map((mod) => mod.id), ...selectedMods.map((mod) => mod.id), ...remove, ...buildIds,
  ]));
  /** the stack site's table lists these: its own mods and the installed ones */
  const listedIds = $derived([...bundled.map(({ manifest }) => manifest.id), ...installed.map((mod) => mod.id)]);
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
      manifest: app.localBundle?.meta.mods.find((mod) => mod.manifest.id === id)
        ?.manifest,
      sha256: localCheckoutSha256(app.localBundle, id, app.fw?.platform),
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

  const count = $derived(requested.length + selectedMods.length + remove.length + builds.length + files.length);
  const blocked = $derived(busy || adding || !!app.busy || snapshotLoading || !!snapshotError);
  const context = $derived<TryContext>({ sources, builds, installedIds, firmware: app.fw?.version ?? "", platform: app.fw?.platform,
    sdk: app.bundle?.meta.sdk ?? device.sdk, allowUntrusted: app.allowUntrusted, addMods, addBuild,
    busy: value => { adding = value; },
  });

  const preset = app.preset;
  // set once, then the list is the user's
  let seeded = false;
  function seed() {
    if (!IS_STACK || seeded || !app.bundle) return;
    seeded = true;
    ({ selected: selectedLocal, remove } = stackDefaults(bundled, installed, preset));
    // an older site offers no upgrades: only what cannot stay is chosen
    if (!preset && platformVerb(app.bundle, snapshot, app.status?.mods) === "Downgrade")
      selectedLocal = selectedLocal.filter((id) => installed.some((mod) => mod.id === id && needsReplacement(mod)));
  }
  const platform = $derived(app.bundle && platformVerb(app.bundle, snapshot, app.status?.mods));
  let verbs = $state<(Verb | "Uninstall")[]>([]);
  // a newer platform alone is a change too; another one comes only with a mod that was chosen
  const changing = $derived(verbs.length > 0 || platform === "Upgrade");
  const summary = $derived(verbs.length ? summarize(verbs) : platform === "Upgrade" ? "Upgrade tinkerglass" : "Nothing selected");
  /** the link's mods are on the goggles and stay: only its settings are left to save */
  const presetInstalled = $derived(!!preset && !changing && preset.mods.every((id) => installedIds.includes(id)));
  async function installAll() {
    await prepare();
    if (preview && !preview.downgrade) install();
  }

  async function loadInstalled() {
    snapshotLoading = true;
    snapshotError = "";
    try {
      if (IS_STACK) await app.loadBundle();
      snapshot = await app.installedSnapshot();
      seed();
      // a plan is only valid for the installed mods it was prepared for
      preview = null;
    } catch (e) {
      snapshotError = e instanceof Error ? e.message : String(e);
    } finally {
      snapshotLoading = false;
    }
  }
  // a rebuild while the page is open shows when the user comes back to it
  const loadLocalMods = (ifChanged = false) => {
    if (!IS_STACK && localMods.length) void app.loadLiveBundle(ifChanged).catch(() => {});
  };
  onMount(() => {
    void loadInstalled();
    loadLocalMods();
  });
  onDestroy(() => {
    void app.releaseMarketplace();
  });

  function selection(): TrySelection { return { selectedMods, selectedLocal, remove, builds }; }
  function update(next: TrySelection) {
    ({ selectedMods, selectedLocal, remove, builds } = next);
    preview = null;
    error = "";
  }
  function toggleMod(mod: KnownMod, isSelected: boolean) {
    update(toggleRelease(selection(), installed, mod, isSelected, IS_STACK));
  }
  function toggleLocal(id: string) {
    const next = toggleBundle(id, selectedLocal, remove);
    const removing = !IS_STACK && selectedLocal.includes(id) && installedIds.includes(id);
    update({ ...keepInstalled(selection(), id, removing), selectedLocal: next.selected });
  }
  function selectVersion(mod: KnownMod) { update(changeVersion(selection(), installed, mod)); }
  function addMods(mods: KnownMod[]) {
    tray = true;
    update(chooseReleases(selection(), mods));
    catalogRevision++;
  }
  function addRelease(mod: KnownMod) { update(chooseReleases(selection(), [mod])); }
  function addBuild(build: SelectedBuild) {
    tray = true;
    update(addBuildSelection(selection(), build));
  }
  function removeBuild(key: string) {
    update(removeBuildSelection(selection(), key));
  }
  function buildMods(key: string, mods: string[]) { update(setPlatformMods(selection(), key, mods)); }
  function removeSource(url: string) { update({ ...selection(), selectedMods: selectedMods.filter(m => m.source.url !== url) }); }
  function keepVersion(id: string) { update(keepInstalled(selection(), id)); }
  function changeInstalled(id: string, removing: boolean) { update(keepInstalled(selection(), id, removing)); }
  async function prepare() {
    busy = true;
    error = "";
    preview = null;
    const chosen = selectedMods, removals = remove, chosenFiles = files, installed = snapshot, local = requested, chosenBuilds = builds;
    try {
      const ready = await app.previewMarketplace(chosen, removals, chosenFiles, installed, local, chosenBuilds);
      // a selection that changed while it ran makes this review stale
      if (chosen !== selectedMods || removals !== remove || chosenFiles !== files || installed !== snapshot || local !== requested || chosenBuilds !== builds) return;
      preview = ready;
      await tick();
      review?.focus();
      review?.scrollIntoView({ block: "start" });
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      busy = false;
      if (!preview) catalogRevision++;
    }
  }
  function install() {
    if (!preview) return;
    const selected = preview.prepared.plan.mods
      .filter((mod) => !mod.manifest.id.startsWith("core."))
      .map((mod) => mod.manifest.id);
    // whatever happened, a plan is prepared again for the goggles as they are now
    void app.install(selected, {
      marketplace: preview,
      downgrade: !!preview.downgrade,
    }).then((ok) => { if (ok && !app.error && !selectedMods.some((mod) => preset?.mods.includes(mod.id))) return applyPreset(); }).finally(() => {
      preview = null;
    });
  }
  async function applyPreset() {
    if (!preset || !await app.applyPreset(preset)) return;
    app.screen = "overview";
    // a reload does not ask for the setup again
    if (presetOf(new URL(location.href))) await goto(resolve("/app"), { replaceState: true });
  }
</script>

<svelte:window onfocus={() => loadLocalMods(true)} />

<div class="install-page">
  <header class="heading">
    <div class="row between">
      <h2>Mods and builds</h2>
      <div class="row small muted">
        {app.pairName ? `${app.pairName} · ` : ""}Firmware {app.fw?.version ?? "unknown"} · SDK {context.sdk}
        <button class="link" onclick={app.disconnect} disabled={blocked}>Switch goggles</button>
      </div>
    </div>
    {#if !app.status?.installed}<ExperimentalWarning />{/if}
    <p class="small muted">Mods run with device privileges. Check each source before installing. Settings and data are kept.</p>
  </header>
  {#if IS_STACK && app.bundle && !snapshotLoading && !snapshotError}
    <section class="panel plan1" aria-labelledby="h-plan1" hidden={!!preview}>
      <div class="ph"><h2 id="h-plan1">{preset?.name ?? "Choose your mods"}</h2></div>
      {#if platform === "Downgrade"}
        <p class="note warn"><strong>Your goggles run a newer build than this site.</strong> Installing anything from here also takes tinkerglass back to {app.bundle.meta.version}.</p>
      {/if}
      <StackMods {bundled} {installed} {preset} {requested} {selectedLocal} {selectedMods} {remove} {buildIds} platform={platform || "Switch"}
        version={app.bundle.meta.version} installedVersion={snapshot?.version ?? null} disabled={blocked || !!preview} bind:verbs
        onsite={(id) => update({ ...keepInstalled(selection(), id), selectedLocal: [...selectedLocal.filter((item) => item !== id), id] })}
        onrelease={(mod) => addRelease(mod)} onkeep={keepVersion} onremove={(id) => changeInstalled(id, true)}
        onselect={(ids) => update({ selectedMods: [], selectedLocal: ids, remove: [], builds })} />
      {#if preset}<p class="pf">The picture profile is experimental. Change it any time in Analog FPV's settings, under Picture.</p>{/if}
    </section>
  {/if}
  <div hidden={!!preview}>
  <details class="custom" open={!IS_STACK || !!snapshotError}>
  <summary>{IS_STACK ? "More mods, from other people and from GitHub builds" : "Mods"}</summary>
  <section class="section" aria-label="Available mods">
    {#if installed.some((mod) => mod.incompatible)}
      <p class="note warn">
        {installed.filter((mod) => mod.incompatible).map((mod) => `${mod.id} ${mod.version}`).join(", ")}
        {installed.filter((mod) => mod.incompatible).length === 1 ? "was" : "were"} built for another tinkerglass version
        and cannot stay installed. Each one is selected with its current marketplace release; one without a release is
        removed.
      </p>
    {/if}
    {#if !IS_STACK && installed.some(isLegacyMod)}
      <p class="note info">
        Some installed mods predate the marketplace. Each one is selected with
        the release of the same mod and will be migrated to it; unselect a mod
        to remove it instead.
      </p>
    {/if}
    {#if localMods.length && app.live.error}<ErrorNote
        title="Could not load the local mods"
        text={app.live.error}
        onretry={() => loadLocalMods()}
      />{/if}
    {#if snapshotLoading}<p class="small muted" role="status">
        Loading installed mods…
      </p>
    {:else if snapshotError}<ErrorNote
        title="Could not read the installed mods"
        text={snapshotError}
        onretry={loadInstalled}
      />
    {:else}
      <DiscoverBuilds {context} disabled={blocked} hasLocal={!IS_STACK && !!locals.length}>
        {#snippet zip()}
          {#if app.allowUntrusted || files.length}
            <details><summary>Mod ZIP files</summary>
              {#key files}<input type="file" aria-label="Mod ZIP files" accept=".zip,application/zip" multiple disabled={blocked}
                onchange={e => { files = Array.from(e.currentTarget.files ?? []); preview = null; tray = true; }} />{/key}
            </details>
          {/if}
        {/snippet}
        {#snippet children(query, channel)}
          <ModCatalog {query} {channel} replaced={buildIds}
            requiredLocal={requested.filter(id => !selectedLocal.includes(id))}
            recommended={IS_STACK || app.status?.installed ? [] : DEFAULT_MODS}
            stackInstall={IS_STACK}
            onselect={toggleMod}
            onversion={selectVersion}
            onkeep={keepVersion}
            {selectedVariants}
            disabled={blocked || !!preview}
            {selected}
            {installed}
            locals={IS_STACK ? [] : locals}
            exclude={IS_STACK ? listedIds : []}
            {selectedLocal}
            onselectLocal={toggleLocal}
            removed={remove}
            onselectInstalled={IS_STACK ? undefined : changeInstalled}
            revision={catalogRevision}
          />
        {/snippet}
      </DiscoverBuilds>
    {/if}
  </section>
  </details>
  </div>
  {#if !preview}
    <section class="card options tray" aria-label="Selection">
      <div class="row between">
        {#if IS_STACK}<strong aria-live="polite">{presetInstalled ? "Installed already" : summary}</strong>
        {:else}<button class="link" aria-expanded={tray} onclick={() => tray = !tray}>
          <span aria-live="polite">{count ? `${count} selected` : installed.length ? "Keep installed mods" : "Platform only"}</span> {tray ? "Hide" : "Details"}
        </button>{/if}
        <div class="row">
          {#if app.status?.installed}<button class="ghost" disabled={blocked} onclick={() => {
            app.screen = "overview"; void goto(resolve("/app"));
          }}>Cancel</button>{/if}
          <button class:primary={!IS_STACK} bind:this={reviewButton} onclick={prepare} disabled={blocked || (IS_STACK && !changing && !files.length && !builds.length)}>{busy ? "Preparing…" : "Review"}</button>
          {#if IS_STACK && presetInstalled}
            <button class="primary" onclick={applyPreset} disabled={blocked}><Icon name="check" size={16} /> Save the setting</button>
          {:else if IS_STACK}
            <button class="primary" onclick={installAll} disabled={blocked || (!changing && !files.length && !builds.length)}><Icon name="download" size={16} /> Apply</button>
          {/if}
        </div>
      </div>
      {#if IS_STACK}
        {#if !presetInstalled}<p class="small muted">The goggles' menu restarts once. Settings stay{preset ? ", except the one above" : ""}. About a minute.</p>{/if}
        {#each files as file}<span class="small">ZIP: {file.name}</span>{/each}
        {#if files.length}<button class="link" disabled={blocked} onclick={() => { files = []; preview = null; }}>Clear ZIPs</button>{/if}
        <SelectedBuilds {builds} disabled={blocked} onremovebuild={removeBuild} onbuildmods={buildMods} />
      {:else if tray}
        <p class="small muted">Installed mods stay unless you replace or remove them. Nothing changes until you confirm.</p>
        {#each requested as id (id)}
          <div class="row between small">{id} ({IS_STACK ? "site bundle" : "local checkout"})
            {#if selectedLocal.includes(id)}<button class="link" disabled={blocked} onclick={() => keepVersion(id)}>Undo</button>{:else}Required{/if}
          </div>
        {/each}
        {#each sources as source (source)}
          <div class="row between small">
            <div>{#each selectedMods.filter(m => m.source.url === source) as mod}
              <strong>{mod.name}</strong><OriginLinks release={{ source, tag: mod.tag }} />
            {/each}</div>
            <button class="link" disabled={blocked} onclick={() => removeSource(source)}>Undo source</button>
          </div>
        {/each}
        {#each remove as id (id)}<div class="row between small">Remove {id}<button class="link" disabled={blocked} onclick={() => keepVersion(id)}>Undo</button></div>{/each}
        {#each files as file}<span class="small">ZIP: {file.name}</span>{/each}
        {#if files.length}<button class="link" disabled={blocked} onclick={() => { files = []; preview = null; }}>Clear ZIPs</button>{/if}
        <SelectedBuilds {builds} disabled={blocked} onremovebuild={removeBuild} onbuildmods={buildMods} />
      {/if}
      {#if error}<ErrorNote
          title="Could not prepare the review"
          text={error}
          ondismiss={() => {
            error = "";
          }}
          scroll
        />{/if}
      {#if app.claimError !== null}<UsbClaimNote scroll />{/if}
      {#if app.error}<ErrorNote
          text={app.error}
          report
          ondismiss={() => {
            app.error = null;
          }}
          scroll
        ><UsbHeld /></ErrorNote>{/if}
    </section>
  {:else}
    <section class="card options review" aria-label="Review" tabindex="-1" bind:this={review}>
      {#if preview.downgrade}
        <p class="note warn" role="alert">
          Platform downgrade: {preview.downgrade.from} to {preview.downgrade.to}.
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
        stackPlatform={IS_STACK && platform ? platform : undefined}
        downgrade={!!preview.downgrade}
      />
      <InstallSpace plan={preview.prepared.plan} />
      {#if ((preview.localBuild && !IS_STACK) || platformBuildInfo) && preview.bootStart}<p class="note warn">
          Start at power-on stays on, so this {platformBuildInfo ? "unreviewed platform" : "local"} build also starts at the next power-on. To have a restart bring back
          the stock goggles, turn it off in the overview first.
        </p>{/if}
      <div class="row">
        <button
          class:primary={!preview.downgrade}
          class:danger={!!preview.downgrade}
          onclick={install}
          disabled={busy || adding || !!app.busy}
        >
          {preview.downgrade ? "Downgrade permanently" : "Install"}
        </button>
        <button
          class="ghost"
          onclick={() => {
            preview = null;
            void tick().then(() => reviewButton?.focus());
          }}
          disabled={busy || !!app.busy}
        >
          Cancel
        </button>
      </div>
      {#if app.claimError !== null}<UsbClaimNote scroll />{/if}
      {#if app.error}<ErrorNote
          text={app.error}
          report
          ondismiss={() => {
            app.error = null;
          }}
          scroll
        ><UsbHeld /></ErrorNote>{/if}
    </section>
  {/if}
</div>

<style>
  .install-page, .section, .heading { display: grid; grid-template-columns: minmax(0, 1fr); gap: 16px; min-width: 0; overflow-wrap: anywhere; }
  .heading { gap: 6px; }
  .plan1 { padding: 0; }
  .plan1 > .note { margin: 12px 20px; }
  .custom > summary { padding: 6px 0; }
  .custom:not([open]) { border-bottom: 1px solid var(--line); }
  summary { cursor: pointer; }
  .tray { position: sticky; bottom: 10px; z-index: 5; max-height: calc(55vh / var(--z)); overflow: auto; padding: 12px 16px; border-color: var(--line-strong); box-shadow: var(--shadow-lg); }
  .section :global(:focus-visible) { scroll-margin-block: 110px 160px; }
  .review { scroll-margin-top: 100px; }
  input[type="file"] { width: 100%; min-width: 0; }
  @media (max-width: 500px) { .tray { padding: 10px; } .tray .row { gap: 6px; } .tray button { padding-inline: 9px; } }
</style>
