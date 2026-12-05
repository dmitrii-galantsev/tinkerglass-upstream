<script lang="ts">
  // The Wi-Fi part of the Screen Cast panel: the settings the goggles' menu entry reads when it
  // starts the bridge. Saved through the mod's settings like the card's form (all live, no
  // restart), each field on its own once it passes the bridge's check (settings.ts).
  import { app } from "#web/app.svelte.ts";
  import Icon from "#web/components/Icon.svelte";
  import { discoverable, fromConfig, invalid, KEY, LIMITS, pskState, reach, toConfig, DEFAULTS, type Field, type Wifi } from "./settings.ts";

  let stored = $state<Record<string, string>>({});
  /** Text being typed that is not saved (yet, or because the check refuses it). */
  let typed = $state<Partial<Record<Field, string>>>({});
  /** Fields left with text the check refuses: their error shows, also while typing on. */
  let refused = $state<Partial<Record<Field, true>>>({});
  let showPsk = $state(false);
  let copied = $state<string | null>(null);

  const w = $derived(fromConfig(stored));
  const where = $derived(reach(w));
  const psk = $derived(pskState(w.psk));
  const locked = $derived(!app.g || (!!app.busy && !app.finalCheck));
  const channels = Array.from({ length: LIMITS.channelMax - LIMITS.channelMin + 1 }, (_, i) => LIMITS.channelMin + i);

  // read again when the settings changed anywhere (the goggles' settings app too)
  $effect(() => {
    const g = app.g;
    void app.configTick;
    void app.status;
    if (!g) return;
    g.getConfig("screencast").then((c) => { stored = c; }, () => {});
  });

  const shown = (f: Field) => typed[f] ?? (toConfig({ [f]: w[f] })[KEY[f]]);
  const error = (f: Field) => (refused[f] && typed[f] !== undefined ? invalid(f, typed[f]) : null);

  async function save(f: Field, v: Wifi[Field]) {
    const values = toConfig({ [f]: v });
    await app.setConfig("screencast", values);
    if (app.error) return;
    stored = { ...stored, ...values };
    delete typed[f];
    delete refused[f];
  }
  /** A text field: saved when it is left with text that passes the check, else kept with the reason. */
  function typing(f: Field, v: string, left: boolean) {
    typed[f] = v;
    if (!left) return;
    if (invalid(f, v)) refused[f] = true;
    else void save(f, f === "ssid" || f === "psk" ? v : Number(v));
  }
  async function copy(cmd: string) {
    try { await navigator.clipboard.writeText(cmd); copied = cmd; setTimeout(() => { if (copied === cmd) copied = null; }, 2000); }
    catch { app.error = "copy failed: select the line and copy it"; }
  }
</script>

