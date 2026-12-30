<script lang="ts">
  import { onMount, type ComponentProps } from "svelte";
  import { resolve } from "$app/paths";
  import { usbChoices } from "#web/goggles-picker.ts";
  import { app, type ConnectStage } from "#web/app.svelte.ts";
  import { connectEstimate, formatRemaining } from "#web/progress.ts";
  import { connection } from "#web/connection.svelte.ts";
  import { IS_STACK } from "#web/stack.ts";
  import { modules, shortName } from "#web/osd.ts";
  import ErrorNote from "./ErrorNote.svelte";
  import Icon from "./Icon.svelte";
  import MenuButton from "./MenuButton.svelte";
  import NetworkGoggles from "./NetworkGoggles.svelte";
  import UsbHeld from "./UsbHeld.svelte";
  import WindowsDriver from "./WindowsDriver.svelte";
  import UsbClaimNote from "./UsbClaimNote.svelte";

  const ua = typeof navigator !== "undefined" ? navigator.userAgent : "";
  const mobile = /iPhone|iPad|iPod|Android/.test(ua);
  const webusb = typeof navigator !== "undefined" && "usb" in navigator && typeof window !== "undefined" && window.isSecureContext;
  const stages: [ConnectStage, string, string][] = [
    ["usb", "Allowing USB access", "driver and permissions"],
    ["waiting", "Waiting for the goggles", "they reconnect in a new mode"],
    ["reading", "Reading the goggles", "installed mods and settings"],
  ];
  const at = $derived(stages.findIndex(([k]) => k === app.stage));
  const connecting = $derived(app.screen === "connecting");
  let now = $state(Date.now());
  $effect(() => {
    if (!app.connectWait) return;
    now = Date.now();
    const tick = setInterval(() => (now = Date.now()), 250);
    return () => clearInterval(tick);
  });
  const waitEst = $derived(app.connectWait ? connectEstimate(app.connectWait, now) : null);
  const live = $derived(connection.connected && !app.lost);
  const health = $derived(modules(app.status));
  const battery = $derived(app.status?.battery);
  let pairs = $state.raw<ReturnType<typeof usbChoices>>([]);
  let selected = $state.raw<USBDevice>();

  onMount(() => {
    if (!navigator.usb) return;
    let revision = 0;
    async function refresh() {
      const current = ++revision;
      const devices = await navigator.usb.getDevices().catch(() => []);
      if (current !== revision) return;
      pairs = usbChoices(devices);
      if (!pairs.some(p => p.usb === selected))
        selected = pairs.find(p => p.last)?.usb ?? (pairs.length === 1 ? pairs[0].usb : undefined);
    }
    void refresh();
    navigator.usb.addEventListener("connect", refresh);
    navigator.usb.addEventListener("disconnect", refresh);
    return () => {
      navigator.usb.removeEventListener("connect", refresh);
      navigator.usb.removeEventListener("disconnect", refresh);
    };
  });

  let { onremote, menu = false }: { onremote?: ComponentProps<typeof NetworkGoggles>["onremote"]; menu?: boolean } = $props();

  const retry = () => {
    app.error = null;
    if (app.needClick) void app.pickDevice();
    else void app.connect(selected);
  };
  const open = () => app.connect();
</script>

