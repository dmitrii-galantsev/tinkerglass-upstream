<script lang="ts">
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import HudCapture from "#web/components/HudCapture.svelte";
  import Icon from "#web/components/Icon.svelte";
  import ModCard from "#web/components/ModCard.svelte";
  import CommitRef from "#web/components/CommitRef.svelte";
  import { connection } from "#web/connection.svelte.ts";
  import { readInstalledMods, readInstalledModsFrom, type InstalledMods } from "#core/mod/installed.ts";
  import { ago, kb, shortName, stamp } from "#web/osd.ts";
  import { REPO_URL, SOURCE_URL } from "#web/site.ts";
  import { plain } from "#web/stack.ts";
  import facts from "virtual:tg-facts";

  const ID = "foxhunt";
  const repo = facts.repo ?? SOURCE_URL ?? REPO_URL;
  const built = facts.mods.find((m) => m.id === ID);
  const rm = facts.mods.find((m) => m.id === "radiomanager");
  const live = $derived(connection.connected && !app.lost);
  const onPair = $derived(live ? app.status?.mods?.find((m) => m.id === ID) : undefined);

  // the installed manifest and data come from the goggles, as on the dashboard
  let snapshot = $state<InstalledMods | null>(null);
  $effect(() => {
    const g = app.g, link = app.link, dev = app.dev, dir = app.status?.dir;
    void app.status?.ram;
    snapshot = null;
    if (!g || !dir || !onPair) return;
    let active = true;
    const read = link ? readInstalledModsFrom(() => g.status(), async (path, limit) => {
      const bytes = await link.readWhole(path, limit + 1);
      if (!bytes) throw new Error(`installed file missing: ${path}`);
      if (bytes.length > limit) throw new Error(`installed file exceeds size limit: ${path}`);
      return new TextDecoder().decode(bytes);
    }) : dev ? readInstalledMods(dev) : Promise.reject(new Error("installed metadata is unavailable"));
    read.then((s) => { if (active) snapshot = s; }, () => {});
    return () => { active = false; };
  });
  const installed = $derived(snapshot?.mods.find((m) => m.id === ID));
  const manifest = $derived(installed?.release?.manifest ?? installed?.local?.meta.manifest ?? app.bundle?.meta.mods.find((b) => b.manifest.id === ID)?.manifest);

  let log = $state<string[]>([]);
  let logState = $state("");
  async function loadLog() {
    logState = "reading";
    try {
      const text = await app.deviceLog(800);
      log = text.split("\n").filter((l) => /foxhunt|radiomanager|radio_manager/i.test(l)).slice(-60);
      logState = "";
    } catch (e) { logState = e instanceof Error ? e.message : String(e); }
  }
  $effect(() => { if (live && onPair) void loadLog(); });
  const title = $derived(built?.name ?? manifest?.name ?? "Fox Hunt");
  const version = $derived(onPair?.version ?? built?.version ?? manifest?.version);
</script>

<svelte:head><title>tinkerglass: Fox Hunt</title></svelte:head>

