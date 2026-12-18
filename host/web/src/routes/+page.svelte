<script lang="ts">
  import { onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { asset, resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import Icon from "#web/components/Icon.svelte";
  import BuildMods from "#web/components/BuildMods.svelte";
  import CommitRef from "#web/components/CommitRef.svelte";
  import Connect from "#web/components/Connect.svelte";
  import { connection } from "#web/connection.svelte.ts";
  import { ago, kb, shortName, stamp } from "#web/osd.ts";
  import { BUNDLE_PATH, BUNDLE_SHA256, REPO_URL, SITE_URL, SOURCE_URL, VERSION } from "#web/site.ts";
  import { IS_STACK, tagline } from "#web/stack.ts";
  import facts from "virtual:tg-facts";
  import firmware from "../../../../contract/firmware.json";

  // files the release adds beside the build are not typed assets
  const file = asset as (p: string) => string;
  const repo = facts.repo ?? SOURCE_URL ?? REPO_URL;
  const mods = facts.mods.filter((m) => !m.core);
  const core = facts.mods.filter((m) => m.core);
  const version = (facts.version ?? VERSION).replace(/-[0-9a-f]{7,}$/, "");
  const rev = facts.git ?? (facts.version ?? VERSION).match(/-([0-9a-f]{7,})$/)?.[1] ?? "";
  const area = (s: string) => /^([a-z][\w./-]*):\s/.exec(s)?.[1] ?? "";
  const rest = (s: string) => s.replace(/^[a-z][\w./-]*:\s/, "");
  const coreSize = core.reduce((n, m) => n + m.size, 0);
  const newest = mods.reduce<string | null>((a, m) => (m.updated && (!a || m.updated > a) ? m.updated : a), null);
  const short = (url: string) => url.replace("https://github.com/", "");
  const upstream = (m: (typeof mods)[number]) => !!m.source?.url.startsWith("https://github.com/tinkerglass-org/");
  // a fork mod's last commit says what it adds; an in-tree mod's is any platform change that touched it
  /** where a mod comes from, in a few characters */
  const origin = (m: (typeof mods)[number]) => !m.source ? { label: "this build", href: m.path ? `${repo}/tree/${facts.head ?? "HEAD"}/${m.path}` : repo }
    : m.source.url.startsWith("https://github.com/tinkerglass-org/") ? { label: `upstream ${m.source.ref ?? m.source.rev.slice(0, 7)}`, href: `${m.source.url}/tree/${m.source.rev}` }
    : { label: `fork ${m.source.ref?.split("/").pop() ?? ""} ${m.source.rev.slice(0, 7)}`, href: `${m.source.url}/tree/${m.source.rev}` };

  // module sizes as one bar: what the bundle carries
  const bySize = [...mods].sort((a, b) => b.size - a.size);
  const total = Math.max(1, coreSize + mods.reduce((n, m) => n + m.size, 0));
  const tones = ["var(--acc)", "var(--a3)", "var(--a2)", "var(--a1)", "var(--a4)", "var(--warn)", "var(--tx3)", "var(--tx4)"];

  // last change per mod on a date axis
  const dated = mods.filter((m) => m.updated).map((m) => ({ m, t: new Date(m.updated!).getTime() })).sort((a, b) => a.t - b.t);
  const t1 = dated.length ? dated[dated.length - 1].t : 0;
  const t0 = dated.length ? Math.min(dated[0].t, t1 - 86400000 * 7) : 0;
  const W = 640, H = 22 * Math.max(1, dated.length) + 26, L = 112, R = 14;
  const x = (t: number) => L + ((t - t0) / Math.max(1, t1 - t0)) * (W - L - R);
  const ticks = dated.length ? Array.from({ length: 5 }, (_, i) => t0 + ((t1 - t0) * i) / 4) : [];
  const day = (t: number) => { const d = new Date(t); return `${String(d.getMonth() + 1).padStart(2, "0")}-${String(d.getDate()).padStart(2, "0")}`; };

  // filled with this page's own address once it runs; the prerendered page names the public site
  let site = $state("https://tg.popi.tech/");
  const src = SOURCE_URL ?? REPO_URL;
  const cli = $derived(`git clone ${src} tg && cd tg
git checkout ${facts.head?.slice(0, 12) ?? "main"} && pnpm install
curl -fsSO ${site}bundle/tinkerglass.zip
./tg adb                  # root ADB over USB
./tg install --bundle=tinkerglass.zip

# goggles that already have mods
curl -fsSO ${site}files/core-bundle.zip
for m in ${mods.map((m) => m.id).join(" ")}; do curl -fsSO ${site}files/mods/$m.zip; done
./tg mod installed        # ids not listed above go in --remove
./tg mod apply --bundle=core-bundle.zip ${mods.map((m) => `${m.id}.zip`).join(" ")} --remove=ID,ID`);

  let sums = $state<{ file: string; sha: string }[]>([]);
  onMount(() => {
    site = new URL(file(""), location.href).href.replace(/\/?$/, "/");
    // the release adds files/ beside the site after the build; a build without it shows the bundle alone
    void fetch(file("files/SHA256SUMS"), { cache: "no-store" }).then(async (r) => {
      const text = r.ok && /text\/plain|octet-stream/.test(r.headers.get("content-type") ?? "text/plain") ? await r.text() : "";
      sums = text.split("\n").map((l) => /^([0-9a-f]{64})\s+\*?(\S+)$/.exec(l.trim())).filter((m) => !!m)
        .map((m) => ({ sha: m[1], file: m[2] })).filter((s) => !s.file.startsWith("../"));
    }).catch(() => {});
  });

  // a connect started here continues on the goggles' page, where the install waits
  let started = false;
  $effect(() => {
    if (app.screen === "connecting") started = true;
    else if (started && app.screen !== "start") { started = false; void goto(resolve("/app")); }
  });
  const live = $derived(connection.connected && !app.lost);
</script>

<svelte:head>
  <title>{IS_STACK ? "TinkerGlass, popi build" : "tinkerglass: mods for DJI Goggles 3"}</title>
  <meta name="description" content="Install TinkerGlass with Analog FPV, Network and Screen Cast on DJI Goggles 3 from the browser, or with tg." />
</svelte:head>

<div class="wrap">
  <div class="pagehead">
    <div class="t">
      <h1>{IS_STACK ? "TinkerGlass, popi build" : "TinkerGlass"}</h1>
      <p class="sub"><span>Upstream TinkerGlass plus the newest Analog FPV picture work, Network and Screen Cast, before <a href={SITE_URL}>tinkerglass.org</a> ships them.</span></p>
    </div>
    <div class="acts">
      {#if live}<a class="btn primary" href={resolve("/app")}><Icon name="goggles" size={16} /> Open {shortName(app.pairName || "goggles")}</a>
      {:else}<a class="btn primary" href="#install"><Icon name="usb" size={16} /> Install</a>{/if}
      {#if BUNDLE_SHA256}<a class="btn" href={file(BUNDLE_PATH)} download><Icon name="download" size={16} /> Bundle {kb(facts.bundleSize)}</a>{/if}
      <a class="btn ghost" href="#cli"><Icon name="terminal" size={16} /> Command line</a>
    </div>
  </div>

  <section class="plate" aria-label="This build">
    <div class="ro hot"><span>build</span><b>{version}</b><i>{rev || "--"}{facts.built ? `, ${stamp(facts.built)}` : ""}</i></div>
    <div class="ro"><span>DJI firmware</span><b>{firmware.latest}</b><i>Goggles 3</i></div>
    <div class="ro"><span>mods</span><b>{mods.length}</b><i>plus {core.length} core modules</i></div>
    <div class="ro"><span>newest mod change</span><b>{newest ? stamp(newest).slice(0, 5) : "--"}</b><i>{newest ? `${ago(newest)} ago` : ""}</i></div>
    <div class="ro"><span>SDK</span><b>{facts.sdk ?? "--"}</b><i>mod interface</i></div>
    <div class="ro"><span>bundle</span><b>{kb(facts.bundleSize).split(" ")[0]}<small>{kb(facts.bundleSize).split(" ")[1] ?? ""}</small></b><i>{BUNDLE_SHA256 ? `sha256 ${BUNDLE_SHA256.slice(0, 8)}` : "none in this build"}</i></div>
  </section>

  <div class="g12">
    <section class="c7 panel" id="install" aria-labelledby="h-install">
      <div class="ph"><h2 id="h-install">Install</h2><span class="m">connect, check the plan, one button</span></div>
      <ol class="steps" aria-label="Steps">
        <li class="on"><b>1</b><span>Connect</span><i>USB or Wi-Fi</i></li>
        <li><b>2</b><span>Plan</span><i>platform and {mods.length} mods</i></li>
        <li><b>3</b><span>Install</span><i>about a minute</i></li>
        <li><b>4</b><span>Done</span><i>menu restarts once</i></li>
      </ol>
      <div class="pb conn"><Connect /></div>
      <div class="tw"><table class="t tight">
        <thead><tr><th>installs</th><th>version</th><th class="hide-m">source</th><th>updated</th><th class="r hide-m">size</th></tr></thead>
        <tbody>
          <tr><td class="nm"><b>Platform</b><span>tgd and {core.length} core modules</span></td><td class="mn hi">{version}</td>
            <td class="mn hide-m">{#if SOURCE_URL && facts.head}<a href="{SOURCE_URL}/tree/{facts.head}">{short(SOURCE_URL)} {facts.head.slice(0, 7)}</a>{:else}{rev || "--"}{/if}</td>
            <td class="mn">{stamp(facts.built)}</td><td class="n hide-m">{kb(coreSize)}</td></tr>
          {#each mods as m (m.id)}
            {@const o = origin(m)}
            <tr><td class="nm"><b>{m.name}</b><span>{IS_STACK ? tagline(m) : m.id}</span>
              {#if m.last && m.source && !upstream(m)}<span class="chg">{rest(m.last.subject)}</span>{/if}</td><td class="mn hi">{m.version}</td>
              <td class="mn hide-m"><a href={o.href}>{o.label}</a></td>
              <td class="mn">{stamp(m.updated).slice(0, 5)}<span class="dim ago">{ago(m.updated)}</span></td><td class="n hide-m">{kb(m.size)}</td></tr>
          {/each}
        </tbody>
      </table></div>
      <p class="pf">Undo: <code>./tg rollback</code> swaps back to the version installed before. Remove: Goggles, More, Uninstall, or <code>./tg uninstall</code>.</p>
    </section>

    <div class="c5 stack">
      <section class="panel" aria-labelledby="h-need">
        <div class="ph"><h2 id="h-need">Needs</h2></div>
        <table class="t tight"><tbody>
          <tr><td>Goggles</td><td class="hi">DJI Goggles 3, firmware {firmware.latest}</td></tr>
          <tr><td>Browser</td><td class="hi">Chrome or Edge on a computer, Chrome on Android</td></tr>
          <tr><td>Cable</td><td class="hi">USB-C, data, not charge-only</td></tr>
          <tr><td>Windows</td><td class="hi">WinUSB for BULK Interface 4, once (<a href="https://zadig.akeo.ie">Zadig</a>)</td></tr>
          <tr><td>iPhone, iPad</td><td><span class="st bad">no WebUSB</span> use the command line</td></tr>
          <tr><td>Battery</td><td class="hi">20 % or more</td></tr>
        </tbody></table>
      </section>
      <section class="panel" aria-labelledby="h-up">
        <div class="ph"><h2 id="h-up">From an earlier build</h2></div>
        <table class="t tight"><tbody>
          <tr><td>mods not in this build</td><td class="hi">listed and removed in the same plan</td></tr>
          <tr><td>before</td><td class="hi">select your DJI aircraft, not analog, restart once</td></tr>
          <tr><td>settings</td><td class="hi">kept</td></tr>
          <tr><td>Network welcome page</td><td class="hi">off on a fresh install; on with a PIN in its settings</td></tr>
        </tbody></table>
      </section>
      <section class="panel" id="cli" aria-labelledby="h-cli">
        <div class="ph"><h2 id="h-cli">Command line</h2><span class="m">Node 24, pnpm, adb</span></div>
        <pre class="cmd">{cli}</pre>
        <p class="pf"><code>./tg status</code> checks the result. Windows: <code>.\tg</code>.</p>
      </section>
      <p class="pf legal">Enabling ADB is an unauthorized modification of your own device. It may void your warranty. No warranty.</p>
    </div>

    <section class="c6 panel corner" aria-labelledby="h-size">
      <div class="ph"><h2 id="h-size">Bundle by size</h2><span class="end m hi">{kb(total)}</span></div>
      <div class="pb">
        <div class="stackbar" role="img" aria-label="Module sizes">
          <i style:--w="{(coreSize / total) * 100}%" style:--c="var(--line2)" title="core {kb(coreSize)}"></i>
          {#each bySize as m, i (m.id)}<i style:--w="{(m.size / total) * 100}%" style:--c={tones[i % tones.length]} title="{m.name} {kb(m.size)}"></i>{/each}
        </div>
        <div class="legend">
          <span style:--c="var(--line2)">core <b>{kb(coreSize)}</b></span>
          {#each bySize as m, i (m.id)}<span style:--c={tones[i % tones.length]}>{m.name} <b>{kb(m.size)}</b></span>{/each}
        </div>
      </div>
    </section>

    <section class="c6 panel corner" aria-labelledby="h-when">
      <div class="ph"><h2 id="h-when">Last change per mod</h2><span class="end m">{dated.length ? `${day(t0)} to ${day(t1)}` : "--"}</span></div>
      <div class="pb">
        {#if dated.length}
          <svg class="ch" viewBox="0 0 {W} {H}" role="img" aria-label="Last change of each mod">
            {#each ticks as t (t)}<line class="gl" x1={x(t)} x2={x(t)} y1="4" y2={H - 18} /><text x={x(t)} y={H - 4} text-anchor="middle">{day(t)}</text>{/each}
            {#each dated as d, i (d.m.id)}
              <text x={L - 8} y={14 + i * 22} text-anchor="end">{d.m.name}</text>
              <line class="ax" x1={L} x2={x(d.t)} y1={10 + i * 22} y2={10 + i * 22} />
              <rect x={x(d.t) - 4} y={6 + i * 22} width="8" height="8" fill={d.m.source && !d.m.source.url.startsWith("https://github.com/tinkerglass-org/") || !d.m.source ? "var(--acc)" : "var(--tx3)"} />
            {/each}
          </svg>
          <p class="lg"><span style:--c="var(--acc)">this build or fork</span><span style:--c="var(--tx3)">upstream release</span></p>
        {:else}<p class="muted">Built without git history.</p>{/if}
      </div>
    </section>

    <BuildMods {repo} />

    <section class="c7 panel" aria-labelledby="h-new">
      <div class="ph"><h2 id="h-new">Platform changes</h2><span class="m">latest {facts.commits.length} commits</span>
        <span class="end"><a class="m" href="{repo}/commits/{facts.head ?? ''}">All commits</a></span></div>
      {#if facts.commits.length}
        <div class="tw"><table class="t tight">
          <thead><tr><th>date</th><th>area</th><th>change</th><th class="hide-m">repo</th><th>commit</th></tr></thead>
          <tbody>{#each facts.commits as c (c.sha)}
            <tr><td class="mn">{stamp(c.date).slice(0, 5)}</td><td class="mn hi">{area(c.subject) || "--"}</td><td>{rest(c.subject)}</td>
              <td class="hide-m"><CommitRef {c} parts={["repo"]} owner /></td>
              <td><CommitRef {c} parts={["sha", "pr"]} /></td></tr>
          {/each}</tbody>
        </table></div>
      {:else}<p class="pb muted">Built without git history.</p>{/if}
    </section>

    <section class="c5 panel" id="downloads" aria-labelledby="h-dl">
      <div class="ph"><h2 id="h-dl">Downloads</h2><span class="m">{facts.version ?? VERSION}</span></div>
      <div class="tw"><table class="t tight">
        <thead><tr><th>file</th><th>sha256</th><th><span class="sr">get</span></th></tr></thead>
        <tbody>
          {#if BUNDLE_SHA256}
            <tr><td class="nm"><b>tinkerglass.zip</b><span>platform and {mods.length} mods, {kb(facts.bundleSize)}</span></td>
              <td class="mn sha" title={BUNDLE_SHA256}>{BUNDLE_SHA256.slice(0, 12)}</td>
              <td class="act"><a class="btn sm" href={file(BUNDLE_PATH)} download aria-label="Download tinkerglass.zip"><Icon name="download" size={14} /></a></td></tr>
          {/if}
          {#each sums as s (s.file)}
            <tr><td class="nm"><b>{s.file.split("/").pop()}</b><span>files/{s.file}</span></td>
              <td class="mn sha" title={s.sha}>{s.sha.slice(0, 12)}</td>
              <td class="act"><a class="btn sm" href={file(`files/${s.file}`)} download aria-label="Download {s.file}"><Icon name="download" size={14} /></a></td></tr>
          {/each}
          {#if !BUNDLE_SHA256 && !sums.length}<tr><td colspan="3" class="muted">This build carries no bundle.</td></tr>{/if}
        </tbody>
      </table></div>
      <p class="pf">Check: <code>sha256sum -c SHA256SUMS</code>{#if sums.length}, <a href={file("files/SHA256SUMS")}>SHA256SUMS</a>{/if}</p>
    </section>
  </div>
</div>

<style>
  .steps { list-style: none; margin: 0; padding: 0; display: grid; grid-template-columns: repeat(4, minmax(0, 1fr)); border-bottom: 1px solid var(--line); }
  .steps li { padding: 8px 12px; border-right: 1px solid var(--line); display: grid; grid-template-columns: auto 1fr; column-gap: 8px; align-items: baseline; }
  .steps li:last-child { border-right: 0; }
  .steps b { grid-row: span 2; font: 700 1.3rem/1 var(--f-ui); color: var(--tx4); }
  .steps span { color: var(--tx1); font-weight: 700; }
  .steps i { font: 400 var(--f-xs) var(--f-mono); color: var(--tx3); font-style: normal; }
  .steps li.on { box-shadow: inset 0 -2px var(--acc); }
  .steps li.on b { color: var(--acc); }
  .conn { border-bottom: 1px solid var(--line); }
  .cmd { margin: 0; padding: 10px 12px; background: var(--sunk); font: 400 var(--f-s)/1.6 var(--f-mono); color: var(--tx2); white-space: pre-wrap; overflow-wrap: anywhere; }
  .ago { margin-left: 6px; }
  .t .nm .chg { color: var(--tx2); font: 400 var(--f-xs)/1.35 var(--f-ui); margin-top: 2px; max-width: 46ch; }
  .legal { border: 0; padding: 0 2px; }
  .sha { color: var(--tx3); }
  .stackbar { display: flex; height: 22px; background: var(--line); gap: 1px; }
  .stackbar i { width: var(--w); background: var(--c); min-width: 2px; }
  .legend { display: flex; flex-wrap: wrap; gap: 4px 14px; margin-top: 10px; font: 400 var(--f-xs) var(--f-mono); color: var(--tx3); }
  .legend span::before { content: ""; display: inline-block; width: 8px; height: 8px; background: var(--c); margin-right: 6px; vertical-align: -1px; }
  .legend b { color: var(--tx1); font-weight: 500; }
  .ro b small { font: 400 var(--f-s) var(--f-mono); color: var(--tx3); margin-left: 5px; }
  @media (max-width: 760px) { .steps { grid-template-columns: repeat(2, minmax(0, 1fr)); } .steps li:nth-child(2) { border-right: 0; } .steps li:nth-child(-n+2) { border-bottom: 1px solid var(--line); } }
</style>
