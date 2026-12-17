<script lang="ts">
  import { onDestroy, tick, type Snippet } from "svelte";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import { plain } from "#web/stack.ts";
  import { sourceFromInput, type FeedItem } from "#web/github-feed.ts";
  import { channels, loadFeed, filterFeed, tryGitHub, type Channel, type TryContext } from "#web/try-flow.ts";
  import type { ExtraSource } from "#web/extra-sources.ts";
  import GitHubSources from "./GitHubSources.svelte";
  import OriginLinks from "./OriginLinks.svelte";
  import Icon from "./Icon.svelte";

  let { context, disabled = false, children, zip, hasLocal = false }: {
    context?: TryContext; disabled?: boolean; children: Snippet<[string, Channel]>; zip?: Snippet; hasLocal?: boolean;
  } = $props();
  let query = $state("");
  let channel = $state<Channel>("All");
  let items = $state.raw<FeedItem[]>([]);
  let sources = $state.raw<ExtraSource[]>([]);
  let loading = $state(false);
  let notice = $state("");
  let error = $state("");
  let retry = $state("");
  let pending = $state("");
  let outcomes = $state<Record<string, string>>({});
  let feedback = $state<HTMLElement>();
  let revision = 0;
  const pasted = $derived(!!context && /^(?:https?:\/\/|(?:www\.)?github\.com\/)/i.test(query.trim()));
  const visible = $derived(filterFeed(items, query, channel));
  async function load(next: ExtraSource[]) {
    const current = ++revision;
    sources = next;
    loading = true;
    items = [];
    outcomes = {};
    notice = "";
    try {
      await loadFeed(next, (rows, message) => {
        if (current === revision) { items = rows; notice = message; }
      });
    } catch (e) { if (current === revision) notice = String(e); }
    finally { if (current === revision) loading = false; }
  }
  onDestroy(() => { revision++; });

  async function add(url: string) {
    if (!context || pending || disabled) return;
    error = retry = "";
    pending = url;
    context.busy(true);
    try {
      await tryGitHub(url, context);
      outcomes[url] = "Ready";
      if (query === url) query = "";
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
      if (/no build artifact|artifact expired/i.test(error)) outcomes[url] = "No build";
      if (/still running/i.test(error)) outcomes[url] = "Building";
      if (/incompatible|needs SDK/i.test(error)) outcomes[url] = "Incompatible";
      if (/release not found|tinkerglass-mod.*topic/i.test(error)) {
        try { retry = sourceFromInput(url, "mod").url + "/tree/HEAD"; } catch { retry = ""; }
      }
      await tick();
      feedback?.focus();
    } finally { pending = ""; context.busy(false); }
  }
</script>

