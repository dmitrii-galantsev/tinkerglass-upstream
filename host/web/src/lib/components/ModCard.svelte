<script lang="ts">
  import OriginLinks from "./OriginLinks.svelte";
  import { untrack, type Component } from "svelte";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import { device } from "#core/contract.ts";
  import { needsReload, parseConfig, type ConfigField, type Manifest } from "#core/mod/manifest.ts";
  import { safeModLink } from "#web/mod-catalog.ts";
  import type { InstalledMods } from "#core/mod/installed.ts";
  import { modSource } from "#core/mod/source.ts";
  import { createDebouncer, enumStyle, intBounds, normalizeInt, settingsLayout, type ConfigFieldExt, type ManifestExt, type SettingNode } from "#web/settings-ui.ts";
  import { plain } from "#web/stack.ts";
  import { toasts } from "#web/toast.svelte.ts";
  import AvailableMod from "./AvailableMod.svelte";
  import ExternalPanel from "./ExternalPanel.svelte";
  import Icon, { type IconName } from "./Icon.svelte";

  let { id, version, manifest, snapshot, active = true, ondirty }: { id: string; version: string; manifest?: Manifest; snapshot: InstalledMods | null; active?: boolean; ondirty?: (dirty: boolean) => void } = $props();

  const installed = $derived(snapshot?.mods.find((item) => item.id === id));
  // First-party panels are compiled into the site; release panels run in the sandbox.
  type PanelModule = { default: Component<{ manifest: Manifest }>; handles?: string[] };
  const panels = import.meta.glob("../../../../../mods/*/web/LegacyPanel.svelte") as Record<string, () => Promise<PanelModule>>;
  const panelKey = $derived(Object.keys(panels).find((k) => k.includes(`/mods/${id}/web/`)));
  let panel = $state<PanelModule | null>(null);
  $effect(() => {
    const key = panelKey;
    panel = null;
    if (key)
      panels[key]().then(
        (m) => { if (panelKey === key) panel = m; },
        (e: unknown) => app.log(`${id}: the settings panel did not load: ${e instanceof Error ? e.message : String(e)}`),
      );
  });
  let panelError = $state("");
  const hasPanel = $derived(!!snapshot && !panelError &&
    !!((installed?.release?.panel?.stored && installed.release.panel) || installed?.local?.meta.panel));
  const panelDeclared = $derived(!!(installed?.release?.panel || installed?.local?.meta.panel || manifest?.web?.panel));
  const loadingPanel = $derived(!snapshot && !!manifest?.web?.panel);
  const legacyPanel = $derived(!!snapshot && !!installed && !installed.release && !installed.local && !!panel && !panelError);
  $effect(() => { void snapshot?.dir; void snapshot?.ram; void version; panelError = ""; });
  const source = $derived(installed?.release ? modSource(installed.release.identity.source) : undefined);
  const fields = $derived(
    !manifest?.config ? [] : Object.entries(manifest.config).filter(([k]) => !legacyPanel || !panel?.handles?.includes(k)) as [string, ConfigFieldExt][],
  );

  const GLYPHS: Record<string, IconName> = {
    saturation: "saturation", contrast: "contrast", brightness: "brightness", gamma: "gamma", calm: "calm", picture: "picture",
  };
  const glyphIcon = (name?: string): IconName => (name && GLYPHS[name]) || "settings";

  type Value = boolean | string | number;
  let values = $state<Record<string, Value>>({});
  let savedValues = $state<Record<string, Value>>({});
  let changed = $state<string[]>([]);   // non-live keys edited since the last load or save
  const dirty = $derived(changed.length > 0);
  $effect(() => {
    const d = dirty;
    untrack(() => ondirty?.(d));
  });
  const reload = $derived(!!manifest && needsReload(manifest, changed));
  const hasConfig = $derived(!!manifest?.config && Object.keys(manifest.config).length > 0);
  const hasManual = $derived(fields.some(([, f]) => !f.live));
  const hasData = $derived(!!manifest?.data && Object.keys(manifest.data).length > 0);
  const saveMode = $derived<"dirty" | "manual" | "auto" | "session">(
    dirty ? "dirty" : hasManual ? "manual" : hasConfig || hasData ? "auto" : "session",
  );
  // a save of this mod just finished: the pill says "Saved" in place for a moment (no extra row)
  const justSaved = $derived(app.savedFor === id);

  const LIVE_WAIT_MS = 250;
  let liveDirty = $state<string[]>([]);
  let pending = $state(false);
  let applying = $state(0);
  const layout = $derived(manifest?.config
    ? settingsLayout((manifest as ManifestExt).sections, manifest.config, fields, values)
    : { sections: [], loose: [] });
  const modName = $derived(manifest?.name ?? id);

  const sectionKey = () => `tg.sections.${id}`;
  function storedSections(): Record<string, boolean> {
    try {
      const value: unknown = JSON.parse(localStorage.getItem(sectionKey()) ?? "{}");
      return value && typeof value === "object" ? value as Record<string, boolean> : {};
    } catch { return {}; }
  }
  let openSections = $state<Record<string, boolean>>(typeof localStorage === "undefined" ? {} : storedSections());
  function rememberSection(section: string, open: boolean) {
    openSections = { ...openSections, [section]: open };
    try { localStorage.setItem(sectionKey(), JSON.stringify(openSections)); } catch { /* private mode */ }
  }

  // as the goggles store them (they check each value against the installed schema)
  const stored = (v: Value) => (typeof v === "boolean" ? (v ? "1" : "0") : String(v));
  const only = (keys: string[], source: Record<string, Value> = values) =>
    Object.fromEntries(keys.map((k) => [k, stored(source[k])]));
  const current = (key: string, f: ConfigField): Value => values[key] ?? f.default;
  const num = (key: string, f: ConfigField) => Number(current(key, f));
  const bounds = intBounds;

  function describe(keys: string[], source: Record<string, Value> = values): string {
    return keys.map((k) => {
      const f = manifest?.config?.[k];
      const v = source[k];
      if (!f) return k;
      if (f.type === "bool") return `${f.label} ${v ? "On" : "Off"}`;
      if (f.type === "pin" || f.secret) return `${f.label} updated`;
      if (f.type === "int") return `${f.label} ${v}${f.unit ? ` ${f.unit}` : ""}`;
      return `${f.label} ${v}`;
    }).join(", ");
  }
  const announce = (text: string, error: string | null = app.error) => {
    if (error) toasts.show(`${modName}: ${error}`, "bad");
    else toasts.show(`${modName}: ${text} saved`);
  };

  let liveChain: Promise<void> = Promise.resolve();
  function sendLive(keys: string[], vals: Record<string, string>, sent: Record<string, Value>, summary: string) {
    applying++;
    const run = async () => {
      try {
        await app.setConfig(id, vals);
        if (!app.error) {
          for (const k of keys) if (values[k] === sent[k]) savedValues[k] = sent[k];
          announce(summary, null);
        } else {
          announce(summary, app.error);
        }
      } finally { applying--; }
    };
    liveChain = liveChain.then(run, run);
  }
  const liveFlush = createDebouncer(() => {
    pending = false;
    if (!liveDirty.length) return;
    const keys = liveDirty;
    liveDirty = [];
    const sent = Object.fromEntries(keys.map((k) => [k, values[k]]));
    sendLive(keys, only(keys), sent, describe(keys, sent));
  }, LIVE_WAIT_MS);
  function queueLive(key: string) {
    if (!liveDirty.includes(key)) liveDirty = [...liveDirty, key];
    pending = true;
    liveFlush.schedule();
  }
  function flushLive() {
    if (!pending) return;
    pending = false;
    liveFlush.flush();
  }
  // a live setting (the mod picks it up by itself) is written after a pause in the input; the
  // others wait for Save. Each save sends only its keys: the goggles merge them with the rest.
  const edit = (key: string, v: Value, flush = false) => {
    values[key] = v;
    if (manifest?.config?.[key]?.live) {
      queueLive(key);
      if (flush) flushLive();
    } else if (!changed.includes(key)) changed = [...changed, key];
  };
  const editInt = (key: string, f: ConfigField, el: HTMLInputElement, flush = false) =>
    edit(key, normalizeInt(Number(el.value), f), flush);
  const setIntExact = (key: string, f: ConfigField, el: HTMLInputElement) => {
    const raw = el.value.trim() === "" ? Number(f.default) : Number(el.value);
    const n = normalizeInt(raw, f);
    el.value = String(n);
    edit(key, n, true);
  };
  const stepInt = (key: string, f: ConfigField, direction: number) =>
    edit(key, normalizeInt(num(key, f) + direction * bounds(f).step, f), true);
  const reset = (key: string, f: ConfigField) => edit(key, f.default, true);
  const save = () => {
    const keys = changed;
    if (!keys.length) return;
    const vals = only(keys);
    const sent = Object.fromEntries(keys.map((k) => [k, values[k]]));
    const summary = describe(keys, sent);
    changed = [];
    void app.setConfig(id, vals).then(() => {
      if (!app.error) {
        for (const k of keys) if (values[k] === sent[k]) savedValues[k] = sent[k];
        announce(summary, null);
      } else {
        changed = [...new Set([...keys, ...changed])];
        announce(summary, app.error);
      }
    });
  };
  const discard = () => {
    values = { ...savedValues };
    changed = [];
  };

  // read again when the settings changed anywhere (an event over the link) or after a refresh
  $effect(() => {
    const g = app.g;
    void app.configTick;
    void app.status;
    if (hasPanel || !manifest?.config || !g) return;
    g.getConfig(id).then((c) => {
      const fresh = parseConfig(manifest!, Object.entries(c).map(([k, v]) => `${k}=${v}`).join("\n"));
      savedValues = { ...fresh };
      for (const k of [...changed, ...liveDirty]) fresh[k] = values[k];   // keep what is being edited
      values = fresh;
    }, () => {});
  });

  async function upload(slot: { label: string; file: string; max_kb: number }, input: HTMLInputElement) {
    const f = input.files?.[0];
    if (!f) return;
    if (f.size > slot.max_kb * 1024) { app.error = `${f.name} is larger than ${slot.max_kb} KB`; return; }
    await app.setData(id, slot.file, new Uint8Array(await f.arrayBuffer()));
    announce(slot.label);
    input.value = "";
  }
