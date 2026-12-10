<script lang="ts">
  // "Watch the cast": what the page can see without being connected. A silent look at goggles the
  // browser was already given over USB, a look for the goggles on the local network where the
  // browser allows it, and everywhere the goggles' own address as a link and a QR code.
  import { app } from "#web/app.svelte.ts";
  import { presence, type UsbCast } from "#web/presence.svelte.ts";
  import { DEFAULT_ADDRESS } from "#web/lan.ts";
  import CastView from "#mods/screencast/web/CastView.svelte";
  import Icon from "./Icon.svelte";
  import Qr from "./Qr.svelte";

  const usb = $derived(app.castHere ?? (presence.usb.kind !== "none" ? presence.usb : null));
  const lan = $derived(presence.lan);
  const watching = $derived(presence.watching);
  const address = $derived(presence.address);

  let typed = $state("");
  let refused = $state(false);
  const add = async () => { refused = !(await presence.add(typed)); if (!refused) typed = ""; };
  const connectedHere = $derived(!!app.usb && !!app.link);
  const honest = $derived(presence.permission === "unsupported" || presence.permission === "denied");

  const usbText = (u: UsbCast) => u.kind === "live" ? (u.viewers > 1 ? `Live now, ${u.viewers} watching` : "Live now")
    : u.kind === "ready" ? "Goggles on USB. Cast ready" : "Goggles plugged in";
</script>

<div class="castnow card">
  <div class="head">
    <span class="badge"><Icon name="monitor" size={26} /></span>
    <div class="stack tight">
      <span class="eyebrow">Screen Cast</span>
      <h2>Watch the cast</h2>
    </div>
  </div>

  {#if watching}
    {#if watching.via === "lan"}
      <CastView lan={watching.base} autostart />
    {:else}
      <CastView usb={watching.device} control={app.link} autostart />
    {/if}
    <button class="link" onclick={() => (presence.watching = null)}>Close the player</button>
  {:else}
    {#if usb}
      <div class="row between tight">
        <span class="line"><Icon name={usb.kind === "live" ? "play" : usb.kind === "ready" ? "check" : "plug"} size={17} /> {usbText(usb)}</span>
        {#if usb.kind === "plugged"}
          <button onclick={app.connect} disabled={!!app.busy}>Connect</button>
        {:else}
          <button class="primary" onclick={() => app.watchCast("usb")} disabled={!!app.busy}>{usb.kind === "live" ? "Join" : "Watch"}</button>
        {/if}
      </div>
    {/if}

    {#if lan.kind === "found"}
      <div class="row between tight">
        <span class="line"><Icon name={lan.state === "live" ? "play" : "check"} size={17} />
          {lan.state === "live" ? `Live on ${lan.address}` : `Cast ready on ${lan.address}`}{lan.viewers > 0 ? `, ${lan.viewers} watching` : ""}</span>
        <button class="primary" onclick={() => app.watchCast("lan")}>Watch here</button>
      </div>
    {:else if honest}
      <p class="small muted">This browser cannot look at your network from here.</p>
    {:else if presence.permission === "prompt"}
      <div class="row between tight">
        <span class="line"><Icon name="info" size={17} /> Goggles on this Wi-Fi?</span>
        <button onclick={() => presence.look(true)}>Look for goggles on Wi-Fi</button>
      </div>
    {/if}

    <p class="small muted links"><Icon name="goggles" size={16} /> On the goggles' Wi-Fi? Open
      <a href="http://{DEFAULT_ADDRESS}">http://{DEFAULT_ADDRESS}</a>{#if presence.remembered[0]}{" "}or{" "}<a href="http://{presence.remembered[0]}">http://{presence.remembered[0]}</a>{/if}</p>
    <details class="qrbox small">
      <summary>QR code</summary>
      <div class="qrwrap">
        <Qr text={`http://${address}`} label={`QR code for http://${address}`} />
        <span class="small mono">{address}</span>
      </div>
    </details>
    <form class="addrform" onsubmit={(e) => { e.preventDefault(); void add(); }}>
      <input type="text" class="addr" bind:value={typed} placeholder="Address, 192.168.x.x" aria-label="The goggles' address" inputmode="decimal" />
      <button type="submit" disabled={!typed.trim()}>Add</button>
    </form>
    {#if refused}<p class="small bad">Not a local address</p>{/if}
    {#if connectedHere}
      {#if presence.joinCode}
        <div class="qrwrap">
          <Qr text={presence.joinCode} label="QR code to join the goggles' Wi-Fi" />
          <button class="link" onclick={() => (presence.joinCode = null)}>Hide join code</button>
        </div>
      {:else}
        <button class="link small" onclick={app.showJoinCode}>Show join code</button>
      {/if}
    {/if}
  {/if}
</div>

<style>
  .castnow { max-width: 620px; margin-inline: auto; width: 100%; box-sizing: border-box; gap: 12px; }
  .castnow > :global(*) { min-width: 0; }
  .head { display: flex; gap: 14px; align-items: center; }
  .badge { display: inline-grid; place-items: center; width: 48px; height: 48px; border-radius: 14px; background: var(--accent-soft); color: var(--accent); flex: none; }
  .tight { gap: 4px; }
  .line { display: inline-flex; gap: 7px; align-items: center; }
  .qrbox summary { cursor: pointer; color: var(--muted); }
  .qrwrap { display: grid; gap: 4px; justify-items: center; padding-top: 6px; }
  .addr { flex: 1 1 0; min-width: 0; width: 100%; }
  .addrform { display: flex; gap: 10px; }
  .links { margin: 0; line-height: 1.7; overflow-wrap: anywhere; }
  .links :global(svg) { vertical-align: -3px; margin-right: 3px; }
  .bad { color: var(--bad); }
</style>
