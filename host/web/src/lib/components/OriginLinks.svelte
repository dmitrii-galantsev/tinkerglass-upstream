<script lang="ts">
  import type { Origin } from "#core/mod/origins.ts";
  import type { ModReleaseIdentity } from "#core/mod/identity.ts";
  import { plain } from "#web/stack.ts";
  import Icon from "./Icon.svelte";

  let { origin, release, fallback = "Source not recorded" }: {
    origin?: Origin; release?: Pick<ModReleaseIdentity, "source" | "tag"> | null; fallback?: string;
  } = $props();
  const repo = $derived(release?.source ?? origin?.repository);
</script>

<span class="origins small muted">
  {#if repo}
    <a href={repo} target="_blank" rel="noopener"><Icon name="github" size={14} /> {repo.replace("https://github.com/", "")}</a>
  {/if}
  {#if release}
    <a href={`${release.source}/releases/tag/${encodeURIComponent(release.tag)}`} target="_blank" rel="noopener">Release {release.tag}</a>
  {:else if origin}
    {origin.kind === "site" ? "Site bundle" : origin.kind === "local" ? "Local build" : ""}
    {#if origin.pull && repo}<a href={`${repo}/pull/${origin.pull}`} target="_blank" rel="noopener">PR #{origin.pull} {plain(origin.title ?? "")}</a>{/if}
    {#if origin.ref && repo && origin.ref !== origin.commit}<a href={`${repo}/tree/${origin.ref}`} target="_blank" rel="noopener">{origin.ref}</a>{/if}
    {#if origin.run && repo}<a href={`${repo}/actions/runs/${origin.run}`} target="_blank" rel="noopener">Run #{origin.run}</a>{/if}
    {#if origin.commit}
      {#if repo}<a href={`${repo}/commit/${origin.commit}`} target="_blank" rel="noopener">{origin.commit.slice(0, 8)}</a>
      {:else}{origin.commit.slice(0, 8)}{/if}
    {/if}
  {:else}{fallback}{/if}
</span>

<style>
  .origins { display: flex; align-items: center; flex-wrap: wrap; gap: 3px 12px; overflow-wrap: anywhere; min-width: 0; }
  a { min-width: 0; text-underline-offset: 3px; }
  a :global(svg) { vertical-align: -2px; }
</style>
