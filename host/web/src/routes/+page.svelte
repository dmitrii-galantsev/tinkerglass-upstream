<script lang="ts">
  import { onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { asset, resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import Icon, { type IconName } from "#web/components/Icon.svelte";
  import BuildMods from "#web/components/BuildMods.svelte";
  import CommitRef from "#web/components/CommitRef.svelte";
  import Connect from "#web/components/Connect.svelte";
  import { connection } from "#web/connection.svelte.ts";
  import { ago, kb, shortName, stamp } from "#web/osd.ts";
  import { BUNDLE_PATH, BUNDLE_SHA256, REPO_URL, SITE_URL, SOURCE_URL, VERSION } from "#web/site.ts";
  import { IS_STACK, tagline } from "#web/stack.ts";
  import facts from "virtual:tg-facts";
  import matrix from "../../../../contract/firmware.json";
  const firmware = matrix.platforms.zv902;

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
  const tones = ["var(--accent)", "var(--a3)", "var(--a2)", "var(--a1)", "var(--a4)", "var(--warn)", "var(--tx3)", "var(--line-strong)"];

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
pnpm tg adb               # root ADB over USB
pnpm tg install --bundle=tinkerglass.zip

# goggles that already have mods
curl -fsSO ${site}files/core-bundle.zip
for m in ${mods.map((m) => m.id).join(" ")}; do curl -fsSO ${site}files/mods/$m.zip; done
pnpm tg install --bundle=core-bundle.zip ${mods.map((m) => `${m.id}.zip`).join(" ")}   # other installed mods stay`);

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
  const needs: [IconName, string][] = [
    ["goggles", `DJI Goggles 3 with firmware ${firmware.latest} (do not update to 01.00.1700 yet)`],
    ["monitor", "Chrome or Edge on a computer, Chrome on Android, or the command line"],
    ["usb", "USB-C cable that carries data, not charge-only"],
    ["shield", "On Windows: WinUSB for the goggles' BULK Interface (Interface 4), once (Zadig). A browser cannot use DJI's own driver"],
  ];
  // host/desktop/build.mjs names the files; a development build's are artifacts of its CI run
  const release = `${REPO_URL}/releases/latest`;
  const downloads = [
    { system: "Windows", files: [["tinkerglass-windows-x64.exe", "x64"]] },
    { system: "macOS", files: [["tinkerglass-macos-arm64.dmg", "Apple silicon"]] },
    { system: "Linux (AppImage)", files: [["tinkerglass-linux-x64.AppImage", "x64"]] },
    { system: "Debian, Ubuntu (.deb)", files: [["tinkerglass-linux-x64.deb", "x64"]] },
  ];
</script>

<svelte:head>
  <title>{IS_STACK ? "tinkerglass popi build: mods for DJI Goggles 3" : "tinkerglass: mods for DJI Goggles 3"}</title>
  <meta name="description" content="Install TinkerGlass with Analog FPV, Network and Screen Cast on DJI Goggles 3 from the browser, or with tg." />
</svelte:head>

<section class="hero">
  <div class="wrap hero-in">
    <div class="copy">
      <span class="eyebrow">{IS_STACK ? "popi build" : "tinkerglass"} · for DJI Goggles 3 · firmware {firmware.latest}</span>
      <h1>Mods for your goggles, <span class="grad-text">installed from the browser.</span></h1>
      <p class="lede">
        {#if IS_STACK}
          Upstream TinkerGlass plus the newest Analog FPV picture work, Network and Screen Cast. A separate build,
          not <a href={SITE_URL}>tinkerglass.org</a>.
        {:else}
          Plug the goggles in, click Install, and find new entries in their menu.
        {/if}
        Nothing to download, no account, and everything can be removed again.
      </p>
      <div class="row cta">
        <a class="btn primary big" href="#install"><Icon name="usb" /> Install</a>
        <a class="btn big" href={resolve("/mods")}>See the mods</a>
        {#if live}<a class="btn big" href={resolve("/app")}><Icon name="goggles" /> Open {shortName(app.pairName || "goggles")}</a>{/if}
      </div>
      <p class="small muted">Works in Chrome or Edge on a computer, and Chrome on Android, or from the command line. Free and
        <a href={REPO_URL}>open source</a>{#if IS_STACK}; the stable site is <a href={SITE_URL}>tinkerglass.org</a>{/if}.</p>
    </div>
    <div class="art" aria-hidden="true">
      <svg viewBox="0 0 360 260" width="100%">
        <defs>
          <linearGradient id="lens" x1="0" y1="0" x2="1" y2="1">
            <stop offset="0" stop-color="var(--accent)" />
            <stop offset="1" stop-color="var(--accent-2)" stop-opacity="0.85" />
          </linearGradient>
        </defs>
        <rect x="18" y="58" width="324" height="140" rx="58" fill="var(--surface)" stroke="var(--line-strong)" stroke-width="2" />
        <path d="M150 198c8-16 18-24 30-24s22 8 30 24" fill="var(--bg)" stroke="var(--line-strong)" stroke-width="2" />
        <rect class="lens" x="44" y="82" width="120" height="92" rx="40" fill="url(#lens)" />
        <rect class="lens" x="196" y="82" width="120" height="92" rx="40" fill="url(#lens)" />
        <g fill="var(--accent-ink)" opacity="0.95">
          <rect x="70" y="106" width="68" height="8" rx="4" />
          <rect x="70" y="122" width="48" height="8" rx="4" opacity="0.7" />
          <rect x="70" y="138" width="58" height="8" rx="4" opacity="0.5" />
        </g>
        <circle class="ring" cx="256" cy="128" r="22" fill="none" stroke="var(--accent-ink)" stroke-width="6" />
        <circle cx="256" cy="128" r="8" fill="var(--accent-ink)" />
        <rect x="170" y="20" width="20" height="40" rx="6" fill="var(--surface-2)" stroke="var(--line-strong)" stroke-width="2" />
        <path d="M180 20V6" stroke="var(--line-strong)" stroke-width="4" stroke-linecap="round" />
      </svg>
    </div>
  </div>
</section>

<div class="wrap main">
  <section class="block" aria-label="This build">
    <h2>This build</h2>
    <div class="plate">
      <div class="ro hot"><span>build</span><b>{version}</b><i>{rev || "--"}{facts.built ? `, ${stamp(facts.built)}` : ""}</i></div>
      <div class="ro"><span>DJI firmware</span><b>{firmware.latest}</b><i>Goggles 3</i></div>
      <div class="ro"><span>mods</span><b>{mods.length}</b><i>plus {core.length} core modules</i></div>
      <div class="ro"><span>newest mod change</span><b>{newest ? stamp(newest).slice(0, 5) : "--"}</b><i>{newest ? `${ago(newest)} ago` : ""}</i></div>
      <div class="ro"><span>SDK</span><b>{facts.sdk ?? "--"}</b><i>mod interface</i></div>
      <div class="ro"><span>bundle</span><b>{kb(facts.bundleSize).split(" ")[0]}<small>{kb(facts.bundleSize).split(" ")[1] ?? ""}</small></b><i>{BUNDLE_SHA256 ? `sha256 ${BUNDLE_SHA256.slice(0, 8)}` : "none in this build"}</i></div>
    </div>
    <div class="row build-acts">
      {#if BUNDLE_SHA256}<a class="btn" href={file(BUNDLE_PATH)} download><Icon name="download" size={16} /> Download bundle <span class="muted small">{kb(facts.bundleSize)}</span></a>{/if}
      <a class="btn" href="#downloads">Downloads and sha256</a>
      <a class="btn" href="#cli"><Icon name="terminal" size={16} /> Command line</a>
      <a class="btn" href="#changes">Recent changes</a>
    </div>
  </section>

  <section class="block" id="install">
    <h2>Install</h2>
    <div class="g12">
      <section class="c12 panel" aria-labelledby="h-install">
        <div class="ph"><h2 id="h-install">Install</h2><span class="m">connect, check the plan, one button</span></div>
        <ol class="steps" aria-label="Steps">
          <li class="on"><b>1</b><span>Connect</span><i>USB or Wi-Fi</i></li>
          <li><b>2</b><span>Plan</span><i>platform and {mods.length} mods</i></li>
          <li><b>3</b><span>Install</span><i>about a minute</i></li>
          <li><b>4</b><span>Done</span><i>menu restarts once</i></li>
        </ol>
        <div class="conn"><Connect /></div>
        <div class="tw"><table class="t tight">
          <thead><tr><th>installs</th><th>version</th><th class="hide-m">source</th><th>updated</th><th class="r hide-m">size</th></tr></thead>
          <tbody>
            <tr><td class="nm"><b>Platform</b><span>tgd and {core.length} core modules</span></td><td class="mn hi">{version}</td>
              <td class="mn hide-m">{#if SOURCE_URL && facts.head}<a href="{SOURCE_URL}/tree/{facts.head}">{short(SOURCE_URL)} {facts.head.slice(0, 7)}</a>{:else}{rev || "--"}{/if}</td>
              <td class="mn">{stamp(facts.built)}</td><td class="n hide-m">{kb(coreSize)}</td></tr>
            {#each mods as m (m.id)}
              {@const o = origin(m)}
              <tr><td class="nm"><b>{m.name}</b><span>{IS_STACK ? tagline(m) : m.id}</span>
                {#if m.last && m.source && !upstream(m) && rest(m.last.subject) !== m.version}<span class="chg">{rest(m.last.subject)}</span>{/if}</td><td class="mn hi">{m.version}</td>
                <td class="mn hide-m"><a href={o.href}>{o.label}</a></td>
                <td class="mn">{stamp(m.updated).slice(0, 5)}<span class="dim ago">{ago(m.updated)}</span></td><td class="n hide-m">{kb(m.size)}</td></tr>
            {/each}
          </tbody>
        </table></div>
        <p class="pf">Undo: <code>pnpm tg rollback</code> swaps back to the version installed before. Remove: Goggles, More, Uninstall, or <code>pnpm tg uninstall</code>.</p>
      </section>

      <section class="c6 panel" aria-labelledby="h-need">
        <div class="ph"><h2 id="h-need">What you need</h2></div>
        <div class="pb"><ul class="needs">
          {#each needs as [icon, text] (text)}
            <li><span class="ico"><Icon name={icon} size={18} /></span><span>{text}</span></li>
          {/each}
          <li><span class="ico"><Icon name="unlink" size={18} /></span><span><span class="st bad">iPhone, iPad</span> no WebUSB: use the command line</span></li>
          <li><span class="ico"><Icon name="power" size={18} /></span><span>Battery 20 % or more</span></li>
        </ul></div>
      </section>
      <section class="c6 panel" aria-labelledby="h-up">
        <div class="ph"><h2 id="h-up">From an earlier build</h2></div>
        <div class="pb"><ul class="needs">
          <li><span class="ico"><Icon name="trash" size={18} /></span><span>Installed mods that are not in this build stay. Only ones from before the marketplace are removed, and the plan lists them</span></li>
          <li><span class="ico"><Icon name="refresh" size={18} /></span><span>Before: select your DJI aircraft, not analog, restart once</span></li>
          <li><span class="ico"><Icon name="shield" size={18} /></span><span>Settings are kept</span></li>
          <li><span class="ico"><Icon name="wifi" size={18} /></span><span>Network welcome page: off on a fresh install; on with a PIN in its settings</span></li>
        </ul></div>
      </section>
      <section class="c12 panel" id="cli" aria-labelledby="h-cli">
        <div class="ph"><h2 id="h-cli">Command line</h2><span class="m">Node 24, pnpm, adb</span></div>
        <pre class="cmd">{cli}</pre>
        <p class="pf"><code>pnpm tg status</code> checks the result.</p>
      </section>
      <section class="c12 panel" id="desktop" aria-labelledby="h-desktop">
        <div class="ph"><h2 id="h-desktop">Desktop app</h2><span class="m">upstream's, for Windows, macOS and Linux</span></div>
        <div class="pb small">
          <p>The app is tinkerglass in a window of its own. On Windows it works with the USB driver of DJI Assistant 2, which a browser cannot use.
            {#if IS_STACK}It installs upstream's build, not this one.{/if}</p>
          <p>{#each downloads as d, i (d.system)}{i ? " · " : ""}{#each d.files as [name, note] (name)}<a href="{release}/download/{name}">{d.system}, {note}</a>{/each}{/each}
            · <a href={release}>all files and release notes</a></p>
        </div>
      </section>

      <section class="c6 panel" id="changes" aria-labelledby="h-size">
        <div class="ph"><h2 id="h-size">Bundle by size</h2><span class="end m hi">{kb(total)}</span></div>
        <div class="pb chartbox">
          <div class="stackbar" role="img" aria-label="Module sizes">
            <i style:--w="{(coreSize / total) * 100}%" style:--c="var(--line-strong)" title="core {kb(coreSize)}"></i>
            {#each bySize as m, i (m.id)}<i style:--w="{(m.size / total) * 100}%" style:--c={tones[i % tones.length]} title="{m.name} {kb(m.size)}"></i>{/each}
          </div>
          <div class="lg legend">
            <span style:--c="var(--line-strong)">core <b>{kb(coreSize)}</b></span>
            {#each bySize as m, i (m.id)}<span style:--c={tones[i % tones.length]}>{m.name} <b>{kb(m.size)}</b></span>{/each}
          </div>
        </div>
      </section>

      <section class="c6 panel" aria-labelledby="h-when">
        <div class="ph"><h2 id="h-when">Last change per mod</h2><span class="end m">{dated.length ? `${day(t0)} to ${day(t1)}` : "--"}</span></div>
        <div class="pb chartbox">
          {#if dated.length}
            <svg class="ch" viewBox="0 0 {W} {H}" role="img" aria-label="Last change of each mod">
              {#each ticks as t (t)}<line class="gl" x1={x(t)} x2={x(t)} y1="4" y2={H - 18} /><text x={x(t)} y={H - 4} text-anchor="middle">{day(t)}</text>{/each}
              {#each dated as d, i (d.m.id)}
                <text x={L - 8} y={14 + i * 22} text-anchor="end">{d.m.name}</text>
                <line class="ax" x1={L} x2={x(d.t)} y1={10 + i * 22} y2={10 + i * 22} />
                <rect x={x(d.t) - 4} y={6 + i * 22} width="9" height="9" rx="2.5" fill={d.m.source && !d.m.source.url.startsWith("https://github.com/tinkerglass-org/") || !d.m.source ? "var(--accent)" : "var(--muted)"} />
              {/each}
            </svg>
            <p class="lg legend"><span style:--c="var(--accent)">this build or fork</span><span style:--c="var(--muted)">upstream release</span></p>
          {:else}<p class="muted">Built without git history.</p>{/if}
        </div>
      </section>

      <BuildMods {repo} />

      <section class="c7 panel" aria-labelledby="h-new">
        <div class="ph"><h2 id="h-new">Platform changes</h2><span class="m">latest {facts.commits.length} commits</span>
          <span class="end"><a class="small" href="{repo}/commits/{facts.head ?? ''}">All commits</a></span></div>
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
  </section>

  <section class="block">
    <p class="small muted fine">Enabling ADB is an unauthorized modification of your own device. It may void your warranty, and
      DJI's terms may allow them to act on your account. Use it only on goggles you own. The software
      comes without warranty.</p>
  </section>
</div>

<style>
  .hero::before { content: ""; position: absolute; inset: 0; pointer-events: none;
    background-image: linear-gradient(var(--grid) 1px, transparent 1px), linear-gradient(90deg, var(--grid) 1px, transparent 1px);
    background-size: 44px 44px; -webkit-mask-image: radial-gradient(70% 90% at 70% 40%, #000, transparent 75%); mask-image: radial-gradient(70% 90% at 70% 40%, #000, transparent 75%); }
  .hero { position: relative; overflow: hidden; border-bottom: 1px solid var(--line);
    background: radial-gradient(55% 75% at 80% 30%, var(--hero-glow), transparent 70%), radial-gradient(45% 60% at 100% 100%, var(--hero-glow-2), transparent 70%),
      radial-gradient(40% 60% at 0% 100%, var(--hero-glow-2), transparent 70%), radial-gradient(50% 50% at 10% 0%, var(--hero-glow), transparent 70%); }
  .hero-in { position: relative; display: grid; grid-template-columns: 1.15fr 0.85fr; gap: 40px; align-items: center; padding-block: 52px 46px; }
  .copy { display: grid; gap: 18px; }
  .lede { font-size: 18px; color: var(--muted); line-height: 1.55; }
  .cta { gap: 12px; }
  .art svg { display: block; max-width: 400px; margin-inline: auto; filter: drop-shadow(0 24px 40px var(--hero-glow)); animation: float 6s ease-in-out infinite; }
  .art :global(.lens) { filter: drop-shadow(0 0 10px var(--hero-glow)); }
  .art :global(.ring) { transform-box: fill-box; transform-origin: center; animation: pulse 3s ease-in-out infinite; }
  @keyframes float { 50% { transform: translateY(-8px); } }
  @keyframes pulse { 50% { transform: scale(1.12); opacity: 0.75; } }

  .main { padding-bottom: 8px; }
  .block { padding-top: 40px; display: grid; gap: 18px; }
  .block > h2::before { content: ""; display: block; width: 36px; height: 4px; border-radius: 4px; background: var(--grad); margin-bottom: 12px; }
  .build-acts { gap: 10px; }
  .fine { max-width: none; }

  .steps { list-style: none; margin: 0; padding: 14px 20px 0; display: grid; grid-template-columns: repeat(4, minmax(0, 1fr)); gap: 10px; }
  .steps li { display: flex; gap: 10px; align-items: flex-start; min-width: 0; }
  .steps b { display: inline-grid; place-items: center; width: 26px; height: 26px; border-radius: 50%; background: var(--surface-2); color: var(--muted); font-weight: 700; font-size: 13px; flex: none; }
  .steps li.on b { background: var(--accent) var(--grad); color: var(--accent-ink); box-shadow: var(--glow); }
  .steps span { display: block; color: var(--ink); font-weight: 650; font-size: 14px; line-height: 1.25; }
  .steps i { display: block; font-style: normal; font-size: 12.5px; color: var(--muted); line-height: 1.35; }
  .conn { padding: 14px 20px 4px; }
  .cmd { margin: 0; padding: 13px 20px; background: var(--surface-2); font: 400 12.5px/1.6 var(--f-mono); color: var(--ink); white-space: pre-wrap; overflow-wrap: anywhere; }
  .ago { margin-left: 6px; }
  .t .nm .chg { color: var(--tx2); font: 400 12.5px/1.35 var(--f-ui); margin-top: 2px; max-width: 46ch; }
  .sha { color: var(--muted); }
  .needs { list-style: none; margin: 0; padding: 0; display: grid; gap: 11px; font-size: 14px; color: var(--muted); }
  .needs li { display: flex; gap: 11px; align-items: flex-start; }
  .needs .ico { display: inline-grid; place-items: center; width: 30px; height: 30px; border-radius: 9px; background: var(--accent-soft); color: var(--accent); flex: none; }
  .needs .st { display: inline-flex; }
  .chartbox { display: grid; gap: 12px; }
  .stackbar { display: flex; height: 14px; background: var(--surface-2); border-radius: 999px; overflow: hidden; gap: 2px; }
  .stackbar i { width: var(--w); background: var(--c); min-width: 2px; }
  .legend { gap: 6px 16px; }
  .legend span::before { width: 8px; height: 8px; border-radius: 3px; vertical-align: 0; margin-right: 6px; }
  .legend b { color: var(--ink); font-weight: 650; }
  @media (max-width: 900px) {
    .hero-in { grid-template-columns: 1fr; padding-block: 32px 26px; gap: 22px; }
    .art { order: -1; }
    .art svg { max-width: 210px; }
    .block { padding-top: 32px; }
    .steps { grid-template-columns: repeat(2, minmax(0, 1fr)); padding: 12px 15px 0; gap: 10px 14px; }
    .conn { padding: 12px 15px 4px; }
    .cmd { padding: 12px 15px; }
  }
</style>
