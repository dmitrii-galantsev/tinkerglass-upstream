<script lang="ts">
  import { onMount } from "svelte";
  import { asset, resolve } from "$app/paths";
  import Icon from "#web/components/Icon.svelte";
  import HudCapture from "#web/components/HudCapture.svelte";
  import BuildMods from "#web/components/BuildMods.svelte";
  import CommitRef from "#web/components/CommitRef.svelte";
  import { extraSources } from "#web/extra-sources.ts";
  import { discover, type Discovery } from "#web/mod-builds.ts";
  import { ago, kb, stamp } from "#web/osd.ts";
  import { BUNDLE_PATH, BUNDLE_SHA256, REPO_URL, SITE_URL, SOURCE_URL, VERSION } from "#web/site.ts";
  import { IS_STACK } from "#web/stack.ts";
  import facts from "virtual:tg-facts";
  import firmware from "../../../../contract/firmware.json";

  // files the release adds beside the build are not typed assets
  const file = asset as (p: string) => string;
  const repo = facts.repo ?? SOURCE_URL ?? REPO_URL;
  const mods = facts.mods.filter((m) => !m.core);
  const core = facts.mods.filter((m) => m.core);
  const totalCommits = facts.mods.reduce((n, m) => n + (m.commits ?? 0), 0);
  const maxCommits = Math.max(1, ...facts.mods.map((m) => m.commits ?? 0));
  const version = (facts.version ?? VERSION).replace(/-[0-9a-f]{7,}$/, "");
  const rev = facts.git ?? (facts.version ?? VERSION).match(/-([0-9a-f]{7,})$/)?.[1] ?? "";
  const area = (s: string) => /^([a-z][\w./-]*):\s/.exec(s)?.[1] ?? "";
  const rest = (s: string) => s.replace(/^[a-z][\w./-]*:\s/, "");

  const why: [string, string, string][] = [
    ["what", "The fork's build, rebuilt from its stack", "Tagged releases"],
    ["mods", "Mods before they reach upstream: radio, network, cast", "Reviewed, merged mods"],
    ["PRs", "Try PR builds on your goggles, until reboot", "Releases only"],
    ["goggles", "Several pairs, USB and network", "One pair over USB"],
    ["risk", "Alpha and beta, expect breakage", "Reviewed, guarded"],
    ["use when", "Testing new work or a PR", "Daily flying"],
  ];

  let sums = $state<{ file: string; sha: string }[]>([]);
  let pulls = $state<Discovery["pulls"] | null>(null);
  let pullError = $state("");
  onMount(() => {
    // the release adds files/ beside the site after the build; a build without it shows the bundle alone
    void fetch(file("files/SHA256SUMS"), { cache: "no-store" }).then(async (r) => {
      const text = r.ok && /text\/plain|octet-stream/.test(r.headers.get("content-type") ?? "text/plain") ? await r.text() : "";
      sums = text.split("\n").map((l) => /^([0-9a-f]{64})\s+\*?(\S+)$/.exec(l.trim())).filter((m) => !!m)
        .map((m) => ({ sha: m[1], file: m[2] })).filter((s) => !s.file.startsWith("../"));
    }).catch(() => {});
    if (IS_STACK) void discover(extraSources()).then((d) => {
      pulls = d.pulls.sort((a, b) => b.updatedAt.localeCompare(a.updatedAt)).slice(0, 8);
    }, (e) => { pullError = String(e instanceof Error ? e.message : e); });
  });
</script>

<svelte:head>
  <title>{IS_STACK ? "TinkerGlass, popi build" : "tinkerglass: mods for DJI Goggles 3"}</title>
  <meta name="description" content="Install and manage mods on DJI Goggles 3 from the browser: the build, its mods, downloads with SHA-256." />
</svelte:head>

