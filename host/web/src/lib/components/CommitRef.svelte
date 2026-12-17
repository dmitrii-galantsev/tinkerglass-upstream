<script lang="ts">
  // Where a commit comes from: repository, author, short SHA, date and PR, each linked when known, "--" when not.
  import type { CommitFact } from "../../../facts.ts";
  import { stamp } from "#web/osd.ts";

  let { c, parts = ["repo", "author", "sha", "date", "pr"], owner = false }: { c: CommitFact | null | undefined; parts?: ("repo" | "author" | "sha" | "date" | "pr")[]; owner?: boolean } = $props();
  const full = $derived(c?.repo?.replace("https://github.com/", "") ?? "");
  const name = $derived(owner ? full.split("/")[0] : full);
</script>

{#if !c}<span class="dim">--</span>{:else}
  <span class="cref">
    {#if parts.includes("repo")}{#if c.repo}<a class="repo" href={c.repo} title={full}>{name}</a>{:else}<span class="dim" title="Repository unknown">--</span>{/if}{/if}
    {#if parts.includes("author")}<span class="who" title="Author">{c.author || "--"}</span>{/if}
    {#if parts.includes("sha")}{#if c.repo}<a class="m" href="{c.repo}/commit/{c.sha}" title={c.subject}>{c.short}</a>{:else}<span class="m" title={c.subject}>{c.short}</span>{/if}{/if}
    {#if parts.includes("date")}<span class="m dim">{stamp(c.date)}</span>{/if}
    {#if parts.includes("pr") && c.pr}{#if c.repo}<a class="m" href="{c.repo}/pull/{c.pr}">PR #{c.pr}</a>{:else}<span class="m">PR #{c.pr}</span>{/if}{/if}
  </span>
{/if}

<style>
  .cref { display: inline-flex; flex-wrap: wrap; gap: 2px 8px; align-items: baseline; }
  .repo { font: 400 var(--f-xs) var(--f-mono); color: var(--tx2); }
  .who { color: var(--tx1); font-size: var(--f-s); }
</style>
