<script lang="ts">
  // Each field is saved on its own once it passes the program's check (settings.ts); all are live.
  import { onDestroy } from "svelte";
  import type { PanelClient } from "#tg/panel";
  import { AP_ADDRESS, BANDS, CHANNELS_5G, DEFAULTS, FALLBACK_COUNTRY, fromConfig, invalid, LIMITS, problems, pskState, toConfig, type Band, type Field, type Network } from "./settings.ts";

  let { client }: { client: PanelClient } = $props();
  let stored = $state<Record<string, string>>({});
  /** Text being typed that is not saved (yet, or because the check refuses it). */
  let typed = $state<Partial<Record<Field, string>>>({});
  /** Fields left with text the check refuses: their error shows, also while typing on. */
  let refused = $state<Partial<Record<Field, true>>>({});
  let showPsk = $state(false);
  let busy = $state(false);
  let ready = $state(false);
  let error = $state("");
  let alive = true;

  const n = $derived(fromConfig(stored));
  const ap = $derived(n.mode === "hotspot");
  const fiveGhz = $derived(ap ? n.hotspot_5g : n.band !== "24");
  const sf = $derived(ap ? "ap_ssid" : "ssid");
  const pf = $derived(ap ? "ap_psk" : "psk");
  const psk = $derived(pskState(n[pf]));
  const locked = $derived(busy || !ready);
  const channels = Array.from({ length: LIMITS.channelMax - LIMITS.channelMin + 1 }, (_, i) => LIMITS.channelMin + i);
  const BAND_TEXT: Record<Band, string> = {
    both: "Both: 2.4 and 5 GHz, any channel",
    "5low": "5 GHz channels 36 to 48",
    "5": "5 GHz below 5.725 GHz",
    "24": "2.4 GHz only",
  };
  const refusals = $derived(problems(n));

  // read again when the settings changed anywhere (the goggles' settings app too); only the latest read counts
  let reads = 0;
  async function readConfig() {
    const read = ++reads;
    try {
      const c = await client.getConfig();
      if (alive && read === reads) { stored = c; ready = true; error = ""; }
    } catch (e) { if (alive) error = e instanceof Error ? e.message : String(e); }
  }
  void readConfig();
  const poll = setInterval(() => void readConfig(), 5000);
  onDestroy(() => { alive = false; clearInterval(poll); });

  const shown = (f: Field) => typed[f] ?? String(n[f]);
  const errorOf = (f: Field) => (refused[f] && typed[f] !== undefined ? invalid(f, typed[f]) : null);

  async function save(f: Field, v: Network[Field]) {
    if (busy) return;
    const values = toConfig({ [f]: v });
    busy = true;
    error = "";
    try {
      await client.setConfig(values);
      stored = { ...stored, ...values };
      ready = true;
      void readConfig();
      // text typed while the save ran is a newer draft: keep it
      if (typed[f] === undefined || typed[f] === String(v)) {
        delete typed[f];
        delete refused[f];
      }
    } catch (e) { error = e instanceof Error ? e.message : String(e); }
    finally { busy = false; }
  }
  /** A text field: saved when it is left with text that passes the check, else kept with the reason. */
  function typing(f: "ssid" | "psk" | "ap_ssid" | "ap_psk" | "country" | "control_pin" | "ntp_server" | "hostname", v: string, left: boolean) {
    typed[f] = v;
    if (!left) return;
    if (invalid(f, v)) refused[f] = true;
    else void save(f, v);
  }
</script>