</script>

{#snippet fieldNode(node: SettingNode, glyph?: string)}
  {@const key = node.key}
  {@const f = node.field}
  {@const help = f.help ? plain(f.help) : ""}
  <div class="setting" class:bool={f.type === "bool"} class:int={f.type === "int"} data-setting={key}>
    <div class="row-line">
      <div class="flabel-wrap">
        {#if glyph}<span class="glyph" aria-hidden="true"><Icon name={glyphIcon(glyph)} size={15} /></span>{/if}
        {#if f.type === "enum"}
          <span class="flabel" id="{id}-{key}-label">{f.label}</span>
        {:else}
          <label class="flabel" for="{id}-{key}">{f.label}</label>
        {/if}
        {#if help}
          <button type="button" class="info" aria-label="About {f.label}" title={help}><Icon name="info" size={13} /></button>
        {/if}
      </div>

      {#if f.type === "bool"}
        <label class="switch">
          <input type="checkbox" role="switch" id="{id}-{key}" checked={!!current(key, f)}
            onchange={(e) => edit(key, e.currentTarget.checked, true)} />
          <span class="sr">{f.label}</span>
        </label>
      {:else if f.type === "int"}
        {@const b = bounds(f)}
        <div class="int-ctrl">
          <button type="button" class="step" aria-label="Decrease {f.label}" onclick={() => stepInt(key, f, -1)}
            disabled={num(key, f) <= b.min}><Icon name="minus" size={13} /></button>
          <input type="range" id="{id}-{key}" min={b.min} max={b.max} step={b.step} value={num(key, f)}
            aria-valuetext="{num(key, f)}{f.unit ?? ''}"
            ondblclick={() => reset(key, f)}
            oninput={(e) => editInt(key, f, e.currentTarget)}
            onchange={(e) => editInt(key, f, e.currentTarget, true)} />
          <button type="button" class="step" aria-label="Increase {f.label}" onclick={() => stepInt(key, f, 1)}
            disabled={num(key, f) >= b.max}><Icon name="plus" size={13} /></button>
          <label class="exact">
            <span class="sr">{f.label} exact value</span>
            <input type="number" inputmode="decimal" min={b.min} max={b.max} step={b.step} value={num(key, f)}
              onchange={(e) => setIntExact(key, f, e.currentTarget)} />
            {#if f.unit}<span class="unit" aria-hidden="true">{f.unit}</span>{/if}
          </label>
          <button type="button" class="reset-btn" aria-label="Reset {f.label} to {f.default}{f.unit ?? ''}"
            title="Reset to {f.default}{f.unit ?? ''}" onclick={() => reset(key, f)}
            disabled={num(key, f) === Number(f.default)}><Icon name="refresh" size={12} /></button>
        </div>
      {:else if f.type === "enum"}
        {#if enumStyle(f) === "seg"}
          <div class="seg compact" role="group" aria-labelledby="{id}-{key}-label">
            {#each f.options ?? [] as o (o)}
              <button type="button" aria-pressed={String(current(key, f)) === o} onclick={() => edit(key, o, true)}>{o}</button>
            {/each}
          </div>
        {:else}
          <select id="{id}-{key}" aria-labelledby="{id}-{key}-label" value={String(current(key, f))}
            onchange={(e) => edit(key, e.currentTarget.value, true)}>
            {#each f.options ?? [] as o (o)}<option value={o}>{o}</option>{/each}
          </select>
        {/if}
      {:else if f.type === "pin"}
        <input id="{id}-{key}" type="password" inputmode="numeric" pattern="[0-9]*"
          maxlength={device.limits.settings_pin_digits} value={String(current(key, f))} autocomplete="off"
          oninput={(e) => edit(key, e.currentTarget.value)}
          onchange={(e) => edit(key, e.currentTarget.value, true)} />
      {:else if f.type === "string"}
        <input id="{id}-{key}" type={f.secret ? "password" : "text"} value={String(current(key, f))}
          autocomplete="off" oninput={(e) => edit(key, e.currentTarget.value)}
          onchange={(e) => edit(key, e.currentTarget.value, true)} />
      {/if}
    </div>
    {#if node.children.length}
      <div class="when-group" role="group" aria-label="{f.label} adjustments">
        <div class="wg-head">Adjustments</div>
        {#each node.children as child (child.key)}
          {@render fieldNode(child)}
        {/each}
      </div>
    {/if}
  </div>
{/snippet}

<div class="mc">
<AvailableMod {id} {manifest} {version} {source} tag={installed?.release?.identity.tag}
  detailHref={resolve("/mod/installed/[id]", { id })}
  local={!!installed?.local}>
  {#if installed}<OriginLinks origin={snapshot?.origins?.mods[id]} release={installed.release?.identity}
    fallback={installed.local ? "Local archive, source not recorded" : "Older install or dev push, source not recorded"} />{/if}
  {#if manifest?.links?.companions?.length}
    <p class="small">Works with: {#each manifest.links.companions as c, i (c.url)}{i ? ", " : ""}{#if safeModLink(c.url)}<a href={safeModLink(c.url) ?? undefined}>{c.label}</a>{:else}{c.label}{/if}{/each}</p>
  {/if}

  <hr class="mod-divider" />

  {#if !hasPanel && !loadingPanel}
    <div class="save-pill">
      {#if pending || applying > 0}
        <span class="pill accent"><span class="spin" aria-hidden="true"></span> Applying…</span>
      {:else if justSaved}
        <span class="pill ok"><Icon name="check" size={14} /> Saved</span>
      {:else if saveMode === "dirty"}
        <span class="pill warn">Unsaved changes</span>
      {:else if saveMode === "auto"}
        <span class="pill ok">Auto-saves</span>
      {:else if saveMode === "manual"}
        <span class="pill idle">Manual save</span>
      {:else}
        <span class="pill idle">Session only</span>
      {/if}
    </div>
  {/if}

  {#if snapshot && installed && hasPanel}
    {#if active}
      {#key `${snapshot.dir}:${snapshot.ram}:${version}`}
        <ExternalPanel {snapshot} mod={installed} onerror={(message) => { panelError = message; }} />
      {/key}
    {/if}
  {:else if legacyPanel && panel && manifest}
    <panel.default {manifest} />
  {:else if panelError}
    <p class="small" role="alert">The panel failed to load: {panelError} Generic settings are shown instead.</p>
  {:else if panelDeclared && !loadingPanel}
    <p class="small muted">This mod's panel is not stored on the goggles; install it again to use it. Generic settings are shown instead.</p>
  {/if}

  {#if loadingPanel}
    <p class="small muted" role="status">Loading…</p>
  {/if}

  {#if !hasPanel && !loadingPanel && manifest && (layout.sections.length || layout.loose.length)}
    <form class="fields" onsubmit={(e) => { e.preventDefault(); save(); }}>
      {#if layout.sections.length}
        <div class="sections">
          {#each layout.sections as sec (sec.id)}
            <details class="section-card" open={!!openSections[sec.id]}
              ontoggle={(e) => rememberSection(sec.id, e.currentTarget.open)}>
              <summary title={sec.info.summary ? plain(sec.info.summary) : undefined}>
                <span class="sec-ico" aria-hidden="true"><Icon name={glyphIcon(sec.info.glyph)} size={15} /></span>
                <span class="sec-title"><strong>{sec.info.label}</strong></span>
                {#if sec.hint}<span class="pill idle sec-hint">{sec.hint}</span>{/if}
                <span class="sec-chev" aria-hidden="true"><Icon name="chevron" size={14} /></span>
              </summary>
              <div class="sec-body">
                {#each sec.fields as item (item.key)}
                  {@render fieldNode({ key: item.key, field: item.field, children: [] }, item.field.glyph ?? sec.info.glyph)}
                {/each}
              </div>
            </details>
          {/each}
        </div>
      {/if}
      {#if layout.loose.length}
        <div class="loose">
          {#each layout.loose as node (node.key)}
            {@render fieldNode(node)}
          {/each}
        </div>
      {/if}

      {#if dirty}
        <div class="save-bar dirty">
          <span class="small">You have unsaved changes.{reload ? " Saving restarts the mods." : ""}</span>
          <div class="row">
            <button type="button" class="ghost" onclick={discard} disabled={!!app.busy}>Discard</button>
            <button class="primary" disabled={!!app.busy}>{reload ? "Save and restart mods" : "Save"}</button>
          </div>
        </div>
      {/if}
    </form>
  {/if}

  {#if !hasPanel && !loadingPanel && !legacyPanel && manifest?.data}
    <div class="stack tight">
      {#each Object.entries(manifest.data) as [key, slot] (key)}
        <label class="small">{slot.label}
          <input id="{id}-data-{key}" type="file" accept={slot.accept} onchange={(e) => upload(slot, e.currentTarget)} /></label>
      {/each}
    </div>
  {/if}

</AvailableMod>
</div>

<style>
  .mod-divider { width: 100%; margin: 0; border: 0; border-top: 1px solid var(--line); }
  .tight { gap: 5px; }
  /* the save state swaps text in place: the pill keeps its width, so nothing moves */
  .save-pill { display: flex; justify-content: flex-end; margin-block: -5px -3px; }
  .save-pill .pill { min-width: 7.5em; justify-content: center; padding: 3px 9px; font-size: 12px; }
  .spin { width: 10px; height: 10px; border: 2px solid currentColor; border-right-color: transparent; border-radius: 50%; animation: spin 0.8s linear infinite; flex: none; }
  @keyframes spin { to { transform: rotate(360deg); } }

  .mc { min-width: 0; }
  .mc :global(.available) { padding: 6px 12px; gap: 2px; min-width: 0; }
  .mc :global(.available .top) { flex-wrap: wrap; min-width: 0; }
  .mc :global(.available .heading) { display: flex; align-items: baseline; gap: 3px 8px; flex-wrap: wrap; min-width: 0; }
  .mc :global(.available .byline) { white-space: nowrap; }
  .fields { display: grid; gap: 0; }
  .sections { display: grid; gap: 4px; margin-bottom: 3px; }
  .loose { display: grid; grid-template-columns: minmax(0, 1fr); }
  .setting { display: grid; gap: 2px; min-width: 0; padding: 2px 0; border-top: 1px solid var(--line); }
  .loose > .setting:first-child, .loose > .setting:nth-child(2) { border-top: 0; }
  .loose > .setting:first-child { padding-top: 2px; }
  .loose > .setting:nth-child(2) { padding-top: 2px; }
  .row-line { display: flex; align-items: center; gap: 10px; min-height: 28px; min-width: 0; }
  .flabel-wrap { display: flex; align-items: center; gap: 6px; min-width: 0; flex: 1; }
  .flabel { font-weight: 600; color: var(--ink); font-size: 13.5px; line-height: 1.25; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .glyph { display: inline-grid; place-items: center; width: 22px; height: 22px; border-radius: 6px; flex: none;
    background: var(--surface-2); color: var(--accent); }
  .info { display: inline-flex; align-items: center; justify-content: center; width: 22px; height: 22px; min-height: 0; padding: 0; border: 0;
    background: none; border-radius: 50%; flex: none; color: var(--tx4); cursor: help; }
  .info:hover, .info:focus-visible { color: var(--accent); background: var(--accent-soft); outline: none; }

  /* int: label left, then the whole row is the control: steps, track, value field, unit, reset */
  .setting.int .row-line { gap: 8px; }
  .setting.int .flabel-wrap { flex: 0 1 auto; min-width: 0; max-width: 42%; }
  .int-ctrl { display: flex; align-items: center; gap: 4px; flex: 1; min-width: 0; justify-content: flex-end; }
  .int-ctrl input[type="range"] { flex: 1; min-width: 56px; width: auto; margin: 0; height: 18px; }
  .step, .reset-btn { display: inline-grid; place-items: center; width: 26px; height: 26px; min-height: 26px; padding: 0; flex: none;
    border-radius: 6px; border: 1px solid var(--line); background: var(--surface); color: var(--muted); }
  .step:hover:not(:disabled), .reset-btn:hover:not(:disabled) { border-color: var(--accent); color: var(--accent); background: var(--accent-soft); }
  .step:disabled, .reset-btn:disabled { opacity: 0.35; }
  .reset-btn { border-color: transparent; background: transparent; }
  .exact { display: inline-flex; align-items: center; gap: 2px; flex: none; }
  .exact input { width: 4.4em; text-align: right; padding: 4px 5px; min-height: 26px; height: 26px; font-size: 12.5px; font-variant-numeric: tabular-nums; border-radius: 6px; }
  .unit { color: var(--muted); font-size: 11.5px; min-width: 0.8em; }
  .row-line > .seg { flex: none; }
  .seg.compact { border-radius: 8px; padding: 1px; gap: 1px; flex: none; }
  .seg.compact button { min-height: 26px; padding: 0 8px; font-size: 12px; border-radius: 7px; }
  .row-line > input, .row-line > select { min-height: 28px; padding: 4px 7px; font-size: 13px; border-radius: 7px; max-width: 190px; flex: none; }
  .setting .switch input { width: 38px; height: 22px; }
  .setting .switch input::after { width: 16px; height: 16px; top: 3px; left: 3px; }
  .setting .switch input:checked::after { transform: translateX(16px); }

  /* collapsible section: compact header, dense two-column rows */
  .section-card { border: 1px solid var(--line); border-radius: 8px; overflow: hidden; min-width: 0;
    background: color-mix(in srgb, var(--surface-2) 36%, var(--surface)); }
  .section-card > summary { display: flex; align-items: center; gap: 7px; padding: 2px 8px; min-height: 28px;
    list-style: none; cursor: pointer; }
  .section-card > summary::-webkit-details-marker { display: none; }
  .section-card > summary:hover .sec-ico { background: var(--accent-soft); }
  .sec-ico { display: inline-grid; place-items: center; width: 24px; height: 24px; border-radius: 6px; flex: none;
    background: var(--surface); color: var(--accent); border: 1px solid var(--line); }
  .sec-title { display: flex; align-items: baseline; gap: 6px; min-width: 0; flex: 1; }
  .sec-title strong { font-size: 13px; font-weight: 660; color: var(--ink); }
  .sec-hint { flex: none; padding: 2px 7px; font-size: 11px; }
  .sec-chev { display: inline-flex; color: var(--muted); flex: none; transition: transform 0.15s; }
  .section-card[open] .sec-chev { transform: rotate(90deg); }
  .sec-body { display: grid; grid-template-columns: 1fr; padding: 0 8px 1px; border-top: 1px solid var(--line); background: var(--surface); }
  .sec-body .setting { padding: 2px 0; }
  .sec-body .setting:first-child { border-top: 0; }

  .when-group { display: grid; grid-template-columns: minmax(0, 1fr); margin-top: 2px; padding-left: 8px; border-left: 2px solid var(--line); }
  .wg-head { font: 650 10.5px/1.3 var(--f-ui); letter-spacing: 0.08em; text-transform: uppercase; color: var(--muted); padding: 3px 0 0; }
  .when-group .setting { padding: 4px 0; border-top: 0; }
  .setting:has(> .when-group) { grid-column: 1 / -1; }
  .save-bar { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 8px 12px;
    margin-top: 6px; padding: 8px 10px; border-radius: 8px; background: var(--warn-soft);
    border: 1px solid color-mix(in srgb, var(--warn) 30%, transparent); grid-column: 1 / -1; }


  @media (min-width: 900px) {
    .loose, .sec-body, .when-group { grid-template-columns: repeat(2, minmax(0, 1fr)); column-gap: 26px; }
    .loose > .setting:nth-child(3) { border-top: 1px solid var(--line); }
  }
  @media (max-width: 899px) {
    .loose > .setting:first-child { border-top: 0; }
  }
  @media (max-width: 560px) {
    .row-line { min-height: 36px; gap: 4px 8px; flex-wrap: wrap; }
    .setting.bool .row-line { flex-wrap: nowrap; }
    .setting:not(.bool) .flabel-wrap, .setting.int .flabel-wrap { flex: 1 1 100%; max-width: none; }
    .int-ctrl, .row-line > .seg { flex: 1 1 100%; }
    .row-line > .seg { flex-wrap: wrap; width: 100%; }
    .setting:not(.bool) > .row-line > input, .setting:not(.bool) > .row-line > select { flex: 1; max-width: none; }
    .step, .reset-btn { width: 36px; height: 36px; min-height: 36px; }
    .exact input { min-height: 36px; height: 36px; font-size: 16px; width: 4.8em; }
    .seg.compact button { min-height: 36px; padding: 0 9px; }
    .info { width: 30px; height: 30px; }
    .row-line > input, .row-line > select { min-height: 36px; font-size: 16px; max-width: 170px; }
    .section-card > summary { min-height: 40px; }
    .sec-ico { width: 28px; height: 28px; }
  }
  @media (pointer: coarse) {
    .seg.compact button { min-height: 36px; }
    .step, .reset-btn { width: 38px; height: 38px; min-height: 38px; }
    .exact input { min-height: 38px; height: 38px; font-size: 16px; }
    .info { width: 32px; height: 32px; }
  }
  @media (prefers-reduced-motion: reduce) { .spin { animation: none; } }
</style>
