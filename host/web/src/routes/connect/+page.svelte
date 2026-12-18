<script lang="ts">
  import { onMount } from "svelte";
  import { goto } from "$app/navigation";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import Connect from "#web/components/Connect.svelte";
  import ErrorNote from "#web/components/ErrorNote.svelte";
  import Icon from "#web/components/Icon.svelte";
  import NetworkGoggles from "#web/components/NetworkGoggles.svelte";
  import { connection } from "#web/connection.svelte.ts";
  import { device } from "#core/contract.ts";
  import { knownPairs, modules, shortName, type KnownPair } from "#web/osd.ts";

  const webusb = typeof navigator !== "undefined" && "usb" in navigator && window.isSecureContext;
  let pairs = $state<KnownPair[]>([]);
  let granted = $state<number | null>(null);
  async function refresh() {
    pairs = knownPairs();
    granted = navigator.usb ? (await navigator.usb.getDevices().catch(() => [])).filter((d) => d.vendorId === device.usb.vid).length : null;
  }
  onMount(() => {
    void refresh();
    navigator.usb?.addEventListener("connect", refresh);
    navigator.usb?.addEventListener("disconnect", refresh);
    return () => { navigator.usb?.removeEventListener("connect", refresh); navigator.usb?.removeEventListener("disconnect", refresh); };
  });
  // a connect started here continues on the goggles' page once the goggles answer
  let started = false;
  $effect(() => {
    if (app.screen === "connecting") started = true;
    else if (started && app.screen !== "start") { started = false; void goto(resolve("/app")); }
  });
  $effect(() => { void app.pairName; void connection.connected; pairs = knownPairs(); });
  const live = $derived(connection.connected && !app.lost);
  const health = $derived(modules(app.status));
  const usbPairs = $derived(pairs.filter((p) => p.usb).length);
  const netPairs = $derived(pairs.filter((p) => p.host).length);
  const ua = typeof navigator !== "undefined" ? navigator.userAgent : "";
  const browser = /Edg\//.test(ua) ? "Edge" : /Chrome\//.test(ua) ? "Chrome" : /Firefox\//.test(ua) ? "Firefox" : /Safari\//.test(ua) ? "Safari" : "this browser";
  const matrix: [string, string, "ok" | "warn" | "bad"][] = [
    ["Chrome, Edge on a computer", "USB and Wi-Fi", "ok"], ["Chrome on Android", "USB and Wi-Fi", "ok"],
    ["Firefox, Safari", "Wi-Fi remote only", "warn"], ["iPhone, iPad", "no WebUSB", "bad"],
    ["Windows driver", "WinUSB on interface 4", "warn"], ["Cable", "data, not charge-only", "warn"],
  ];
</script>

<svelte:head><title>tinkerglass: connect</title></svelte:head>