<section class="stack net" aria-labelledby="network-settings">
  <h4 id="network-settings">Network</h4>
  <label class="small field mode">Mode
    <select id="network-mode" value={n.mode} disabled={locked} onchange={(e) => save("mode", e.currentTarget.value)}>
      <option value="hotspot">Hotspot: the goggles host a Wi-Fi network</option>
      <option value="join">Join: the goggles join your Wi-Fi network</option>
    </select>
  </label>

  <p class="small muted">The mode picks the link; the switch at the top of More > tinkerglass > Mods > Network on the goggles turns it on and off. Names and passwords are set here: the goggles have no keyboard.</p>

  <label class="small field"><span>Welcome page</span>
    <input id="network-portal" type="checkbox" checked={n.portal} disabled={locked} onchange={(e) => save("portal", e.currentTarget.checked)} />
    <span class="muted">A phone that joins gets a sign-in page that opens what the goggles serve (port 80; in hotspot mode also DNS for the system's connectivity check). Off: nothing on ports 53 or 80.</span>
  </label>

  {#if n.portal}
    <label class="small field">Control PIN
      <input id="network-control-pin" type="password" inputmode="numeric" pattern="[0-9]*" maxlength={LIMITS.pinDigits}
        value={shown("control_pin")} disabled={locked} autocomplete="off" spellcheck="false"
        aria-invalid={!!errorOf("control_pin")} oninput={(e) => typing("control_pin", e.currentTarget.value, false)}
        onchange={(e) => typing("control_pin", e.currentTarget.value, true)} />
      {#if errorOf("control_pin")}<span class="err">Not saved: {errorOf("control_pin")}.</span>
      {:else if n.control_pin === DEFAULTS.control_pin}<span class="warn-line">The control PIN is the public default 0000. Set your own before using the goggle GUI on a shared network.</span>
      {:else}<span class="muted">{LIMITS.pinDigits} digits. The goggle GUI is at <code>http://{n.mode === "hotspot" ? AP_ADDRESS : "<address>"}/gui</code> while Welcome page is on; change it on the goggles too (Network > Control PIN).</span>{/if}
    </label>
  {/if}

  {#if n.mode === "hotspot" && psk === "default"}
    <div class="note warn small" role="alert">
      <svg class="warnicon" viewBox="0 0 24 24" width="18" height="18" aria-hidden="true"><path fill="currentColor" d="M12 3 2 21h20L12 3zm1 14h-2v-2h2v2zm0-4h-2V9h2v4z"/></svg>
      <strong>The hotspot password is the public default, <code>{DEFAULTS.ap_psk}</code>.</strong>
      <span>Anyone nearby who knows it (it is in the README) can join the hotspot. Set your own below.</span>
    </div>
  {:else if psk === "open"}
    <div class="note warn small" role="alert">
      <svg class="warnicon" viewBox="0 0 24 24" width="18" height="18" aria-hidden="true"><path fill="currentColor" d="M12 3 2 21h20L12 3zm1 14h-2v-2h2v2zm0-4h-2V9h2v4z"/></svg>
      <strong>No password: {n.mode === "hotspot" ? "an open hotspot" : "an open network"}.</strong>
      <span>Anyone in range can join it.</span>
    </div>
  {/if}

  {#if fiveGhz}
    <div class="note warn small" role="alert">
      <strong>5 GHz Wi-Fi in the goggles can disturb DJI drones and the analog picture.</strong>
      <span>{ap ? "Turn 5 GHz hotspot off" : "Set the join band to 2.4 GHz"} unless you need 5 GHz.</span>
    </div>
  {/if}

  <div class="grid">
    <label class="small field">{n.mode === "hotspot" ? "Hotspot name" : "Network name"}
      <input id="network-ssid" type="text" value={shown(sf)} disabled={locked} autocomplete="off" spellcheck="false"
        aria-invalid={!!errorOf(sf)} oninput={(e) => typing(sf, e.currentTarget.value, false)} onchange={(e) => typing(sf, e.currentTarget.value, true)} />
      {#if errorOf(sf)}<span class="err">Not saved: {errorOf(sf)}.</span>
      {:else if refusals[sf] && typed[sf] === undefined}<span class="err">{n.mode === "hotspot" ? "The hotspot" : "The link"} will not start: the name {refusals[sf]}.</span>
      {:else}<span class="muted">1 to {LIMITS.ssidMax} bytes, no quotes or backslashes.</span>{/if}
    </label>
    <div class="field small">
      <label for="network-psk">{n.mode === "hotspot" ? "Hotspot password" : "Network password"}</label>
      <div class="row nowrap">
        <input id="network-psk" type={showPsk ? "text" : "password"} value={shown(pf)} disabled={locked} autocomplete="off" spellcheck="false"
          aria-invalid={!!errorOf(pf)} oninput={(e) => typing(pf, e.currentTarget.value, false)} onchange={(e) => typing(pf, e.currentTarget.value, true)} />
        <button type="button" class="ghost" onclick={() => (showPsk = !showPsk)} aria-pressed={showPsk}>{showPsk ? "Hide" : "Show"}</button>
      </div>
      {#if errorOf(pf)}<span class="err">Not saved: {errorOf(pf)}.</span>
      {:else}<span class="muted">{LIMITS.pskMin} to {LIMITS.pskMax} ASCII characters, no quotes or backslashes; empty: an open network.</span>{/if}
    </div>
    {#if n.mode === "hotspot"}
      <label class="small field"><span>5 GHz hotspot</span>
        <input id="network-hotspot-5g" type="checkbox" checked={n.hotspot_5g} disabled={locked} onchange={(e) => save("hotspot_5g", e.currentTarget.checked)} />
      </label>
      {#if n.hotspot_5g}
        <label class="small field">5 GHz channel
          <select id="network-channel-5g" value={n.channel_5g} disabled={locked} onchange={(e) => save("channel_5g", e.currentTarget.value)}>
            {#each CHANNELS_5G as c (c)}<option value={c}>{c}</option>{/each}
          </select>
          {#if refusals.channel_5g}<span class="err">The hotspot will not start: channel {n.channel_5g} {refusals.channel_5g}.</span>{/if}
        </label>
      {:else}
        <label class="small field">2.4 GHz channel
          <select id="network-channel" value={n.channel} disabled={locked} onchange={(e) => save("channel", Number(e.currentTarget.value))}>
            {#each channels as c (c)}<option value={c}>{c || "Automatic"}</option>{/each}
          </select>
          {#if refusals.channel}<span class="err">The hotspot will not start: channel {n.channel} {refusals.channel}.</span>{/if}
        </label>
      {/if}
      <label class="small field">Hotspot country
        <input id="network-country" type="text" maxlength="2" value={shown("country")} disabled={locked} autocomplete="off" spellcheck="false"
          aria-invalid={!!errorOf("country")} oninput={(e) => typing("country", e.currentTarget.value, false)} onchange={(e) => typing("country", e.currentTarget.value, true)} />
        {#if errorOf("country")}<span class="err">Not saved: {errorOf("country")}.</span>{/if}
        {#if refusals.country}<span class="err">The saved country {refusals.country}.</span>{/if}
        <span class="muted">Empty uses {FALLBACK_COUNTRY}. Use the country where the goggles are and check local rules for outdoor use.</span>
      </label>
    {:else}
      <label class="small field">Join band
        <select id="network-band" value={n.band} disabled={locked} onchange={(e) => save("band", e.currentTarget.value)}>
          {#each BANDS as b (b)}<option value={b}>{BAND_TEXT[b]}</option>{/each}
        </select>
      </label>
    {/if}
  </div>

  <div class="grid">
    <label class="small field"><span>Sync clock on connect</span>
      <input id="network-clock-sync" type="checkbox" checked={n.clock_sync} disabled={locked} onchange={(e) => save("clock_sync", e.currentTarget.checked)} />
      <span class="muted">Each time the link comes up, the goggles set their clock once from the NTP server; not while Analog FPV is on. Sync clock on the goggles' Network page does it at once.</span>
    </label>
    <label class="small field">NTP server
      <input id="network-ntp-server" type="text" value={shown("ntp_server")} disabled={locked} autocomplete="off" spellcheck="false"
        aria-invalid={!!errorOf("ntp_server")} oninput={(e) => typing("ntp_server", e.currentTarget.value, false)} onchange={(e) => typing("ntp_server", e.currentTarget.value, true)} />
      {#if errorOf("ntp_server")}<span class="err">Not saved: {errorOf("ntp_server")}.</span>
      {:else}<span class="muted">Host name or IPv4 address. Plain NTP: anyone on the network path can fake the time.</span>{/if}
    </label>
  </div>

  <p class="small muted">
    Switch it on at the top of More > tinkerglass > Mods > Network on the goggles (the same switch turns it off; the page says why when it does not connect); Screen Cast then streams over it. These settings apply at once: a link that is up comes up again with them.
    {#if n.mode === "hotspot"}The goggles' address on their hotspot is <span class="mono">{AP_ADDRESS}</span>.{:else}The goggles' address is given by your network (your router lists it).{/if}
    Watch Screen Cast with <code>tg screencast --discover</code>; its stream has no password, so anyone on this network can watch it.
  </p>

  <h4 id="network-mdns">mDNS</h4>
  <label class="small field mode">Name
    <input id="network-hostname" type="text" maxlength={LIMITS.hostnameMax} value={shown("hostname")} disabled={locked} autocomplete="off" spellcheck="false"
      aria-invalid={!!errorOf("hostname")} oninput={(e) => typing("hostname", e.currentTarget.value, false)} onchange={(e) => typing("hostname", e.currentTarget.value, true)} />
    {#if errorOf("hostname")}<span class="err">Not saved: {errorOf("hostname")}.</span>{/if}
    {#if refusals.hostname}<span class="err">The saved name {refusals.hostname}.</span>{/if}
    <span class="muted">With the mDNS switch on (More → tinkerglass → Mods → Network) the goggles answer to <span class="mono">{n.hostname === "auto" ? "tinkerglass-<id>" : n.hostname || "…"}.local</span> with the IPv4 address of each network that is up: the Wi-Fi link and USB alike, also without the Network switch, and list themselves as <span class="mono">_tinkerglass._tcp</span> for DNS-SD browsing. <span class="mono">auto</span>: tinkerglass- and the last four digits of the Wi-Fi MAC, so every goggles differs; the goggles show the full name under the mDNS switch. Empty: announce nothing. IPv4 only; the name is not checked against other devices.</span>
  </label>
  {#if error}<p class="small err" role="alert">{error}</p>{/if}
</section>

<style>
  .net { gap: 12px; min-width: 0; }
  .mode { max-width: 460px; }
  select { width: 100%; min-width: 0; }
  h4 { font-size: 15px; margin: 0; }
  .grid { display: grid; gap: 12px; grid-template-columns: repeat(auto-fit, minmax(min(220px, 100%), 1fr)); max-width: 720px; }
  .field { display: grid; gap: 5px; font-weight: 560; align-content: start; min-width: 0; }
  .field > span { font-weight: 400; }
  .nowrap { flex-wrap: nowrap; gap: 6px; min-width: 0; }
  .nowrap input { flex: 1; min-width: 0; }
  input[aria-invalid="true"] { border-color: var(--bad, #c33); }
  .err { color: var(--bad, #c33); }
  .warn-line { color: var(--warn, #b26a00); }
  .warnicon { flex: none; }
</style>
