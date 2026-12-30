<script lang="ts">
  // The build's modules as a sortable table with an inspector beside it: bundle.json and git only.
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import { connection } from "#web/connection.svelte.ts";
  import { ago, kb, shortName, stamp } from "#web/osd.ts";
  import { plain } from "#web/stack.ts";
  import CommitRef from "./CommitRef.svelte";
  import facts from "virtual:tg-facts";
  import type { ModFact } from "../../../facts.ts";

  let { repo }: { repo: string } = $props();

  type Key = "name" | "version" | "maturity" | "updated" | "commits" | "size";
  const cols: [Key, string, boolean][] = [["name", "module", false], ["version", "version", false], ["maturity", "maturity", false],
    ["updated", "updated", false], ["commits", "commits", true], ["size", "size", true]];
  let sort = $state<{ key: Key; dir: 1 | -1 }>({ key: "updated", dir: -1 });
  let show = $state<"all" | "mods" | "core">("mods");
  let query = $state("");
  const rank: Record<string, number> = { alpha: 0, beta: 1, stable: 2 };
  const value = (m: ModFact, k: Key): string | number =>
    k === "maturity" ? rank[m.maturity] ?? 3 : k === "updated" ? m.updated ?? "" : k === "commits" ? m.commits ?? -1 : k === "size" ? m.size : m[k].toLowerCase();
  const rows = $derived(facts.mods
    .filter((m) => show === "all" || (show === "core") === m.core)
    .filter((m) => !query.trim() || `${m.name} ${m.id} ${m.summary}`.toLowerCase().includes(query.trim().toLowerCase()))
    .sort((a, b) => { const x = value(a, sort.key), y = value(b, sort.key); return (x < y ? -1 : x > y ? 1 : 0) * sort.dir; }));
  let selected = $state<string>(facts.mods.find((m) => !m.core)?.id ?? facts.mods[0]?.id ?? "");
  const sel = $derived(facts.mods.find((m) => m.id === selected));
  const maxCommits = Math.max(1, ...facts.mods.map((m) => m.commits ?? 0));
  const newest = Math.max(0, ...facts.mods.map((m) => (m.updated ? new Date(m.updated).getTime() : 0)));
  // recency bar: full on the newest change, empty two weeks before it
  const recency = (m: ModFact) => (m.updated ? Math.max(4, 100 - ((newest - new Date(m.updated).getTime()) / 86400000 / 14) * 100) : 0);
  const onPair = (id: string) => (connection.connected ? app.status?.mods?.find((m) => m.id === id) : undefined);
  const toggle = (k: Key) => { sort = sort.key === k ? { key: k, dir: (-sort.dir) as 1 | -1 } : { key: k, dir: k === "name" || k === "version" ? 1 : -1 }; };
  const keyRow = (e: KeyboardEvent, id: string) => { if (e.key === "Enter" || e.key === " ") { e.preventDefault(); selected = id; } };
</script>

