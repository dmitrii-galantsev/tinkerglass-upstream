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
  import type { TryContext } from "#web/try-flow.ts";
  import ModCatalog from "./ModCatalog.svelte";
  import ErrorNote from "./ErrorNote.svelte";
  import ExperimentalWarning from "./ExperimentalWarning.svelte";
  import InstallSpace from "./InstallSpace.svelte";
  import ModReview from "./ModReview.svelte";
  import UsbClaimNote from "./UsbClaimNote.svelte";
  import UsbHeld from "./UsbHeld.svelte";
  import Icon from "./Icon.svelte";
  import { ago, stamp } from "#web/osd.ts";
  import facts from "virtual:tg-facts";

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
  // the stack site installs its whole bundle, or what the link asks for: every mod in it, and away with the legacy mods it does not
  // carry (they would block the install); set once, then the catalogue below can change it
  let seeded = false;
  function seed() {
    if (!IS_STACK || seeded || !app.bundle) return;
    seeded = true;
    ({ selected: selectedLocal, remove } = stackDefaults(bundled, installed, preset));
  }
  const updatedOf = (id: string) => facts.mods.find((m) => m.id === id)?.updated ?? null;
  const planRows = $derived(bundled.map(({ manifest }) => {
    const on = installed.find((mod) => mod.id === manifest.id);
    const chosen = requested.includes(manifest.id);
    const state = !chosen ? (on ? "keep" : "skip") : !on ? "new" : on.version === manifest.version ? "same" : "update";
    return { id: manifest.id, name: manifest.name, config: manifest.config, from: on?.version ?? "", to: manifest.version, state, updated: updatedOf(manifest.id) };
  }));
  const platformState = $derived(!snapshot ? "new" : snapshot.version === app.bundle?.meta.version ? "same" : "update");
  const shownRows = $derived(preset ? planRows.filter((r) => r.state !== "skip") : planRows);
  const presetRows = $derived(planRows.flatMap((r) => Object.entries(preset?.config[r.id] ?? {}).map(([key, value]) =>
    ({ key: `${r.id}.${key}`, mod: r.name, label: r.config?.[key]?.label ?? key, value }))));
  /** the link's mods are on the goggles as this build has them: only the settings are left to save */
  const presetInstalled = $derived(!!preset && platformState === "same" && !remove.length
    && planRows.every((r) => !requested.includes(r.id) || r.state === "same"));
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
    }).then((ok) => { if (ok && !app.error) return applyPreset(); }).finally(() => {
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
    <section class="panel plan1" aria-labelledby="h-plan1">
      <div class="ph"><h2 id="h-plan1">{preset?.name ?? "This install"}</h2><span class="m">{app.bundle.meta.version}</span>
        <span class="end m">{planRows.filter((r) => r.state === "new" || r.state === "update").length} to install, {remove.length} to remove</span></div>
      <div class="tw"><table class="t tight">
        <thead><tr><th>module</th><th class="hide-m">on goggles</th><th>this build</th><th class="hide-m">updated</th><th>action</th></tr></thead>
        <tbody>
          <tr><td class="nm"><b>Platform</b><span>tgd, core modules</span>{#if snapshot}<span class="onm">now {snapshot.version}</span>{/if}</td><td class="mn hide-m">{snapshot?.version ?? "--"}</td>
            <td class="mn hi">{app.bundle.meta.version}</td><td class="mn hide-m">{stamp(facts.built)}</td>
            <td><span class="st {platformState === 'same' ? 'idle' : 'live'}">{platformState === "same" ? "same" : platformState}</span></td></tr>
          {#each shownRows as r (r.id)}
            <tr><td class="nm"><b>{r.name}</b><span>{r.id}</span>{#if r.from}<span class="onm">now {r.from}</span>{/if}</td><td class="mn hide-m">{r.from || "--"}</td><td class="mn hi">{r.to}</td>
              <td class="mn hide-m">{stamp(r.updated)}<span class="dim ago">{ago(r.updated)}</span></td>
              <td><span class="st {r.state === 'new' || r.state === 'update' ? 'live' : 'idle'}">{r.state}</span></td></tr>
          {/each}
          {#each presetRows as r (r.key)}
            <tr><td class="nm"><b>{r.label}</b><span>{r.mod} setting</span></td><td class="hide-m"></td><td class="mn hi">{r.value}</td>
              <td class="hide-m"></td><td><span class="st live">set</span></td></tr>
          {/each}
          {#each remove as id (id)}
            <tr><td class="nm"><b>{id}</b><span>not in this build</span></td><td class="mn hide-m">{installed.find((m) => m.id === id)?.version ?? "--"}</td>
              <td class="mn">--</td><td class="hide-m"></td><td><span class="st warn">remove</span></td></tr>
          {/each}
        </tbody>
      </table></div>
      {#if remove.length}<p class="pf">Removed mods leave their settings on the goggles. Before removing a radio mod, select your DJI aircraft (not analog) and restart the goggles once.</p>{/if}
      {#if preset}<p class="pf">The picture profile is experimental. Change it any time in Analog FPV's settings, under Picture.
        <a href={resolve("/app")}>Everything in this build instead</a></p>{/if}
      <div class="pb row go">
        {#if presetInstalled}
          <button class="primary big" onclick={applyPreset} disabled={blocked || !!preview}><Icon name="check" size={16} /> Save the setting</button>
          <span class="m muted">The mod is installed already.</span>
        {:else}
          <button class="primary big" onclick={installAll} disabled={blocked || !!preview}>
            <Icon name="download" size={16} /> {busy ? "Preparing" : snapshot ? "Install update" : "Install"}</button>
          <button class="ghost" onclick={prepare} disabled={blocked || !!preview}>Review changes first</button>
          <span class="m muted">The goggles' menu restarts once. {preset ? "Other settings stay." : "Settings stay."} About a minute.</span>
        {/if}
      </div>
    </section>
  {/if}
  <div hidden={!!preview}>
  <details class="custom" open={!IS_STACK || !!snapshotError}>
  <summary>{IS_STACK ? "Choose mods, keep or remove what is installed" : "Mods"}</summary>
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
      {#if IS_STACK}
        {#if installed.length}
          <details class="installed">
            <summary><strong>On the goggles</strong> ({installed.length}) · Keep, replace or remove</summary>
            {#each installed as mod (mod.id)}
              {@const replacement = buildIds.includes(mod.id) || selectedLocal.includes(mod.id) || selectedMods.some((item) => item.id === mod.id)}
              {@const removing = remove.includes(mod.id)}
              <div class="row between">
                <span class="heading">
                  <strong>{mod.id} {mod.version}</strong>
                  <OriginLinks origin={snapshot?.origins?.mods[mod.id]} release={mod.release?.identity} />
                  <span class="small muted">{removing ? "Remove" : replacement ? "Replacement selected" : isLegacyMod(mod) ? "Legacy: choose a replacement or remove explicitly" : mod.local ? "Keep installed local build" : "Keep installed release"}</span>
                </span>
                <button disabled={busy || adding} aria-label={`${removing ? "Undo removal of" : replacement ? "Undo replacement of" : "Remove"} ${mod.id}`}
                  onclick={() => changeInstalled(mod.id, !removing && !replacement)}>
                  {removing ? "Undo removal" : replacement ? "Undo replacement" : "Remove"}
                </button>
              </div>
            {/each}
          </details>
        {/if}
      {/if}
      <DiscoverBuilds {context} disabled={blocked} hasLocal={!!locals.length}>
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
            {locals}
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
        <button class="link" aria-expanded={tray} onclick={() => tray = !tray}>
          <span aria-live="polite">{count ? `${count} selected` : installed.length ? "Keep installed mods" : "Platform only"}</span> {tray ? "Hide" : "Details"}
        </button>
        <div class="row">
          {#if app.status?.installed}<button class="ghost" disabled={blocked} onclick={() => {
            app.screen = "overview"; void goto(resolve("/app"));
          }}>Cancel</button>{/if}
          <button class:primary={!IS_STACK} bind:this={reviewButton} onclick={prepare} disabled={blocked}>{busy ? "Preparing…" : "Review"}</button>
        </div>
      </div>
      {#if tray}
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
  .plan1 .go { gap: 10px; }
  .plan1 .ago { margin-left: 6px; }
  .plan1 td { overflow-wrap: normal; }
  .plan1 .nm b { white-space: nowrap; }
  .plan1 .onm { display: none !important; }
  @media (max-width: 760px) { .plan1 .onm { display: block !important; } .plan1 .mn { white-space: normal; overflow-wrap: anywhere; } }
  .plan1 .st.live { color: var(--tx1); }
  .custom > summary { padding: 6px 0; }
  .custom:not([open]) { border-bottom: 1px solid var(--line); }
  .installed { border-block: 1px solid var(--line-strong); padding-block: 10px; }
  .installed .row { padding-top: 10px; }
  summary { cursor: pointer; }
  .tray { position: sticky; bottom: 10px; z-index: 5; max-height: calc(55vh / var(--z)); overflow: auto; padding: 12px 16px; border-color: var(--line-strong); box-shadow: var(--shadow-lg); }
  .section :global(:focus-visible) { scroll-margin-block: 110px 160px; }
  .review { scroll-margin-top: 100px; }
  input[type="file"] { width: 100%; min-width: 0; }
  @media (max-width: 500px) { .tray { padding: 10px; } .tray .row { gap: 6px; } .tray button { padding-inline: 9px; } }
</style>
