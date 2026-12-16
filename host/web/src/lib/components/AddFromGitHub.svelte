<script lang="ts">
  import { onMount } from "svelte";
  import { resolve } from "$app/paths";
  import { parseGitHubTarget, buildLabel, PLATFORM_REPOSITORY_URL, type GitHubTarget, type ProxyFeatures } from "#core/mod/builds.ts";
  import type { KnownMod } from "#core/mod/proxy.ts";
  import { buildSelectionKey, type SelectedBuild } from "#web/mod-catalog.ts";
  import { addBrowserRepository } from "#web/mod-proxy.ts";
  import { buildArchiveLink, features, resolveBrowserBuild } from "#web/mod-builds.ts";
  import { app } from "#web/app.svelte.ts";
  import DiscoverBuilds from "./DiscoverBuilds.svelte";
  import ErrorNote from "./ErrorNote.svelte";
  import Icon from "./Icon.svelte";

  let { sources, builds, installedIds, disabled = false, onadd, onremove, onaddbuild, onremovebuild,
    onbuildmods, onbusychange }: {
    sources: string[];
    builds: SelectedBuild[];
    installedIds: string[];
    disabled?: boolean;
    onadd: (mods: KnownMod[]) => void;
    onremove: (url: string) => void;
    onaddbuild: (selection: SelectedBuild) => void;
    onremovebuild: (key: string) => void;
    onbuildmods: (key: string, mods: string[]) => void;
    onbusychange: (busy: boolean) => void;
  } = $props();

  let url = $state("");
  let busy = $state(false);
  let busyText = $state("");
  let error = $state("");
  let errorDeveloper = $state(false);
  let retry = $state<{ source: GitHubTarget["source"]; label: string } | null>(null);
  let capabilities = $state<ProxyFeatures>({ builds: false, discover: false });
  let capabilityLoaded = $state(false);

  async function loadCapabilities() {
    try {
      capabilities = await features();
    } catch {
      capabilities = { builds: false, discover: false };
    } finally {
      capabilityLoaded = true;
    }
  }
  onMount(() => { void loadCapabilities(); });

  function clearError() {
    error = "";
    errorDeveloper = false;
    retry = null;
  }
  function showError(message: string, developer = false, retryTarget: { source: GitHubTarget["source"]; label: string } | null = null) {
    error = message;
    errorDeveloper = developer;
    retry = retryTarget;
  }
  function reason(error: unknown): string {
    return error instanceof Error ? error.message : String(error);
  }
  async function run<T>(label: string, fn: () => Promise<T>): Promise<T | undefined> {
    busy = true;
    busyText = label;
    onbusychange(true);
    try { return await fn(); }
    finally { busy = false; onbusychange(false); }
  }

  function addBuild(target: GitHubTarget & { kind: "pull" } | GitHubTarget & { kind: "ref" }): Promise<void> {
    return (async () => {
      const caps = await features().catch(() => ({ builds: false, discover: false }));
      capabilities = caps;
      if (!caps.builds) { showError("This marketplace does not offer PR builds."); return; }
      if (!app.allowUntrusted) {
        showError('PR and branch builds are untrusted: enable "Show and install untrusted mods" in Developer settings.');
        errorDeveloper = true;
        return;
      }
      const selection = await run("Resolving the build…", async () => {
        const request = target.kind === "pull" ? { pull: target.number } : { ref: target.ref };
        const { build, pull } = await resolveBrowserBuild(target.source, request);
        const key = buildSelectionKey(build);
        if (builds.some((item) => item.key === key)) throw new Error("This build is already selected.");
        const label = buildLabel(build, pull, target.kind === "ref" ? target.ref : undefined);
        const available = new Set((build.platform?.mods ?? []).map((mod) => mod.id));
        const mods = build.kind === "platform" ? [...available].filter((id) => installedIds.includes(id)) : [];
        const selected: SelectedBuild = { key, build, ...(pull ? { pull } : {}), label, mods };
        return selected;
      }).catch((e) => { showError(reason(e)); return undefined; });
      if (selection) {
        clearError();
        onaddbuild(selection);
        url = "";
      }
    })();
  }

  async function resolveInput(raw: string) {
    clearError();
    if (!raw.trim()) { showError("Enter a GitHub repository or pull request URL."); return; }
    let target: GitHubTarget;
    try { target = parseGitHubTarget(raw); }
    catch (e) { showError(reason(e)); return; }
    if (target.kind === "pull" || target.kind === "ref") {
      await addBuild(target);
      return;
    }
    await (async () => {
      try {
        const mods = await run("Fetching and verifying the release…", () =>
          addBrowserRepository(target.source.url, sources, app.fw?.version ?? "", app.bundle?.meta.sdk,
            app.allowUntrusted, target.kind === "release" ? target.tag : undefined));
        if (!mods) return;
        clearError();
        onadd(mods);
        url = "";
      } catch (e) {
        const message = reason(e);
        const untrusted = /not trusted/.test(message);
        const caps = await features().catch(() => ({ builds: false, discover: false }));
        capabilities = caps;
        const canRetry = caps.builds &&
          (/release not found/i.test(message) || /tinkerglass-mod.*topic/i.test(message));
        showError(untrusted
          ? `${message} Enable "Show and install untrusted mods" in Developer settings to add untrusted releases.`
          : message, untrusted, canRetry ? { source: target.source, label: target.source.url } : null);
      }
    })();
  }

  function submit(event: SubmitEvent) {
    event.preventDefault();
    void resolveInput(url);
  }

  async function tryDefaultBranch() {
    if (!retry) return;
    const target = retry;
    clearError();
    if (!app.allowUntrusted) {
      showError('Branch builds are untrusted: enable "Show and install untrusted mods" in Developer settings.');
      errorDeveloper = true;
      retry = target;
      return;
    }
    const selection = await run("Resolving the build…", async () => {
      const { build } = await resolveBrowserBuild(target.source, { ref: "HEAD" });
      const key = buildSelectionKey(build);
      if (builds.some((item) => item.key === key)) throw new Error("This build is already selected.");
      const label = buildLabel(build, undefined, "HEAD");
      const available = new Set((build.platform?.mods ?? []).map((mod) => mod.id));
      const mods = build.kind === "platform" ? [...available].filter((id) => installedIds.includes(id)) : [];
      const selected: SelectedBuild = { key, build, label, mods };
      return selected;
    }).catch((e) => { showError(reason(e)); return undefined; });
    if (selection) {
      clearError();
      onaddbuild(selection);
      url = "";
    }
  }

  async function tryDiscovered(value: string) {
    url = value;
    await resolveInput(value);
  }

  function setInTree(key: string, id: string, on: boolean) {
    const item = builds.find((build) => build.key === key);
    if (!item) return;
    onbuildmods(key, on ? [...new Set([...item.mods, id])] : item.mods.filter((modId) => modId !== id));
  }

  function statusLabel(build: SelectedBuild): string {
    const pull = build.pull;
    if (!pull) return "";
    if (pull.draft) return "draft";
    if (pull.state === "closed") return pull.merged ? "merged" : "closed";
    return "";
  }