<section class="c12 panel" id="mods" aria-labelledby="h-mods">
  <div class="ph"><h2 id="h-mods">Modules in this build</h2><span class="m">{rows.length} shown, a header sorts, a row opens it</span>
    <span class="end">
      <span class="seg" role="group" aria-label="Show">
        {#each [["mods", "Mods"], ["core", "Core"], ["all", "All"]] as [k, label] (k)}
          <button aria-pressed={show === k} onclick={() => (show = k as typeof show)}>{label}</button>
        {/each}
      </span>
      <input class="in sm" type="search" placeholder="Filter" aria-label="Filter modules" bind:value={query} />
    </span>
  </div>
  <div class="split">
    <div class="tw">
      <table class="t click">
        <thead><tr>
          {#each cols as [k, label, right] (k)}
            <th class:r={right} aria-sort={sort.key === k ? (sort.dir > 0 ? "ascending" : "descending") : undefined}
              class:hide-m={k === "maturity" || k === "size"}><button onclick={() => toggle(k)}>{label}</button></th>
          {/each}
          <th class="hide-m lc">last commit</th>
        </tr></thead>
        <tbody>
          {#each rows as m (m.id)}
            <tr class:sel={m.id === selected} onclick={() => (selected = m.id)} onkeydown={(e) => keyRow(e, m.id)} tabindex="0" aria-selected={m.id === selected}>
              <td class="nm"><b>{m.name}</b><span>{m.id}</span></td>
              <td class="mn">{m.version}</td>
              <td class="hide-m"><span class="mat {m.maturity}"><i><b></b></i>{m.maturity}</span></td>
              <td class="mn">{stamp(m.updated)}<span class="dim ago">{ago(m.updated)}</span><span class="ub hide-m" class:new={recency(m) > 85} style:--v="{recency(m)}%"></span></td>
              <td class="n">{m.commits ?? "--"} <span class="cb" class:fork={!m.core} aria-hidden="true">{#each Array(12) as _, i (i)}<i class:on={(m.commits ?? 0) / maxCommits > i / 12}></i>{/each}</span></td>
              <td class="n hide-m">{kb(m.size)}</td>
              <td class="hide-m lc small"><CommitRef c={m.last} parts={["author", "sha"]} /></td>
            </tr>
          {:else}
            <tr><td colspan="7" class="muted">Nothing matches.</td></tr>
          {/each}
        </tbody>
      </table>
    </div>
    <aside class="insp" aria-live="polite" aria-label="Selected module">
      {#if sel}
        <div class="ih"><h3>{sel.name} <span class="dim">{sel.version}</span></h3><span class="mat {sel.maturity}"><i><b></b></i>{sel.maturity}</span></div>
        <p class="sum">{plain(sel.summary)}</p>
        <dl class="kv">
          <dt>id</dt><dd class="m">{sel.id}</dd>
          <dt>updated</dt><dd>{sel.updated ? `${stamp(sel.updated)}, ${ago(sel.updated)} ago` : "--"}</dd>
          <dt>commits</dt><dd>{sel.commits ?? "--"}</dd>
          <dt>last commit</dt><dd><CommitRef c={sel.last} /></dd>
          {#if sel.last}<dt>change</dt><dd class="small">{sel.last.subject}</dd>{/if}
          <dt>size</dt><dd>{kb(sel.size)} in {sel.files} {sel.files === 1 ? "file" : "files"}</dd>
          <dt>source</dt><dd>{#if sel.source}<a class="m" href="{sel.source.url}/tree/{sel.source.rev}">{sel.source.url.replace("https://github.com/", "")} {sel.source.ref ?? sel.source.rev.slice(0, 7)}</a>{:else if sel.path}<a class="m" href="{repo}/tree/{facts.head ?? 'HEAD'}/{sel.path}">{sel.path}</a>{:else}--{/if}</dd>
          {#if connection.connected}
            {@const on = onPair(sel.id)}
            <dt>on {shortName(app.pairName || "goggles")}</dt>
            <dd>{#if on}<span class="st ok">{on.version}{on.version !== sel.version ? `, this build ${sel.version}` : ""}</span>{:else}<span class="st idle">not installed</span>{/if}</dd>
          {/if}
        </dl>
        <div class="row">
          {#if !sel.core}<a class="btn sm primary" href={resolve("/mods")}>Get mods</a>{/if}
          {#if sel.source}<a class="btn sm ghost" href="{sel.source.url}/commits/{sel.source.rev}">History</a>{:else if sel.path}<a class="btn sm ghost" href="{repo}/commits/{facts.head ?? 'HEAD'}/{sel.path}">History</a>{/if}
        </div>
      {/if}
    </aside>
  </div>
  <p class="pf">Versions, maturity and sizes from this build's bundle.json; dates and commits from git at build time. Mods from their own repositories are shallow checkouts: no commit count.</p>
</section>

<style>
  .split { display: grid; grid-template-columns: minmax(0, 3fr) minmax(260px, 1fr); }
  .split > .tw { border-right: 1px solid var(--line); }
  .insp { padding: 12px; display: grid; gap: 10px; align-content: start; }
  .ih { display: flex; justify-content: space-between; gap: 8px; align-items: baseline; }
  .ih h3 { font-size: var(--f-l); }
  .sum { color: var(--tx2); font-size: var(--f-s); }
  .ago { margin-left: 6px; }
  tbody tr:focus-visible { outline: 2px solid var(--acc); outline-offset: -2px; }
  /* the inspector beside the table says it */
  @media (min-width: 1001px) { .lc { display: none; } }
  @media (max-width: 1000px) { .split { grid-template-columns: 1fr; } .split > .tw { border-right: 0; border-bottom: 1px solid var(--line); } }
</style>
