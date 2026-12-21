<script lang="ts">
  import { onDestroy, untrack } from "svelte";
  import type { KeyName } from "#core/input.ts";
  import { NetworkRemote, type RemoteState } from "#web/network-remote.ts";
  import Remote from "./Remote.svelte";

  let { base, close }: { base: string; close: () => void } = $props();
  const client = new NetworkRemote(untrack(() => base));
  let pin = $state("");
  let status = $state<RemoteState | null>(null);
  let busy = $state(false);
  let error = $state("");
  let message = $state("");
  let timer: ReturnType<typeof setTimeout> | undefined;
  let alive = true;

  function failure(e: unknown) {
    return e instanceof Error && !(e instanceof TypeError || e instanceof DOMException)
      ? e.message : "Cannot reach the remote. Check Wi-Fi and local network access, or open the goggle GUI.";
  }

  async function refresh() {
    clearTimeout(timer);
    try {
      const current = await client.state();
      if (!alive || !client.connected) return;
      status = current;
      error = "";
      timer = setTimeout(() => void refresh(), 5000);
    } catch (e) {
      error = failure(e);
      status = null;
    }
  }

  async function connect() {
    if (busy) return;
    busy = true;
    error = message = "";
    try {
      if (!client.connected) await client.login(pin);
      if (!alive) { await client.logout(); return; }
      await refresh();
    } catch (e) { error = failure(e); }
    finally { busy = false; pin = ""; }
  }

  async function act(fn: () => Promise<unknown>, success = "") {
    if (!alive || !status) return;
    message = "";
    try {
      await fn();
      message = success;
    } catch (e) {
      message = failure(e);
      if (!client.connected) { clearTimeout(timer); status = null; }
    }
  }

  onDestroy(() => {
    alive = false;
    clearTimeout(timer);
    void client.logout().catch(() => {});
  });
</script>

<div class="stack control">
  <div class="row between">
    <strong>Remote: {base.slice(7)}</strong>
    <button onclick={close}>{status ? "Disconnect" : "Close"}</button>
  </div>
  {#if error}<p class="small" role="alert">{error}</p>{/if}
  {#if message}<p class="small" role="status">{message}</p>{/if}
  {#if status}
    <div class="row small">
      {#if status.battery}<span>Battery {status.battery.soc}%</span>{/if}
      <span>Screen Cast: {status.screencast.network ? "On network" : status.screencast.running ? "Running" : "Off"}</span>
    </div>
    <Remote networkKey={(key: KeyName) => act(() => client.key(key))} />
    {#if status.apps.length}
      <details>
        <summary>Launch an app</summary>
        <div class="row">
          {#each status.apps as entry (entry.id)}
            <button onclick={() => act(() => client.launch(entry.id), `Requested ${entry.label}.`)}>{entry.label}</button>
          {/each}
        </div>
      </details>
    {/if}
  {:else if error && client.connected}
    <button onclick={connect} disabled={busy}>Retry status</button>
  {:else}
    <p class="small muted">Only connect on trusted Wi-Fi. The PIN and commands travel over unencrypted HTTP.</p>
    <form class="row" onsubmit={(e) => { e.preventDefault(); void connect(); }}>
      <label>Control PIN <input type="password" inputmode="numeric" autocomplete="off" bind:value={pin} required disabled={busy} /></label>
      <button class="primary" disabled={busy || !pin}>{busy ? "Connecting…" : "Connect remote"}</button>
    </form>
  {/if}
</div>

<style>
  .control { width: 100%; min-width: 0; overflow-wrap: anywhere; gap: 10px; }
  input { width: 8rem; }
</style>