<div class="wrap">
  <div class="pagehead">
    <div class="t">
      <h1>{IS_STACK ? "TinkerGlass, popi build" : "TinkerGlass"}</h1>
      <p class="sub"><span>Mods for DJI Goggles 3, installed from the browser.</span>
        {#if IS_STACK}<span class="m">stable path: <a href={SITE_URL}>tinkerglass.org</a></span>{/if}</p>
    </div>
    <div class="acts">
      <a class="btn primary" href={resolve("/connect")}><Icon name="usb" size={16} /> Connect goggles</a>
      {#if BUNDLE_SHA256}<a class="btn" href={file(BUNDLE_PATH)} download><Icon name="download" size={16} /> Bundle {kb(facts.bundleSize)}</a>{/if}
      <a class="btn" href={resolve("/mods")}><Icon name="pr" size={16} /> Try a PR</a>
    </div>
  </div>

  <section class="plate" aria-label="This build">
    <div class="ro"><span>build</span><b>{version}</b><i>{rev || "--"}{facts.built ? `, ${stamp(facts.built)}` : ""}</i></div>
    <div class="ro"><span>DJI firmware</span><b>{firmware.latest}</b><i>supported</i></div>
    <div class="ro"><span>mods</span><b>{mods.length}</b><i>plus {core.length} core modules</i></div>
    <div class="ro hot"><span>commits</span><b>{totalCommits || "--"}</b><i>touching these modules</i></div>
    <div class="ro"><span>SDK</span><b>{facts.sdk ?? "--"}</b><i>mod interface</i></div>
    <div class="ro"><span>bundle</span><b>{kb(facts.bundleSize).split(" ")[0]}<small>{kb(facts.bundleSize).split(" ")[1] ?? ""}</small></b><i>{BUNDLE_SHA256 ? `sha256 ${BUNDLE_SHA256.slice(0, 8)}` : "none in this build"}</i></div>
  </section>

  <div class="g12">
    <div class="c7 stack">
      {#if IS_STACK}
      <section class="panel" aria-labelledby="h-why">
        <div class="ph"><h2 id="h-why">Why this site</h2><span class="m">vs tinkerglass.org</span>
          <span class="end"><a class="btn sm ghost" href={SITE_URL}>Stable site <Icon name="external" size={14} /></a></span></div>
        <div class="tw"><table class="vs">
          <thead><tr><th><span class="sr">aspect</span></th><th class="us">this site</th><th>tinkerglass.org</th></tr></thead>
          <tbody>{#each why as [k, us, up] (k)}<tr><th scope="row">{k}</th><td class="us">{us}</td><td class="up">{up}</td></tr>{/each}</tbody>
        </table></div>
      </section>
      {/if}
      <section class="panel" aria-labelledby="h-new">
        <div class="ph"><h2 id="h-new">New in this build</h2><span class="m">latest {facts.commits.length} commits</span>
          <span class="end"><a class="m" href="{repo}/commits/{facts.head ?? ''}">All commits</a></span></div>
        {#if facts.commits.length}
          <div class="tw"><table class="t tight">
            <thead><tr><th>date</th><th>area</th><th>change</th><th class="hide-m">author</th><th class="hide-m">repo owner</th><th>commit</th></tr></thead>
            <tbody>{#each facts.commits as c (c.sha)}
              <tr><td class="mn">{stamp(c.date).slice(0, 5)}</td><td class="mn hi">{area(c.subject) || "--"}</td><td>{rest(c.subject)}</td>
                <td class="hide-m small">{c.author || "--"}</td>
                <td class="hide-m"><CommitRef {c} parts={["repo"]} owner /></td>
                <td><CommitRef {c} parts={["sha", "pr"]} /></td></tr>
            {/each}</tbody>
          </table></div>
        {:else}<p class="pb muted">Built without git history.</p>{/if}
      </section>
    </div>

    {#if IS_STACK}
      <section class="c5 panel corner" aria-labelledby="h-hud">
        <div class="ph"><h2 id="h-hud">Fox Hunt on the goggles</h2><span class="m">real capture, 960 x 540</span>
          <span class="end"><a class="m" href={resolve("/foxhunt")}>Fox Hunt</a></span></div>
        <HudCapture />
      </section>
    {:else}
      <section class="c5 panel" aria-labelledby="h-need">
        <div class="ph"><h2 id="h-need">What you need</h2></div>
        <table class="t tight"><tbody>
          <tr><td>Goggles</td><td class="hi">DJI Goggles 3, firmware {firmware.latest}</td></tr>
          <tr><td>Browser</td><td class="hi">Chrome or Edge on a computer, Chrome on Android</td></tr>
          <tr><td>Cable</td><td class="hi">USB-C, data, not charge-only</td></tr>
          <tr><td>Windows</td><td class="hi">WinUSB for BULK Interface 4, once (<a href="https://zadig.akeo.ie">Zadig</a>)</td></tr>
          <tr><td>iPhone, iPad</td><td><span class="st bad">no WebUSB</span></td></tr>
        </tbody></table>
        <p class="pf">Enabling ADB is an unauthorized modification of your own device. It may void your warranty. No warranty.</p>
      </section>
    {/if}

    <BuildMods {repo} />

    <section class="c3 panel corner" aria-labelledby="h-com">
      <div class="ph"><h2 id="h-com">Commits per module</h2><span class="end m hi">{totalCommits} total</span></div>
      <div class="pb bars">
        {#each [...facts.mods].sort((a, b) => (b.commits ?? 0) - (a.commits ?? 0)) as m (m.id)}
          <span class="m">{m.name}</span>
          <span class="bar"><i style:--v="{((m.commits ?? 0) / maxCommits) * 100}%" style:--c={m.core ? "var(--tx4)" : "var(--acc)"}></i></span>
          <span class="m r">{m.commits ?? "--"}</span>
        {/each}
      </div>
      <p class="pf">mods in orange, core in grey</p>
    </section>

    <section class="c9 panel" id="downloads" aria-labelledby="h-dl">
      <div class="ph"><h2 id="h-dl">Downloads</h2><span class="m">{facts.version ?? VERSION}</span></div>
      <div class="tw"><table class="t tight">
        <thead><tr><th>file</th><th class="r">size</th><th>sha256</th><th><span class="sr">get</span></th></tr></thead>
        <tbody>
          {#if BUNDLE_SHA256}
            <tr><td class="nm"><b>tinkerglass.zip</b><span>platform and {mods.length} mods, the app installs it</span></td><td class="n">{kb(facts.bundleSize)}</td>
              <td class="mn sha" title={BUNDLE_SHA256}>{BUNDLE_SHA256.slice(0, 8)} {BUNDLE_SHA256.slice(8, 16)} {BUNDLE_SHA256.slice(16, 24)}</td>
              <td class="act"><a class="btn sm" href={file(BUNDLE_PATH)} download><Icon name="download" size={14} /> Get</a></td></tr>
          {/if}
          {#each sums as s (s.file)}
            <tr><td class="nm"><b>{s.file.split("/").pop()}</b><span>files/{s.file}</span></td><td class="n">--</td>
              <td class="mn sha" title={s.sha}>{s.sha.slice(0, 8)} {s.sha.slice(8, 16)} {s.sha.slice(16, 24)}</td>
              <td class="act"><a class="btn sm" href={file(`files/${s.file}`)} download><Icon name="download" size={14} /> Get</a></td></tr>
          {/each}
          {#if !BUNDLE_SHA256 && !sums.length}<tr><td colspan="4" class="muted">This build carries no bundle.</td></tr>{/if}
        </tbody>
      </table></div>
      <p class="pf">Check a file: <code>sha256sum -c SHA256SUMS</code>{#if sums.length}, <a href={file("files/SHA256SUMS")}>SHA256SUMS</a>{/if}</p>
    </section>

    {#if IS_STACK}
      <section class="c12 panel" aria-labelledby="h-pr">
        <div class="ph"><h2 id="h-pr">PR stack</h2><span class="m">this site's sources, from GitHub</span></div>
        {#if pulls?.length}
          <div class="tw"><table class="t tight">
            <thead><tr><th>PR</th><th>title</th><th class="hide-m">author</th><th>state</th><th class="hide-m">updated</th></tr></thead>
            <tbody>{#each pulls as p (`${p.repository}#${p.number}`)}
              <tr><td class="mn"><a href={p.url}>#{p.number}</a></td>
                <td>{p.title}<span class="repo"><a href="https://github.com/{p.repository}">{p.repository}</a>{#if p.commit}, <a href="https://github.com/{p.repository}/commit/{p.commit}">{p.commit.slice(0, 8)}</a>{/if}</span></td>
                <td class="hide-m"><span class="who">{#if /^[a-z0-9-]{1,39}$/i.test(p.author)}<img src="https://github.com/{p.author}.png?size=40" alt="" width="18" height="18" loading="lazy" />{/if}{p.author || "--"}</span></td>
                <td><span class="st {p.draft ? 'idle' : 'live'}">{p.draft ? "Draft" : "Open"}</span></td>
                <td class="mn dim hide-m">{ago(p.updatedAt)}</td></tr>
            {/each}</tbody>
          </table></div>
        {:else if pulls}<p class="pb muted">No open pull requests.</p>
        {:else if pullError}<p class="pb muted">GitHub did not answer: {pullError}</p>
        {:else}<p class="pb muted" role="status">Asking GitHub</p>{/if}
        <p class="pf"><a href={resolve("/mods")}>Try any of them from Get mods</a></p>
      </section>
    {/if}
  </div>
</div>

<style>
  .vs { width: 100%; border-collapse: collapse; font-size: var(--f-m); }
  .vs th, .vs td { padding: 6px 10px; border-bottom: 1px solid var(--line); text-align: left; vertical-align: top; }
  .vs thead th { font: 400 var(--f-xs) var(--f-mono); color: var(--tx3); background: var(--sunk); }
  .vs thead th.us { color: var(--acc); }
  .vs tbody th { font: 400 var(--f-xs)/1.9 var(--f-mono); color: var(--tx3); white-space: nowrap; }
  .vs td.us { color: var(--tx1); box-shadow: inset 2px 0 var(--acc); background: rgb(255 106 43 / 0.04); }
  .vs td.up { color: var(--tx3); }
  .vs tr:last-child > * { border-bottom: 0; }
  .bars { display: grid; grid-template-columns: max-content 1fr 34px; gap: 5px 10px; align-items: center; }
  .bars .r { text-align: right; }
  .sha { color: var(--tx3); }
  .repo { display: block; font: 400 var(--f-xs) var(--f-mono); color: var(--tx4); }
  .repo a { color: var(--tx3); }
  .who { display: inline-flex; gap: 6px; align-items: center; white-space: nowrap; }
  .who img { border-radius: 50%; background: var(--s3); }
  .ro b small { font: 400 var(--f-s) var(--f-mono); color: var(--tx3); margin-left: 5px; }
</style>