<div class="wrap page">
  <div class="pagehead">
    <div class="t">
      <h1>Connect goggles</h1>
      <p class="sub"><span>USB through the browser, or the goggles' own network.</span><span class="m">pairs share one USB serial, the name tells them apart</span></p>
    </div>
    {#if live}<div class="acts"><a class="btn primary" href={resolve("/app")}><Icon name="goggles" size={16} /> Open {shortName(app.pairName || "goggles")}</a></div>{/if}
  </div>

  <section class="plate" aria-label="Connections">
    <div class="ro"><span>pairs known</span><b>{pairs.length}</b><i>{pairs.map((p) => shortName(p.name)).join(", ") || "none yet"}</i></div>
    <div class="ro" class:ok={!!granted}><span>USB, allowed</span><b>{granted ?? "--"}</b><i>{usbPairs} named in this browser</i></div>
    <div class="ro"><span>network, saved</span><b>{netPairs}</b><i>addresses kept here</i></div>
    <div class="ro" class:ok={live}><span>connected</span><b>{live ? shortName(app.pairName || "goggles") : "none"}</b><i>{live ? `${app.status?.version ?? ""}${health ? `, ${health.loaded}/${health.expected}` : ""}` : "pick one below"}</i></div>
    <div class="ro" class:bad={!webusb}><span>this browser</span><b>{webusb ? "WebUSB" : "no USB"}</b><i>{browser}</i></div>
  </section>

  <div class="g12">
    {#if pairs.length}
      <section class="c12 panel" aria-labelledby="h-pairs">
        <div class="ph"><h2 id="h-pairs">Pairs</h2><span class="m">known to this browser</span></div>
        <div class="tw"><table class="t">
          <thead><tr><th>pair</th><th>state</th><th>link</th><th class="hide-m">address</th><th>last version</th><th><span class="sr">action</span></th></tr></thead>
          <tbody>
            {#each pairs as p (p.name)}
              {@const active = live && p.name === app.pairName}
              <tr class:sel={active}>
                <td class="nm"><b>{p.name}</b></td>
                <td>{#if active}<span class="st {app.running ? 'ok' : 'warn'}">{app.running ? "connected, running" : "connected"}</span>{:else}<span class="st idle">not connected</span>{/if}</td>
                <td><span class="row lk"><Icon name={p.usb ? "usb" : "wifi"} size={14} />{p.usb && p.host ? "USB, Wi-Fi" : p.usb ? "USB" : "Wi-Fi"}</span></td>
                <td class="mn hide-m">{p.host ?? "--"}</td>
                <td class="mn">{p.version || "--"}</td>
                <td class="act">{#if active}<a class="btn sm" href={resolve("/app")}>Dashboard</a>{:else if p.usb && webusb && !live}<a class="btn sm" href="#usb-title">Connect</a>{:else if p.host}<a class="btn sm" href="http://{p.host}/gui" target="_blank" rel="noopener noreferrer">GUI</a>{/if}</td>
              </tr>
            {/each}
          </tbody>
        </table></div>
      </section>
    {/if}

    <div class="c12">
      {#if app.error && app.screen !== "working"}<ErrorNote text={app.error} ondismiss={() => { app.error = null; }} />{/if}
      {#if !webusb && !app.dev}
        <div class="lanes1">
          <section class="panel"><div class="ph"><h2>USB</h2></div>
            <p class="pb">{browser} can't talk to USB devices here. Open this page in Chrome or Edge on a computer, or Chrome on Android. <a href={resolve("/app")}>Command line install</a></p></section>
          <NetworkGoggles />
        </div>
      {:else if live || (app.screen !== "start" && app.screen !== "connecting")}
        <div class="lanes1">
          <section class="panel" aria-labelledby="usb-title">
            <div class="ph"><h2 id="usb-title"><Icon name="usb" size={16} /> USB</h2><span class="m">connected</span></div>
            <div class="pb stack">
              <p><span class="st ok">{app.pairName || "goggles"}</span> <span class="muted m">{app.status?.version ?? ""}</span></p>
              <div class="row"><a class="btn primary" href={resolve("/app")}>Open dashboard</a><button onclick={app.disconnect} disabled={!!app.busy}>Disconnect</button></div>
              <p class="small muted">Switching pairs: disconnect, plug the other pair in, connect it.</p>
            </div>
          </section>
          <NetworkGoggles />
        </div>
      {:else}
        <Connect />
      {/if}
    </div>

    {#if app.lines.length}
      <section class="c8 panel" aria-labelledby="h-log">
        <div class="ph"><h2 id="h-log">Connect log</h2><span class="m">this browser, this session</span></div>
        <pre class="log">{app.lines.slice(-40).join("\n")}</pre>
      </section>
    {/if}
    <section class="{app.lines.length ? 'c4' : 'c6'} panel" aria-labelledby="h-mx">
      <div class="ph"><h2 id="h-mx">Browser and cable</h2><span class="m">what works</span></div>
      <table class="t tight"><tbody>
        {#each matrix as [a, b, c] (a)}<tr><td>{a}</td><td class="r"><span class="st {c}">{b}</span></td></tr>{/each}
      </tbody></table>
    </section>
  </div>
</div>

<style>
  .page { padding-block: 20px 40px; }
  .lanes1 { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: var(--gap); align-items: start; }
  .lk { gap: 5px; flex-wrap: nowrap; }
  .ph h2 { gap: 8px; }
  pre.log { border: 0; max-height: 320px; }
  @media (max-width: 900px) { .lanes1 { grid-template-columns: minmax(0, 1fr); } }
</style>