<section class="panel cp" aria-labelledby="connect-title">
  <div class="ph cp-head">
    {#if menu}<MenuButton />{/if}
    <h2 id="connect-title"><Icon name="goggles" size={17} /> Connect goggles</h2>
    <span class="m">{live ? "connected; open the app for mods and settings" : "USB through the browser, or the goggles' own Wi-Fi network"}</span>
  </div>
  <div class="cp-grid">
    <div class="col usb-col">
      <div class="col-head">
        <h3><Icon name={live ? "check" : connecting ? "refresh" : "usb"} size={15} /> USB</h3>
        <span class="m">{live ? "ready" : connecting ? "keep them plugged in" : app.needClick ? "browser permission" : "Chrome or Edge; Chrome on Android"}</span>
      </div>

      {#if live}
        <div class="live-row">
          <span class="ico"><Icon name="goggles" size={20} /></span>
          <div class="live-meta">
            <strong>{shortName(app.pairName || "goggles")}</strong>
            <span class="m">v{app.status?.version ?? "--"}{#if health} · {health.loaded}/{health.expected} healthy{/if}{#if battery} · <Icon name="bolt" size={12} /> {battery.soc}%{#if battery.charging}{", charging"}{/if}{/if}</span>
          </div>
          <div class="row">
            <a class="btn primary" href={resolve("/app")}><Icon name="monitor" size={15} /> Open app</a>
            <button onclick={app.disconnect} disabled={!!app.busy}><Icon name="unlink" size={15} /> Disconnect</button>
          </div>
        </div>
      {:else}
        {#if app.disconnected && !connecting && !app.needClick}
          <div class="note info slim" role="status">
            <Icon name="unlink" size={16} />
            <span>Disconnected. The mods and settings are unchanged; other programs can use the goggles now.</span>
          </div>
        {/if}

        {#if app.noneChosen && !connecting}
          <div class="note info slim" role="status">
            <Icon name="info" size={16} />
            <span><strong>No device chosen.</strong> Goggles not in the list? Check that they are switched on and connected with a suitable USB data cable (see below), then try again.</span>
          </div>
        {/if}

        {#if !webusb}
          <div class="note warn slim" role="status">
            <Icon name="alert" size={16} />
            <span><strong>No WebUSB in this browser.</strong> Open this page in Chrome or Edge on a computer, or Chrome on Android.
              Wi-Fi still works on the right; the command line is on the <a href={resolve("/app")}>App page</a>.</span>
          </div>
        {:else if app.needClick}
          <p class="hint">The goggles restarted their USB connection in a new mode. {mobile ? "Tap" : "Click"} below and choose them
            in the list once more (they may show up under a different name).</p>
          <div class="row">
            <button class="primary" onclick={app.pickDevice} disabled={!!app.busy}><Icon name="plug" size={15} /> Choose the goggles</button>
            <button onclick={app.disconnect} disabled={!!app.busy}>Cancel</button>
          </div>
        {:else if connecting}
          <ol class="stages" aria-live="polite">
            {#each stages as [key, label, hint], i (key)}
              <li class:done={i < at} class:now={i === at}>
                <span class="mark">{#if i < at}<Icon name="check" size={12} />{:else}{i + 1}{/if}</span>
                <span class="stage-text"><strong>{label}</strong>{#if i === at && key === "usb" && waitEst}<small>{waitEst.detail}</small>
                  <span class="mini"><span style:width="{Math.round(waitEst.fraction * 100)}%"></span></span>{:else}<small>{hint}</small>{/if}</span>
                {#if i === at}<span class="spin" aria-label="in progress"><Icon name="refresh" size={14} /></span>{/if}
              </li>
            {/each}
          </ol>
          <p class="hint">{#if app.connectWait}This firmware takes up to {formatRemaining(app.connectWait.expectedMaxS) ?? `${app.connectWait.expectedMaxS} s`} to
              enable USB access. Keep the goggles plugged in and don't reload the page.{:else}Keep the goggles plugged in. The browser may ask once more for permission.{/if}</p>
        {:else}
          {#if pairs.length}
            <fieldset>
              <legend class="m">Goggles allowed in this browser</legend>
              {#each pairs as pair (pair.usb)}
                <label class:chosen={selected === pair.usb}>
                  <input type="radio" name="goggles" checked={selected === pair.usb} disabled={pair.ambiguous}
                    onchange={() => selected = pair.usb} />
                  <span><strong>{pair.label}</strong>
                    {#if pair.version}<span class="small muted">Last seen: v{pair.version}</span>{/if}
                    {#if pair.ambiguous}<span class="small">Unplug the other pair to tell them apart.</span>{/if}
                  </span>
                </label>
              {/each}
            </fieldset>
          {/if}
          <div class="row actions">
            {#if pairs.length}
              <button class="primary" onclick={() => app.connect(selected)} disabled={!selected || !!app.busy}>
                <Icon name="plug" size={15} /> {app.busy ? "Connecting…" : "Connect"}
              </button>
              <button onclick={open} disabled={!!app.busy}><Icon name="plus" size={15} /> Other goggles</button>
            {:else}
              <button class="primary" onclick={open} disabled={!!app.busy}>
                <Icon name="plug" size={15} /> {app.busy ? "Connecting…" : "Connect over USB"}
              </button>
            {/if}
          </div>
          <ul class="expect">
            <li><Icon name="monitor" size={14} /><span>Chrome or Edge on a computer, Chrome on Android</span></li>
            <li><Icon name="usb" size={14} /><span>USB-A to USB-C data cable is the safest choice; power on the goggles first</span></li>
            <li><Icon name="key" size={14} /><span>Allow USB access in the browser prompt; nothing installs on connect</span></li>
          </ul>
        {/if}
      {/if}

      {#if app.claimError !== null && !connecting}
        <UsbClaimNote />
      {:else if app.error && !connecting && !app.needClick && !live && webusb}
        <ErrorNote title="Could not connect" text={app.error} onretry={retry} ondismiss={() => { app.error = null; }}><UsbHeld /></ErrorNote>
      {/if}

      {#if !connecting && !live}
        {#if IS_STACK}
          <p class="muted tiny">Connecting over ADB can enable root and put SELinux in permissive mode until the goggles restart.</p>
        {/if}
        <details class="help" open={app.noneChosen}>
          <summary><Icon name="info" size={14} /> Requirements and help</summary>
          <p class="small"><strong>USB cable:</strong> USB-C ports can take either role, so over a USB-C to USB-C cable the goggles may
            become the USB host and not show up in the list. A USB-A to USB-C data cable (not a charge-only one) avoids that.
            {#if mobile}Connect its USB-A plug to the phone through a USB-C (OTG) adapter with a USB-A socket.
            {:else}Only USB-C ports on this computer? Plug the USB-A end into a USB-C adapter with a USB-A socket. Only have a USB-C to
              USB-C cable? Turn on <b>OTG Wired Connection</b> in the goggles under Settings, About, and turn it off again before you
              fly.{/if}
            The Goggles 3 port is USB 2.0, so a faster cable makes no difference.</p>
          {#if !mobile}
            <p class="small"><strong>Windows:</strong> <WindowsDriver /> If the goggles still don't show, close adb or another
              program using them (<code>adb kill-server</code>).</p>
            <p class="small"><strong>Linux:</strong> allow the udev rule once, then replug:</p>
            <pre class="cmd">echo 'SUBSYSTEM=="usb", ATTR&#123;idVendor&#125;=="2ca3", MODE="0660", TAG+="uaccess"' | sudo tee /etc/udev/rules.d/51-dji-goggles.rules
sudo udevadm control --reload</pre>
          {/if}
          {#if IS_STACK && !mobile}
            <p class="small adb-hint" data-testid="adb-hint">If adb is using the goggles, <code>adb kill-server</code> releases them and disconnects other adb devices too.</p>
          {/if}
          <p class="small">Connecting reads what is installed. Over ADB it can enable root access and SELinux permissive mode; restarting
            the goggles ends the session. Connecting does not install mods.</p>
          <p class="small">Trouble connecting, or logs to collect? <a href={resolve("/app/diagnostics")}>Run diagnostics</a></p>
        </details>
      {/if}
    </div>

    <div class="col net-col">
      <NetworkGoggles embedded {onremote} />
    </div>
  </div>
</section>

<style>
  .cp { overflow: visible; }
  .cp-head h2 { display: inline-flex; align-items: center; gap: 7px; }
  .cp-head { padding: 9px 14px 8px; }
  .cp-grid { display: grid; grid-template-columns: minmax(0, 1.05fr) minmax(0, 1fr); }
  .col { min-width: 0; padding: 10px 14px 12px; display: grid; gap: 8px; align-content: start; }
  .net-col { border-left: 1px solid var(--line); border-top: 0; padding: 0; }
  .net-col :global(.net.embedded) { padding: 0; }
  .net-col :global(.net.embedded .ph) { padding: 10px 14px 0; }
  .net-col :global(.net.embedded .pb) { padding: 0 14px 12px; }
  .col-head { display: flex; align-items: baseline; flex-wrap: wrap; gap: 4px 10px; }
  .col-head h3 { display: inline-flex; align-items: center; gap: 6px; font-size: 15px; font-weight: 690; }
  .col-head .m { color: var(--muted); font: 400 12px/1.4 var(--f-ui); }
  .live-row { display: flex; align-items: center; flex-wrap: wrap; gap: 10px; }
  .live-row .row { margin-left: auto; }
  .ico { display: inline-grid; place-items: center; width: 34px; height: 34px; border-radius: 8px; background: var(--accent-soft); color: var(--accent); flex: none; }
  .live-meta { display: grid; gap: 2px; min-width: 0; }
  .live-meta strong { font-size: 15px; }
  .live-meta .m { display: inline-flex; align-items: center; gap: 4px; flex-wrap: wrap; color: var(--muted); font: 400 12px/1.35 var(--f-ui); }
  .live-meta .m :global(svg) { color: var(--accent); }
  .note.slim { padding: 8px 10px; font-size: 13px; }
  .hint { font-size: 13px; color: var(--muted); }
  .actions { gap: 8px; }
  .actions button, .live-row button, .live-row .btn { min-height: 38px; padding: 7px 12px; font-size: 13.5px; }
  fieldset { display: grid; min-width: 0; border: none; padding: 0; margin: 0; gap: 0; border-top: 1px solid var(--line); }
  legend { margin-bottom: 4px; font: 400 11.5px var(--f-mono); color: var(--muted); }
  fieldset label { display: flex; align-items: center; gap: 8px; padding: 6px 8px; border-bottom: 1px solid var(--line); cursor: pointer; }
  fieldset label > span { display: grid; overflow-wrap: anywhere; }
  fieldset label strong { color: var(--tx1); font-family: var(--f-mono); font-size: 12.5px; }
  fieldset label.chosen { background: var(--acc-wash); box-shadow: inset 2px 0 var(--acc); }
  fieldset input { accent-color: var(--accent); width: 15px; height: 15px; flex: none; }
  .expect { list-style: none; margin: 0; padding: 7px 0 0; border-top: 1px solid var(--line); display: grid; gap: 4px; color: var(--muted); font-size: 12.5px; }
  .expect li { display: flex; align-items: flex-start; gap: 6px; line-height: 1.35; }
  .expect :global(svg) { flex: none; margin-top: 1px; color: var(--accent); }
  .tiny { font-size: 12px; line-height: 1.4; }
  .tiny, .help { color: var(--muted); }
  .help { border-top: 1px solid var(--line); padding-top: 7px; }
  .help summary { display: inline-flex; align-items: center; gap: 5px; min-height: 0; padding: 2px 0; font-size: 12.5px; font-weight: 600; color: var(--muted); }
  .help summary:hover { color: var(--accent); }
  .help[open] summary { color: var(--ink); margin-bottom: 4px; }
  .help p { margin: 3px 0; line-height: 1.45; }
  .help code { font-size: 12px; }
  .cmd { margin: 4px 0; padding: 6px 8px; border: 1px solid var(--line); background: var(--sunk); font-size: 11.5px; line-height: 1.45; white-space: pre-wrap; overflow-wrap: anywhere; max-width: 100%; }
  .stages { list-style: none; margin: 0; padding: 0; display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 6px; }
  .stages li { display: flex; align-items: center; gap: 7px; padding: 6px 8px; border: 1px solid var(--line); border-radius: 8px; color: var(--tx3); min-width: 0; }
  .stages .mark { width: 20px; height: 20px; border-radius: 50%; display: inline-grid; place-items: center; flex: none;
    border: 1px solid var(--line-strong); font: 650 11px/1 var(--f-mono); }
  .mini { display: block; height: 5px; margin-top: 4px; border-radius: 99px; background: var(--surface-2); overflow: hidden; max-width: 260px; }
  .mini span { display: block; height: 100%; background: var(--accent); border-radius: inherit; transition: width 0.3s; }
  .stages .stage-text { display: grid; gap: 1px; min-width: 0; flex: 1; }
  .stages strong { font-size: 12px; color: var(--muted); font-weight: 630; line-height: 1.25; }
  .stages small { color: var(--muted); font-size: 11px; line-height: 1.25; }
  .stages .done { color: var(--tx1); }
  .stages .done .mark { border-color: var(--ok); color: var(--ok); background: var(--ok-soft); }
  .stages .done strong { color: var(--tx1); }
  .stages .now { border-color: var(--accent); background: color-mix(in srgb, var(--accent-soft) 45%, var(--surface)); box-shadow: inset 2px 0 var(--accent); }
  .stages .now strong { color: var(--ink); }
  .stages .now .mark { border-color: var(--accent); color: var(--accent); }
  .spin { display: inline-flex; color: var(--accent); animation: spin 1.1s linear infinite; flex: none; }
  @keyframes spin { to { transform: rotate(360deg); } }
  @media (max-width: 760px) {
    .cp-grid { grid-template-columns: minmax(0, 1fr); }
    .net-col { border-left: 0; border-top: 1px solid var(--line); }
    .stages { grid-template-columns: minmax(0, 1fr); }
  }
  @media (pointer: coarse), (max-width: 600px) {
    .actions button, .live-row button, .live-row .btn { min-height: 44px; padding-inline: 14px; font-size: 16px; }
    fieldset label { min-height: 44px; }
    fieldset input { width: 22px; height: 22px; }
    .help summary { min-height: 44px; font-size: 15px; }
    .col-head h3 { font-size: 17px; }
    .col-head .m, .live-meta .m, .tiny, legend { font-size: 14px; }
    .live-meta strong { font-size: 16px; }
    .note.slim, .hint, .expect, .help p { font-size: 15px; }
    fieldset label strong, .help code, .cmd { font-size: 14px; }
    .stages strong { font-size: 14px; }
    .stages small { font-size: 13px; }
  }
  @media (prefers-reduced-motion: reduce) { .spin { animation: none; } }
</style>