<div class="wrap">
  <div class="pagehead">
    <div class="t">
      <h1>{title} {#if version}<span class="dim">{version}</span>{/if}</h1>
      <p class="sub">
        {#if built}<span class="mat {built.maturity}"><i><b></b></i>{built.maturity}</span>{/if}
        {#if onPair}<span class="st {app.running ? 'ok' : 'idle'}">{app.running ? "Running" : "Installed"} on {shortName(app.pairName || "goggles")}</span>
        {:else if live}<span class="st idle">not on {shortName(app.pairName || "goggles")}</span>
        {:else}<span class="st idle">no goggles connected</span>{/if}
        <span class="m">find a transmitter from four antenna levels and head attitude{rm ? `, radio through ${rm.name} ${rm.version}` : ""}</span>
      </p>
    </div>
    <div class="acts">
      {#if built?.path}<a class="btn" href="{repo}/tree/{facts.head ?? 'HEAD'}/{built.path}"><Icon name="branch" size={16} /> Source</a>{/if}
      {#if !live}<a class="btn primary" href={resolve("/connect")}><Icon name="usb" size={16} /> Connect goggles</a>
      {:else if !onPair}<a class="btn primary" href={resolve("/mods")}>Get Fox Hunt</a>{/if}
    </div>
  </div>

  <section class="plate" aria-label="Fox Hunt">
    <div class="ro hot"><span>updated</span><b>{built?.updated ? stamp(built.updated).slice(0, 5) : "--"}</b><i>{built?.updated ? `${stamp(built.updated).slice(6)}, ${ago(built.updated)} ago` : "not in this build"}</i></div>
    <div class="ro"><span>commits</span><b>{built?.commits ?? "--"}</b><i>mods/{ID}</i></div>
    <div class="ro"><span>size</span><b>{built ? kb(built.size).split(" ")[0] : "--"}{#if built}<small>{kb(built.size).split(" ")[1]}</small>{/if}</b><i>{built ? `${built.files} files in the bundle` : "--"}</i></div>
    <div class="ro"><span>settings</span><b>{manifest?.config ? Object.keys(manifest.config).length : built?.settings.length || "--"}</b><i>from mod.json</i></div>
    <div class="ro"><span>Real View HUD</span><b>29.96<small>fps</small></b><i>measured on a431, 12-16</i></div>
    <div class="ro"><span>draw, host</span><b>1.5<small>ms</small></b><i>p95 1.9 ms, a431, 12-16</i></div>
  </section>

  <div class="g12">
    <section class="c7 panel corner" aria-labelledby="h-hud">
      <div class="ph"><h2 id="h-hud">Real View HUD</h2><span class="m">GFX1 plane, real capture</span></div>
      <HudCapture />
    </section>

    <div class="c5 stack">
      <section class="panel" aria-labelledby="h-ant">
        <div class="ph"><h2 id="h-ant">Antennas</h2><span class="m">chain map, 0 to 3</span></div>
        <svg class="ant" viewBox="0 0 400 190" role="img" aria-label="Goggles from above: chains 0 and 1 in the nose, 2 in the left fold-out, 3 in the right fold-out">
          <path d="M70 70 Q70 52 92 52 H308 Q330 52 330 70 V128 Q330 150 304 150 H252 Q232 150 220 132 Q200 112 180 132 Q168 150 148 150 H96 Q70 150 70 128 Z" fill="none" stroke="var(--line2)" stroke-width="2" />
          <circle cx="135" cy="98" r="24" fill="none" stroke="var(--line2)" stroke-width="2" /><circle cx="265" cy="98" r="24" fill="none" stroke="var(--line2)" stroke-width="2" />
          <path d="M84 52 L64 18" stroke="var(--a3)" stroke-width="4" /><path d="M316 52 L336 18" stroke="var(--a4)" stroke-width="4" />
          <circle cx="186" cy="132" r="5" fill="var(--a1)" /><circle cx="214" cy="132" r="5" fill="var(--a2)" />
          <text x="40" y="14">2 fold L</text><text x="316" y="14">3 fold R</text><text x="120" y="176">0 nose L</text><text x="216" y="176">1 nose R</text>
        </svg>
      </section>
      <section class="panel" aria-labelledby="h-bench">
        <div class="ph"><h2 id="h-bench">Measured on a431</h2><span class="m">12-16, bench and outdoor</span></div>
        <table class="t tight"><tbody>
          <tr><td>HUD rate over the camera</td><td class="n">29.96 / 59.94 fps</td></tr>
          <tr><td>draw time, host, mean and p95</td><td class="n">1.5 / 1.9 ms</td></tr>
          <tr><td>CPU idle during a hunt</td><td class="n">about 22 %</td></tr>
          <tr><td>Phase hold 1, bearing vs aim</td><td class="n">-109.0 / -104.8 deg</td></tr>
          <tr><td>Phase hold 2, bearing vs aim</td><td class="n">-113.0 / -113.7 deg</td></tr>
          <tr><td>20 MHz vs 10 MHz noise floor</td><td class="n">+1.7 dB</td></tr>
        </tbody></table>
      </section>
    </div>

    <section class="c8 panel" aria-labelledby="h-set">
      <div class="ph"><h2 id="h-set">Settings</h2>
        <span class="m">{onPair && manifest ? `live on ${shortName(app.pairName || "goggles")}` : "defaults from mod.json"}</span></div>
      {#if onPair && manifest}
        <div class="pb"><ModCard id={ID} version={onPair.version} {manifest} {snapshot} /></div>
      {:else if built?.settings.length}
        <div class="tw"><table class="t tight">
          <thead><tr><th>setting</th><th class="hide-m">key</th><th>type</th><th class="r">default</th></tr></thead>
          <tbody>{#each built.settings as s (s.key)}<tr><td class="hi">{s.label}</td><td class="mn dim hide-m">{s.key}</td><td class="mn">{s.type}</td><td class="n">{s.def || "--"}</td></tr>{/each}</tbody>
        </table></div>
        <p class="pf">Connect goggles with Fox Hunt installed to change them.</p>
      {:else}
        <p class="pb muted">Fox Hunt is not in this site's build. Its settings show once goggles with Fox Hunt installed are connected.</p>
      {/if}
    </section>

    <section class="c4 panel" aria-labelledby="h-about">
      <div class="ph"><h2 id="h-about">About</h2></div>
      {#if manifest}<p class="pb">{plain(manifest.summary)}</p>{/if}
      <dl class="kv pb">
        <dt>in this build</dt><dd>{built ? `${built.version}, ${built.maturity}` : "no"}</dd>
        <dt>on the pair</dt><dd>{onPair ? onPair.version : live ? "not installed" : "--"}</dd>
        <dt>last commit</dt><dd><CommitRef c={built?.last} /></dd>
        <dt>radio</dt><dd>{rm ? `${rm.name} ${rm.version}` : "Radio Manager"}</dd>
        <dt>source</dt><dd>{#if built?.path}<a class="m" href="{repo}/tree/{facts.head ?? 'HEAD'}/{built.path}">{built.path}</a>{:else}<a class="m" href={repo}>{repo.replace("https://github.com/", "")}</a>{/if}</dd>
      </dl>
    </section>

    <section class="c12 panel" aria-labelledby="h-log">
      <div class="ph"><h2 id="h-log">Log</h2><span class="m">tinkerglass log, foxhunt and radiomanager lines</span>
        <span class="end">{#if live && onPair}<button class="sm" onclick={loadLog} disabled={logState === "reading"}><Icon name="refresh" size={14} /> Refresh</button>{/if}</span></div>
      {#if !live}<p class="pb muted">Connect goggles to read their log.</p>
      {:else if !onPair}<p class="pb muted">Fox Hunt is not installed on this pair.</p>
      {:else if logState && logState !== "reading"}<p class="pb muted">The log did not load: {logState}</p>
      {:else if log.length}<pre class="log">{log.join("\n")}</pre>
      {:else}<p class="pb muted" role="status">{logState === "reading" ? "Reading" : "No Fox Hunt lines in the last 800."}</p>{/if}
    </section>
  </div>
</div>

<style>
  .ant { display: block; width: 100%; height: auto; max-height: 240px; padding: 8px 12px; }
  .ant text { font: 500 9px var(--f-mono); fill: var(--tx2); }
  pre.log { border: 0; max-height: 360px; }
  .pagehead h1 .dim { color: var(--tx4); }
</style>
