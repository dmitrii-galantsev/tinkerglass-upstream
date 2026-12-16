<script lang="ts">
  import { PLATFORM_REPOSITORY_URL } from "#core/mod/builds.ts";
  import type { SelectedBuild } from "#web/mod-catalog.ts";
  import { buildArchiveLink } from "#web/mod-builds.ts";
  import { buildOrigin } from "#web/provenance.ts";
  import OriginLinks from "./OriginLinks.svelte";

  let { builds, disabled, onremovebuild, onbuildmods }: {
    builds: SelectedBuild[]; disabled: boolean; onremovebuild: (key: string) => void;
    onbuildmods: (key: string, mods: string[]) => void;
  } = $props();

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
              <OriginLinks origin={buildOrigin(item)} />
              <span class="small muted">Not reviewed. SDK {item.build.mod?.sdk ?? item.build.platform?.sdk}.</span>
              <span class="small">
                <a href={buildArchiveLink(item.build)} target="_blank" rel="noopener">Download archive</a>
              </span>
              {#if item.build.kind === "platform"}
                {#if item.build.platform!.mods.length}
                  <fieldset class="in-tree">
                    <legend class="small">In-tree mods in this build</legend>
                    {#each item.build.platform!.mods as mod (mod.id)}
                      <label class="check small">
                        <input type="checkbox" checked={item.mods.includes(mod.id)} disabled={disabled}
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
            <button type="button" class="ghost" disabled={disabled}
              onclick={() => onremovebuild(item.key)} aria-label={`Remove ${item.label}`}>Remove</button>
          </li>
        {/each}
      </ul>
    </div>
  {/if}

<style>
  .selected-list { display: grid; gap: 8px; list-style: none; padding: 8px 0 0; margin: 0; }
  .selected-list li { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 4px 10px; min-width: 0; }

  .selected-list li.build { align-items: flex-start; padding: 10px 12px; border: 1px solid var(--line); border-radius: var(--r-sm); background: var(--surface-2); }
  .build-main { display: grid; gap: 6px; min-width: 0; flex: 1 1 260px; }
  .build-head { display: flex; flex-wrap: wrap; align-items: baseline; gap: 4px 8px; }
  .build-main p { margin: 0; }
  .in-tree { border: 0; margin: 2px 0 0; padding: 0; display: grid; gap: 4px; min-width: 0; }
  .in-tree legend { margin-bottom: 4px; font-weight: 620; }

  .small.muted a { margin-left: 4px; }
</style>