{#snippet text(f: Field, label: string, help: string)}
  <label class="small field">{label}
    <input id="screencast-{f}" type="text" value={shown(f)} disabled={locked} autocomplete="off" spellcheck="false"
      aria-invalid={!!error(f)} oninput={(e) => typing(f, e.currentTarget.value, false)} onchange={(e) => typing(f, e.currentTarget.value, true)} />
    {#if error(f)}<span class="err">Not saved: {error(f)}.</span>{:else}<span class="muted">{help}</span>{/if}
  </label>
{/snippet}

<section class="stack wifi" aria-labelledby="screencast-wifi">
  <h4 id="screencast-wifi">Wi-Fi</h4>
  <label class="small field net">Network
    <select id="screencast-net" value={w.net} disabled={locked} onchange={(e) => save("net", e.currentTarget.value as Wifi["net"])}>
      <option value="off">USB only</option>
      <option value="ap">Hotspot: the goggles host a network</option>
      <option value="join">Join: the goggles join your network</option>
    </select>
  </label>

  {#if w.net === "off"}
    <p class="small muted">Screen Cast streams over USB only. With Hotspot or Join, More → Screen Cast on the goggles streams over Wi-Fi instead, to <code>tg screencast</code> on a PC.</p>
  {:else}
    {#if w.net === "ap" && psk === "default"}
      <div class="note warn small" role="alert">
        <Icon name="alert" size={18} />
        <strong>The hotspot password is the public default, <code>{DEFAULTS.psk}</code>.</strong>
        <span>Anyone nearby who knows it (it is in the README) can join and watch the stream. Set your own below.</span>
      </div>
    {:else if psk === "open"}
      <div class="note warn small" role="alert">
        <Icon name="alert" size={18} />
        <strong>No password: {w.net === "ap" ? "an open hotspot" : "an open network"}.</strong>
        <span>Anyone in range can join it and watch the stream, which has no encryption of its own.</span>
      </div>
    {/if}

    <div class="grid">
      {@render text("ssid", w.net === "ap" ? "Hotspot name" : "Network name", `1 to ${LIMITS.ssidMax} bytes, no quotes or backslashes.`)}
      <div class="field small">
        <label for="screencast-psk">{w.net === "ap" ? "Hotspot password" : "Network password"}</label>
        <div class="row nowrap">
          <input id="screencast-psk" type={showPsk ? "text" : "password"} value={shown("psk")} disabled={locked} autocomplete="off" spellcheck="false"
            aria-invalid={!!error("psk")} oninput={(e) => typing("psk", e.currentTarget.value, false)} onchange={(e) => typing("psk", e.currentTarget.value, true)} />
          <button type="button" class="ghost" onclick={() => (showPsk = !showPsk)} aria-pressed={showPsk}>{showPsk ? "Hide" : "Show"}</button>
        </div>
        {#if error("psk")}<span class="err">Not saved: {error("psk")}.</span>
        {:else}<span class="muted">{LIMITS.pskMin} to {LIMITS.pskMax} ASCII characters, no quotes or backslashes; empty: an open network.</span>{/if}
      </div>
      {#if w.net === "ap"}
        <label class="small field">Channel (2.4 GHz)
          <select id="screencast-channel" value={w.channel} disabled={locked} onchange={(e) => save("channel", Number(e.currentTarget.value))}>
            {#each channels as c (c)}<option value={c}>{c}</option>{/each}
          </select>
        </label>
      {/if}
    </div>

    <details class="small">
      <summary>Ports and discovery</summary>
      <label class="check more"><input type="checkbox" checked={w.discovery} disabled={locked} onchange={(e) => save("discovery", e.currentTarget.checked)} />
        <span>Answer discovery, so <code>tg screencast --discover</code> finds the goggles</span></label>
      <div class="grid more">
        {@render text("port", "Stream port (TCP)", "1 to 65535.")}
        {#if w.discovery}{@render text("discoveryPort", "Discovery port (UDP)", `tg screencast --discover asks ${DEFAULTS.discoveryPort} only.`)}{/if}
      </div>
    </details>

    <div class="stack connect">
      <p class="small">
        <span class="muted">Address:</span>
        {#if where.address}<span class="mono">{where.address}</span>, once the PC has joined the hotspot <strong>{w.ssid}</strong>.
        {:else if discoverable(w)}given by your network; <code>tg screencast --discover</code> finds it.
        {:else}given by your network (your router lists it); discovery {w.discovery ? `on port ${w.discoveryPort} is not the one tg asks` : "is off"}, so replace ADDRESS below with it.{/if}
      </p>
      <p class="small"><span class="muted">Start it on the goggles:</span> More → Screen Cast (it reads these settings when it starts; choose it again to stop). Then watch on the PC:</p>
      {#each where.commands as cmd (cmd)}
        <div class="row nowrap cmd">
          <code>{cmd}</code>
          <button type="button" class="ghost" onclick={() => copy(cmd)}>{#if copied === cmd}<Icon name="check" size={14} /> Copied{:else}Copy{/if}</button>
        </div>
      {/each}
      <p class="small muted">
        This page can't play the Wi-Fi stream: a browser opens no raw TCP or UDP connections. <code>tg screencast</code> receives it
        (ffplay; <code>--tcp</code> for OBS, <code>--out</code> to record). The viewer above always uses USB.
      </p>
    </div>
  {/if}
</section>

<style>
  .wifi { gap: 12px; padding-top: 14px; border-top: 1px solid var(--line); min-width: 0; }
  .net { max-width: 460px; }
  select { width: 100%; min-width: 0; }
  h4 { font-size: 15px; margin: 0; }
  .grid { display: grid; gap: 12px; grid-template-columns: repeat(auto-fit, minmax(min(220px, 100%), 1fr)); max-width: 720px; }
  .more { padding-top: 10px; }
  .field { display: grid; gap: 5px; font-weight: 560; align-content: start; min-width: 0; }
  .field > span { font-weight: 400; }
  .nowrap { flex-wrap: nowrap; gap: 6px; min-width: 0; }
  .nowrap input { flex: 1; min-width: 0; }
  input[aria-invalid="true"] { border-color: var(--bad); }
  .err { color: var(--bad); }
  .connect { gap: 8px; }
  .cmd code { flex: 1; min-width: 0; overflow-wrap: anywhere; padding: 8px 10px; border-radius: var(--r-sm); background: var(--surface-2); border: 1px solid var(--line); }
  .cmd button { min-height: 36px; padding: 8px 12px; }
</style>