<div class="search">
  <form class="row" onsubmit={e => { e.preventDefault(); if (pasted) void add(query); }}>
    <input type="search" aria-label="Search or paste a GitHub link" placeholder={context ? "Search or paste a GitHub link" : "Search mods, people or PRs"} bind:value={query} />
    {#if pasted && context}<button class="primary" disabled={disabled || !!pending}>Try link</button>{/if}
    <button type="button" class="ghost" aria-label="Refresh GitHub" title="Refresh GitHub" onclick={() => load(sources)} disabled={loading}><Icon name="refresh" size={17} /></button>
  </form>
  {#if context}<p class="small muted">Paste a repository, release, PR, branch, commit or Actions run. Try lasts until restart.</p>{/if}
  <div class="row tools"><GitHubSources onchange={load} />{@render zip?.()}</div>
  <div class="seg channels" role="group" aria-label="Browse by source">
    {#each channels as name}
      {#if name !== "This site" || hasLocal}
        <button type="button" aria-pressed={channel === name} onclick={() => { channel = name; error = ""; }}>{name}</button>
      {/if}
    {/each}
  </div>
  {#if context && (app.allowUntrusted || channel !== "This site")}
    {#if app.devMode}
      <label class="check small muted"><input type="checkbox" disabled={disabled || !!pending} bind:checked={app.allowUntrusted} /> Show and install untrusted mods and builds (not recommended, this session only)</label>
    {:else}<p class="small muted">Only trusted releases are shown. PR and branch builds require Developer mode and permission for untrusted mods.</p>{/if}
  {/if}
  {#if pending}<p role="status">Checking the source and build…</p>{/if}
  {#if error}
    <div class="note bad" role="alert" tabindex="-1" bind:this={feedback}>
      <strong>Not selected</strong><span>{plain(error)}
        {#if /not trusted|untrusted/i.test(error)}Enable untrusted mods in Developer settings to continue.{/if}
      </span>
      {#if retry}<button disabled={disabled || !!pending} onclick={() => add(retry)}>Try the default branch</button>{/if}
      <button class="link" onclick={() => error = ""}>Dismiss</button>
    </div>
  {/if}
</div>

<div hidden={pasted || !["All", "This site", "Releases"].includes(channel)}>
  {@render children(query, channel)}
</div>
{#if !pasted && channel !== "This site"}
  {#if notice}<p role="status" class="small muted">{plain(notice)}</p>{/if}
  {#if loading}<p class="small muted" role="status">Checking GitHub…</p>{/if}
  {#if visible.length}
    <section aria-label="GitHub results">
      <h3>GitHub ({visible.length})</h3>
      {#each visible as item (item.url)}
        {@const selected = context?.builds.find(b => b.build.repository === `https://github.com/${item.repository}` &&
          (item.type === "pull" ? b.pull?.number === item.number : item.run === b.build.run.id))}
        <article>
          <div class="body">
            <div class="row small muted">
              <Icon name={item.kind === "platform" ? "chip" : "puzzle"} size={17} />
              {item.kind === "platform" ? "Platform" : "Mod"} {item.draft ? "draft" : ""} {item.type === "repo" ? "repository" : item.type === "run" ? "branch" : item.type === "release" ? "release" : ""}
              <span class="state">{selected ? "Ready" : outcomes[item.action] ?? item.state}</span>
              <time datetime={item.updated}>{item.updated.slice(0, 10)}</time>
            </div>
            <h3><a href={item.url} target="_blank" rel="noopener">{item.number ? `PR #${item.number}: ` : ""}{plain(item.title)}</a></h3>
            <div class="row small muted">
              <a class="author" href={`https://github.com/${item.author}`} target="_blank" rel="noopener">
                <img alt="" loading="lazy" referrerpolicy="no-referrer" width="20" height="20" src={`https://github.com/${item.author}.png?size=40`} onerror={e => e.currentTarget.setAttribute("hidden", "")} />@{item.author}
              </a>
              {#if item.stars !== undefined}<Icon name="star" size={14} /> {item.stars}{/if}
              <OriginLinks origin={{ kind: "build", repository: `https://github.com/${item.repository}`, run: item.run, commit: item.commit }} />
            </div>
            <p class="small muted">{item.kind === "mod" && (item.type === "release" || item.type === "repo") ? "Release trust checked at review" : "Not reviewed"}. {selected ? `SDK ${selected.build.mod?.sdk ?? selected.build.platform?.sdk}, review before trying.` : "Compatibility checked on selection."}</p>
          </div>
          {#if context}
            <button disabled={disabled || !!pending || !!selected || (item.type === "run" && !["Ready", "CI passed"].includes(item.state))}
              aria-label={`Try ${item.title}`} onclick={() => add(item.action)}>{pending === item.action ? "Checking…" : selected ? "Selected" : "Try"}</button>
          {:else}<a class="btn" href={resolve("/app")}>Connect</a>{/if}
        </article>
      {/each}
    </section>
  {:else if !loading && channel !== "All" && channel !== "Releases"}
    <p role="status">No matching GitHub results. Check your sources or paste a link.</p>
  {/if}
{/if}

<style>
  .search, .body { display: grid; gap: 8px; min-width: 0; overflow-wrap: anywhere; }
  .search { gap: 12px; }
  .search :global(details) { max-width: 100%; min-width: 0; }
  .tools { align-items: start; }
  form input { flex: 1 1 200px; min-width: 0; min-height: 36px; }
  .channels { justify-self: start; max-width: 100%; overflow-x: auto; }
  section { border: 1px solid var(--line); background: var(--s1); }
  section > h3 { padding: 8px 12px; background: var(--sunk); border-bottom: 1px solid var(--line2); font: 400 var(--f-xs) var(--f-mono); color: var(--tx3); }
  article { display: flex; align-items: center; justify-content: space-between; gap: 12px; padding: 9px 12px; border-bottom: 1px solid var(--line); }
  article:last-child { border-bottom: 0; }
  article:hover { background: var(--s2); }
  .body h3 { font-size: var(--f-m); }
  .body h3 a { color: inherit; text-decoration: none; }
  .body h3 a:hover { text-decoration: underline; }
  .author { display: inline-flex; align-items: center; gap: 6px; }
  img { border-radius: 50%; }
  .state { font-weight: 600; color: var(--tx1); }
  @media (max-width: 560px) { article { display: grid; } }
</style>