</script>

<section class="card options" aria-labelledby="github-heading">
  <div>
    <h3 id="github-heading">Add a mod from GitHub</h3>
    <p class="small muted">Paste a repository, release, pull request, branch or commit URL. Releases are verified like the
      catalog; PR and branch builds are untrusted GitHub Actions builds and need "Show and install untrusted mods" in
      Developer settings. Platform builds can only be tried until restart.</p>
  </div>
  <form onsubmit={submit}>
    <label>GitHub URL
      <input type="text" inputmode="url" bind:value={url} disabled={disabled || busy} required
        placeholder="https://github.com/owner/repo or /pull/123" />
    </label>
    <button type="submit" disabled={disabled || busy}>Add</button>
  </form>
  {#if busy}<p class="small muted" role="status">{busyText}</p>{/if}
  {#if error}
    <div class="note bad" role="alert">
      <strong>Could not add it</strong>
      <span>{error}
        {#if errorDeveloper}<a href={`${resolve("/app")}#more`}>Open Developer settings</a>{/if}
      </span>
      {#if retry}
        <div><button type="button" disabled={disabled || busy} onclick={tryDefaultBranch}>Try the latest build of the default branch</button></div>
      {/if}
    </div>
  {/if}

  {#if sources.length}
    <div>
      <h4>Selected repositories</h4>
      <ul class="selected-list">
        {#each sources as source (source)}
          <li>
            <span class="mono">{source}</span>
            <button type="button" class="ghost" disabled={disabled || busy} onclick={() => onremove(source)}
              aria-label={`Remove ${source}`}>Remove</button>
          </li>
        {/each}
      </ul>
    </div>
  {/if}

  {#if builds.length}
    <div>
      <h4>Selected builds</h4>
      <ul class="selected-list">
        {#each builds as item (item.key)}
          <li class="build">
            <div class="build-main">
              <div class="build-head">
                <strong>{item.build.kind === "mod" ? item.build.mod!.manifest.name : "tinkerglass platform"}</strong>
                <span class="small muted">{item.build.kind === "mod"
                  ? `v${item.build.mod!.manifest.version}` : `v${item.build.platform!.version}`}</span>
                <span class="pill warn">{item.pull ? "PR build" : "build"}</span>
                {#if item.build.kind === "platform"}<span class="pill accent">platform</span>{/if}
                {#if statusLabel(item)}<span class="pill idle">{statusLabel(item)}</span>{/if}
              </div>
              <span class="small muted">{item.label}</span>
              <span class="small">
                <a href={item.build.run.url} target="_blank" rel="noopener">GitHub Actions run</a>
                · <a href={buildArchiveLink(item.build)} target="_blank" rel="noopener">Download archive</a>
              </span>
              {#if item.build.kind === "platform"}
                {#if item.build.platform!.mods.length}
                  <fieldset class="in-tree">
                    <legend class="small">In-tree mods in this build</legend>
                    {#each item.build.platform!.mods as mod (mod.id)}
                      <label class="check small">
                        <input type="checkbox" checked={item.mods.includes(mod.id)} disabled={disabled || busy}
                          onchange={(e) => setInTree(item.key, mod.id, e.currentTarget.checked)} />
                        <span>{mod.name} <span class="muted">v{mod.version} · {mod.maturity}</span></span>
                      </label>
                    {/each}
                  </fieldset>
                {:else}
                  <p class="small muted">This build has no in-tree mods (its CI predates the bundle-full artifact).</p>
                {/if}
                <p class="small muted">Web app changes in this PR are not included.
                  {#if item.pull}
                    {#if item.build.repository === PLATFORM_REPOSITORY_URL}
                      <a href={`https://pr-${item.pull.number}.pr-previews.tinkerglass.org/app/`} target="_blank" rel="noopener">Open its preview site</a>
                    {:else}
                      <a href={item.pull.url} target="_blank" rel="noopener">Open the pull request</a>
                    {/if}
                  {/if}
                </p>
              {/if}
            </div>
            <button type="button" class="ghost" disabled={disabled || busy}
              onclick={() => onremovebuild(item.key)} aria-label={`Remove ${item.label}`}>Remove</button>
          </li>
        {/each}
      </ul>
    </div>
  {/if}

  {#if capabilityLoaded}
    <DiscoverBuilds canDiscover={capabilities.discover} disabled={disabled || busy} onTry={tryDiscovered} />
  {/if}
</section>

<style>
  .options { gap: 14px; }
  h3 + p { margin-top: 5px; }
  form { display: flex; flex-wrap: wrap; align-items: end; gap: 10px; }
  label { display: grid; gap: 6px; flex: 1 1 260px; min-width: 0; font-weight: 620; }
  input { width: 100%; }
  .selected-list { display: grid; gap: 8px; list-style: none; padding: 8px 0 0; margin: 0; }
  .selected-list li { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 4px 10px; min-width: 0; }
  .selected-list .mono { min-width: 0; overflow-wrap: anywhere; }
  .selected-list li.build { align-items: flex-start; padding: 10px 12px; border: 1px solid var(--line); border-radius: var(--r-sm); background: var(--surface-2); }
  .build-main { display: grid; gap: 6px; min-width: 0; flex: 1 1 260px; }
  .build-head { display: flex; flex-wrap: wrap; align-items: baseline; gap: 4px 8px; }
  .build-main p { margin: 0; }
  .in-tree { border: 0; margin: 2px 0 0; padding: 0; display: grid; gap: 4px; min-width: 0; }
  .in-tree legend { margin-bottom: 4px; font-weight: 620; }
  .note a { margin-left: 4px; }
  .small.muted a { margin-left: 4px; }
</style>
