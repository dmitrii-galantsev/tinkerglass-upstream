<script lang="ts">
  import { discover } from "#web/mod-builds.ts";
  import type { Discovery } from "#core/mod/builds.ts";
  import ErrorNote from "./ErrorNote.svelte";
  import Icon from "./Icon.svelte";

  let { canDiscover, disabled = false, onTry }: {
    canDiscover: boolean;
    disabled?: boolean;
    onTry: (url: string) => void;
  } = $props();

  let open = $state(false);
  let loading = $state(false);
  let loaded = $state(false);
  let error = $state("");
  let discovery = $state<Discovery | null>(null);

  async function load() {
    if (loading) return;
    loading = true;
    error = "";
    try {
      discovery = await discover();
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      loading = false;
      loaded = true;
    }
  }

  $effect(() => {
    if (open && canDiscover && !loaded && !loading) void load();
  });
</script>

{#if canDiscover}
  <details class="discover" bind:open>
    <summary>Discover pull requests and mod repositories</summary>
    <div class="head">
      <span class="small muted">Open pull requests in the organization and repositories with the tinkerglass-mod topic.</span>
      <button type="button" class="ghost" onclick={load} disabled={disabled || loading}>
        <Icon name="refresh" size={16} /> {loading ? "Refreshing…" : "Refresh"}
      </button>
    </div>
    {#if discovery?.stale}
      <p class="note warn small">GitHub could not be refreshed; showing the last results from {discovery.generatedAt}.</p>
    {/if}
    {#if error}
      <ErrorNote title="Could not load discoveries" text={error} onretry={load} />
    {:else if loading && !discovery}
      <p class="small muted" role="status">Looking for pull requests and repositories…</p>
    {:else if discovery}
      <h4>Open pull requests</h4>
      {#if discovery.pulls.length}
        <ul class="rows">
          {#each discovery.pulls as pull (`${pull.repository}#${pull.number}`)}
            <li>
              <div class="text">
                <strong>{pull.title}</strong>
                <span class="small muted">
                  <span class="mono">{pull.repository}</span> · PR #{pull.number} · @{pull.author}
                </span>
                <span class="badges">
                  <span class="pill idle">{pull.kind === "platform" ? "platform" : "mod"}</span>
                  {#if pull.draft}<span class="pill idle">draft</span>{/if}
                </span>
              </div>
              <button type="button" disabled={disabled} onclick={() => onTry(pull.url)}>Try</button>
            </li>
          {/each}
        </ul>
      {:else}
        <p class="small muted">No open pull requests found.</p>
      {/if}
      <h4>Repositories with the <span class="mono">tinkerglass-mod</span> topic</h4>
      {#if discovery.repositories.length}
        <ul class="rows">
          {#each discovery.repositories as repo (repo.repository)}
            <li>
              <div class="text">
                <strong>{repo.description || repo.repository}</strong>
                <span class="small muted"><span class="mono">{repo.repository}</span> · ★ {repo.stars}</span>
              </div>
              <button type="button" disabled={disabled}
                onclick={() => onTry(`https://github.com/${repo.repository}`)}>Try</button>
            </li>
          {/each}
        </ul>
      {:else}
        <p class="small muted">No topic repositories found.</p>
      {/if}
    {/if}
  </details>
{/if}

<style>
  .discover { display: grid; gap: 10px; border-top: 1px solid var(--line); padding-top: 12px; }
  .head { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 8px 12px; }
  .head button { padding: 8px 12px; min-height: 34px; font-size: 13px; }
  .rows { list-style: none; margin: 0; padding: 0; display: grid; gap: 8px; }
  .rows li { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 8px 14px;
    padding: 10px 12px; border: 1px solid var(--line); border-radius: var(--r-sm); background: var(--surface); min-width: 0; overflow-wrap: anywhere; }
  .rows .text { display: grid; gap: 2px; min-width: 0; flex: 1 1 240px; }
  .rows .text strong { font-size: 14px; font-weight: 620; }
  .badges { display: flex; flex-wrap: wrap; gap: 5px; margin-top: 3px; }
  .rows button { padding: 8px 14px; min-height: 34px; font-size: 13px; }
</style>
