<script lang="ts">
  import { onMount } from "svelte";
  import { usbChoices } from "#web/goggles-picker.ts";
  import { app, type ConnectStage } from "#web/app.svelte.ts";
  import { IS_STACK } from "#web/stack.ts";
  import Icon from "./Icon.svelte";
  import NetworkGoggles from "./NetworkGoggles.svelte";
  import UsbClaimNote from "./UsbClaimNote.svelte";

  const ua = typeof navigator !== "undefined" ? navigator.userAgent : "";
  const mobile = /iPhone|iPad|iPod|Android/.test(ua);
  const stages: [ConnectStage, string][] = [
    ["usb", "Unlocking the goggles' USB access"],
    ["waiting", "Waiting for the goggles to reconnect"],
    ["reading", "Reading what's on the goggles"],
  ];
  const at = $derived(stages.findIndex(([k]) => k === app.stage));
  const connecting = $derived(app.screen === "connecting");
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
</script>

<div class="lanes">
<section class="connect panel" aria-labelledby="usb-title">
  <div class="ph">
    <h2 id="usb-title"><Icon name="usb" size={16} /> {app.needClick ? "One more click" : connecting ? "Connecting" : "USB"}</h2>
    <span class="m">WebUSB, Chrome or Edge</span>
  </div>
  <div class="pb body">
  {#if app.disconnected && !connecting && !app.needClick}
    <div class="note info" role="status">
      <Icon name="unlink" />
      <strong>Disconnected</strong>
      <span>This page let go of the USB connection, nothing else. Nothing on the goggles changed: the mods, start at
        power-on and every setting are as they were. Other programs (adb, ./tg, eyepiece-pc) can use the connection now.
        Connect again any time.</span>
    </div>
  {/if}

  {#if app.needClick}
    <p>The goggles restarted their USB connection in a new mode. {mobile ? "Tap" : "Click"} below and choose them in the list once more
      (they may show up under a different name).</p>
  {:else if connecting}
    <ol class="stages" aria-live="polite">
      {#each stages as [key, label], i (key)}
        <li class:done={i < at} class:now={i === at}>{label}<span>{i < at ? "done" : i === at ? "now" : "next"}</span></li>
      {/each}
    </ol>
  {:else}
    {#if pairs.length}
      <fieldset>
        <legend class="small muted">Authorized goggles</legend>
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
    {:else}
      <p class="muted">Power on the goggles, wait for the menu and plug them into this {mobile ? "phone" : "computer"} with a USB-C cable.</p>
    {/if}
    {#if IS_STACK}
      <p class="small">Connecting over ADB can enable root access and put SELinux in permissive mode until the goggles restart. Connecting does not install mods.</p>
    {/if}
    {#if IS_STACK && !mobile}
      <p class="adb-hint small" data-testid="adb-hint"><Icon name="unlink" size={16} /><span>If adb is using the goggles, <code>adb kill-server</code> releases them and disconnects other adb devices too.</span></p>
    {/if}
  {/if}

  <div class="row">
    {#if app.needClick}
      <button class="primary big" onclick={app.pickDevice} disabled={!!app.busy}><Icon name="plug" /> Choose the goggles</button>
      <button onclick={app.disconnect} disabled={!!app.busy}>Cancel</button>
    {:else if !connecting}
      {#if pairs.length}
        <button class="primary big" onclick={() => app.connect(selected)} disabled={!selected || !!app.busy}>
          <Icon name="plug" /> Connect
        </button>
      {/if}
      <button class:primary={!pairs.length} class="big" onclick={() => app.connect()} disabled={!!app.busy}>
        <Icon name="goggles" /> Add goggles
      </button>
    {/if}
  </div>

  {#if app.claimError !== null && !connecting}<UsbClaimNote />{/if}

  {#if !connecting}
    <div class="help">
      {#if !mobile && app.claimError === null}
        <details>
          <summary>Windows: the goggles don't show up in the list</summary>
          <p class="small">Install the WinUSB driver once: open <a href="https://zadig.akeo.ie">Zadig</a>, Options, List All Devices, choose
            <b>BULK Interface (Interface 4)</b> (USB ID 2CA3 0020 04), WinUSB, Install or Replace Driver. Only interface 4 is needed.
            Then replug the goggles and reload this page.</p>
          <p class="small">Still missing after Connect? Close other programs that use the goggles, e.g. a running <code>adb</code>
            (<code>adb kill-server</code>): on Windows only one program can use them at a time.</p>
        </details>
        <details>
          <summary>Linux: permission denied or goggles don't connect</summary>
          <p class="small">Run these two commands, then replug the goggles:</p>
          <pre class="cmd">echo 'SUBSYSTEM=="usb", ATTR&#123;idVendor&#125;=="2ca3", MODE="0660", TAG+="uaccess"' | sudo tee /etc/udev/rules.d/51-dji-goggles.rules
sudo udevadm control --reload</pre>
        </details>
      {/if}
      <details>
        <summary>What does connecting do?</summary>
        <p class="small">The page reads which mods are installed. When it connects over ADB, it can enable root access and put SELinux in permissive mode. Disconnecting the page does not undo those changes; restart the goggles to end the session.</p>
      </details>
    </div>
  {/if}

  {#if app.lines.length && (app.needClick || app.error)}
    <details><summary>Details</summary><pre class="log">{app.lines.join("\n")}</pre></details>
  {/if}
  </div>
</section>

{#if !connecting && !app.needClick}<NetworkGoggles />{/if}
</div>

<style>
  .lanes { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: var(--gap); align-items: start; }
  .lanes:has(> :only-child) { grid-template-columns: minmax(0, 720px); }
  .ph h2 { gap: 8px; }
  .body { display: grid; gap: 12px; }
  fieldset { display: grid; min-width: 0; border: none; padding: 0; margin: 0; gap: 0; border-top: 1px solid var(--line); }
  legend { margin-bottom: 6px; font: 400 var(--f-xs) var(--f-mono); }
  label { display: flex; align-items: center; gap: 10px; padding: 8px 10px; border-bottom: 1px solid var(--line); cursor: pointer; }
  label > span { display: grid; overflow-wrap: anywhere; }
  label strong { color: var(--tx1); font-family: var(--f-mono); font-size: var(--f-s); }
  label.chosen { background: var(--acc-wash); box-shadow: inset 2px 0 var(--acc); }
  input { accent-color: var(--accent); width: 16px; height: 16px; flex: none; }
  .adb-hint { display: flex; gap: 8px; align-items: center; margin: 0; color: var(--muted); }
  .stages { list-style: none; margin: 0; padding: 0; display: grid; grid-template-columns: repeat(3, 1fr); border: 1px solid var(--line); }
  .stages li { padding: 8px 10px; border-right: 1px solid var(--line); font-size: var(--f-s); color: var(--tx3); }
  .stages li:last-child { border-right: 0; }
  .stages li span { display: block; font: 400 var(--f-xs) var(--f-mono); color: var(--tx4); }
  .stages .done { color: var(--tx1); }
  .stages .done span { color: var(--ok); }
  .stages .now { color: var(--tx1); box-shadow: inset 0 -2px var(--acc); }
  .stages .now span { color: var(--acc); }
  .help { display: grid; gap: 4px; border-top: 1px solid var(--line); padding-top: 10px; }
  .help p { padding: 6px 0 4px; }
  .cmd { margin: 6px 0 2px; padding: 8px 10px; border: 1px solid var(--line); background: var(--sunk); font-size: var(--f-xs); line-height: 1.5; white-space: pre-wrap; overflow-wrap: anywhere; max-width: 100%; }
  @media (max-width: 900px) { .lanes { grid-template-columns: minmax(0, 1fr); } }
  @media (max-width: 600px) { .connect .big { width: 100%; } .stages { grid-template-columns: 1fr; } .stages li { border-right: 0; border-bottom: 1px solid var(--line); } }
</style>
