<script lang="ts">
  import OriginLinks from "./OriginLinks.svelte";
  import { untrack, type Component } from "svelte";
  import { resolve } from "$app/paths";
  import { app } from "#web/app.svelte.ts";
  import { device } from "#core/contract.ts";
  import { needsReload, parseConfig, settingShown, type Manifest } from "#core/mod/manifest.ts";
  import { safeModLink } from "#web/mod-catalog.ts";
  import type { InstalledMods } from "#core/mod/installed.ts";
  import { modSource } from "#core/mod/source.ts";
  import AvailableMod from "./AvailableMod.svelte";
  import ExternalPanel from "./ExternalPanel.svelte";
  import Icon, { type IconName } from "./Icon.svelte";

  let { id, version, manifest, snapshot, active = true, compact = false, ondirty }: { id: string; version: string; manifest?: Manifest; snapshot: InstalledMods | null; active?: boolean; compact?: boolean; ondirty?: (dirty: boolean) => void } = $props();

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
    !manifest?.config ? [] : Object.entries(manifest.config).filter(([k]) => !legacyPanel || !panel?.handles?.includes(k)),
  );

  type Value = boolean | string | number;
  let values = $state<Record<string, Value>>({});
  let savedValues = $state<Record<string, Value>>({});
  let changed = $state<string[]>([]);   // keys edited since the last load or save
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

  // as the goggles store them (they check each value against the installed schema)
  const stored = (v: Value) => (typeof v === "boolean" ? (v ? "1" : "0") : String(v));
  const only = (keys: string[]) => Object.fromEntries(keys.map((k) => [k, stored(values[k])]));
  // a live setting (the mod picks it up by itself) is saved at once, on its own; the others wait
  // for Save. Each save sends only its keys: the goggles merge them with the rest.
  const edit = (key: string, v: Value, commit = true) => {
    values[key] = v;
    if (manifest?.config?.[key]?.live) {
      if (!commit) return;
      changed = changed.filter((k) => k !== key);
      void app.setConfig(id, only([key]));
    } else if (!changed.includes(key)) changed = [...changed, key];
  };
  const save = () => {
    const keys = changed;
    changed = [];
    void app.setConfig(id, only(keys)).then(() => { if (!app.error) savedValues = { ...values }; });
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
      for (const k of changed) fresh[k] = values[k];       // keep what is being edited
      values = fresh;
    }, () => {});
  });

  async function upload(slot: { file: string; max_kb: number }, input: HTMLInputElement) {
    const f = input.files?.[0];
    if (!f) return;
    if (f.size > slot.max_kb * 1024) { app.error = `${f.name} is larger than ${slot.max_kb} KB`; return; }
    await app.setData(id, slot.file, new Uint8Array(await f.arrayBuffer()));
    input.value = "";
  }
</script>

<AvailableMod {id} {manifest} {version} {source} tag={installed?.release?.identity.tag}
  detailHref={resolve("/mod/installed/[id]", { id })}
  local={!!installed?.local} {compact}>
  {#if !compact && installed}<OriginLinks origin={snapshot?.origins?.mods[id]} release={installed.release?.identity}
    fallback={installed.local ? "Local archive, source not recorded" : "Older install or dev push, source not recorded"} />{/if}
  {#if !compact && manifest?.links?.companions?.length}
    <p class="small">Works with: {#each manifest.links.companions as c, i (c.url)}{i ? ", " : ""}{#if safeModLink(c.url)}<a href={safeModLink(c.url) ?? undefined}>{c.label}</a>{:else}{c.label}{/if}{/each}</p>
  {/if}

  {#if !compact}<hr class="mod-divider" />{/if}

  {#if !compact && !hasPanel && !loadingPanel}
    <div class="save-pill">
      {#if saveMode === "dirty"}
        <span class="pill warn">Unsaved changes</span>
      {:else if justSaved}
        <span class="pill ok"><Icon name="check" size={14} /> Saved</span>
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
  {:else if active && legacyPanel && panel && manifest}
    <panel.default {manifest} />
  {:else if panelError}
    <p class="small" role="alert">The panel failed to load: {panelError} Generic settings are shown instead.</p>
  {:else if panelDeclared && !loadingPanel}
    <p class="small muted">This mod's panel is not stored on the goggles; install it again to use it. Generic settings are shown instead.</p>
  {/if}

  {#if loadingPanel}
    <p class="small muted" role="status">Loading…</p>
  {/if}

  {#if !hasPanel && !loadingPanel && manifest && fields.length}
    <form class="stack fields" class:compact onsubmit={(e) => { e.preventDefault(); save(); }}>
      {#each fields.filter(([, f]) => settingShown(manifest.config!, f, values)) as [key, f] (key)}
        <div class="field">
          {#if f.type === "bool"}
            <label class="check"><input type="checkbox" id="{id}-{key}" checked={!!values[key]} onchange={(e) => edit(key, e.currentTarget.checked)} /> {f.label}</label>
          {:else if f.type === "enum"}
            <label class="small">{f.label}
              <select id="{id}-{key}" value={String(values[key] ?? f.default)} onchange={(e) => edit(key, e.currentTarget.value)}>
                {#each f.options ?? [] as o (o)}<option>{o}</option>{/each}
              </select></label>
          {:else if f.type === "int"}
            <label class="small">{f.label} <span class="muted">{values[key] ?? f.default}{f.unit ?? ""}</span>
              <input id="{id}-{key}" type="range" min={f.min ?? 0} max={f.max ?? 100} step={f.step ?? 1}
                value={Number(values[key] ?? f.default)} oninput={(e) => edit(key, Number(e.currentTarget.value), false)}
                onchange={(e) => edit(key, Number(e.currentTarget.value))} /></label>
          {:else if f.type === "pin"}
            <label class="small">{f.label}
              <input id="{id}-{key}" type="password" inputmode="numeric" pattern="[0-9]*" maxlength={device.limits.settings_pin_digits}
                value={String(values[key] ?? f.default)} autocomplete="off" oninput={(e) => edit(key, e.currentTarget.value, false)}
                onchange={(e) => edit(key, e.currentTarget.value)} /></label>
          {:else}
            <label class="small">{f.label}
              <input id="{id}-{key}" type={f.secret ? "password" : "text"} value={String(values[key] ?? f.default)} oninput={(e) => edit(key, e.currentTarget.value, false)}
                onchange={(e) => edit(key, e.currentTarget.value)} /></label>
          {/if}
          {#if f.help}
            {#if compact}
              <details class="help">
                <summary aria-label={`About ${f.label}`} title={f.help}><Icon name="info" size={13} /></summary>
                <span class="help-text">{f.help}</span>
              </details>
            {:else}
              <span class="small muted">{f.help}</span>
            {/if}
          {/if}
        </div>
      {/each}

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

  {#if !compact && !hasPanel && !loadingPanel && (saveMode === "auto" || (saveMode === "manual" && !dirty))}
    <p class="small muted save-hint">
      {#if saveMode === "auto"}
        Changes apply and save to the goggles immediately.
      {:else}
        Changes are saved only when you click Save.
      {/if}
    </p>
  {/if}
</AvailableMod>

<style>
  .mod-divider { width: 100%; margin: 0; border: 0; border-top: 1px solid var(--line); }
  .tight { gap: 5px; }
  /* the save state swaps text in place: the pill keeps its width, so nothing moves */
  .save-pill { display: flex; justify-content: flex-end; }
  .save-pill .pill { min-width: 8em; justify-content: center; }
  .fields { gap: 14px; }
  .field { display: grid; gap: 4px; max-width: 460px; }
  label.small { display: grid; gap: 5px; font-weight: 560; }
  .save-bar { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 10px 14px;
    padding: 12px 14px; border-radius: var(--r-sm); background: var(--warn-soft);
    border: 1px solid color-mix(in srgb, var(--warn) 30%, transparent); }
  .save-hint { display: inline-flex; align-items: center; gap: 6px; padding-top: 2px; }
  .fields.compact { gap: 0; }
  .fields.compact .field {
    position: relative; display: flex; align-items: center; min-height: 38px; max-width: none; padding: 2px 0 2px 20px;
    border-bottom: 1px solid color-mix(in srgb, var(--line) 65%, transparent);
  }
  .fields.compact .field:last-of-type { border-bottom: 0; }
  .fields.compact .field > label {
    flex: 1; min-width: 0; display: grid; grid-template-columns: minmax(0, 1fr) minmax(120px, 44%); align-items: center;
    gap: 8px; margin: 0; font-size: 13px; line-height: 1.25;
  }
  .fields.compact .field > label:has(> span) { grid-template-columns: minmax(0, 1fr) minmax(100px, 38%) auto; }
  .fields.compact .field > label > select,
  .fields.compact .field > label > input[type="text"],
  .fields.compact .field > label > input[type="password"] {
    grid-column: 2; grid-row: 1; width: 100%; min-width: 0; min-height: 34px; padding: 5px 8px; font-size: 13px;
  }
  .fields.compact .field > label > span {
    grid-column: 3; grid-row: 1; min-width: 52px; text-align: right; white-space: nowrap; font-variant-numeric: tabular-nums;
  }
  .fields.compact .field > label > input[type="range"] { grid-column: 2; grid-row: 1; width: 100%; height: 34px; margin: 0; }
  .fields.compact .field > label.check { grid-template-columns: minmax(0, 1fr) auto 34px; padding-block: 0; cursor: pointer; }
  .fields.compact .field > label.check > input { grid-column: 2; grid-row: 1; margin: 0; }
  .fields.compact .field > label.check::after { content: "Off"; grid-column: 3; grid-row: 1; color: var(--muted); font-size: 12px; text-align: right; }
  .fields.compact .field > label.check:has(input:checked)::after { content: "On"; color: var(--ink); }
  .fields.compact .help { position: absolute; left: 0; top: 50%; transform: translateY(-50%); color: var(--muted); }
  .fields.compact .help summary { display: inline-flex; min-height: 24px; padding: 3px; cursor: help; list-style: none; }
  .fields.compact .help summary::-webkit-details-marker { display: none; }
  .fields.compact .help[open] summary { color: var(--accent); }
  .fields.compact .help summary:focus-visible { outline: 2px solid var(--accent); outline-offset: 1px; border-radius: 3px; }
  .fields.compact .help-text {
    position: absolute; z-index: 5; left: 0; top: calc(100% + 4px); width: min(340px, 75vw); padding: 8px 10px;
    border: 1px solid var(--line-strong); border-radius: var(--r-sm); background: var(--surface); color: var(--ink);
    box-shadow: var(--shadow); font-size: 12px; line-height: 1.45; font-weight: 400; white-space: normal;
  }
  .fields.compact .save-bar { margin-top: 8px; }
  @media (pointer: coarse), (max-width: 600px) {
    .fields.compact .field { min-height: 46px; }
    .fields.compact .field > label { grid-template-columns: minmax(0, 1fr) minmax(140px, 52%); font-size: 14px; }
    .fields.compact .field > label:has(> span) { grid-template-columns: minmax(0, 1fr) minmax(100px, 42%) auto; }
    .fields.compact .field > label.check { grid-template-columns: minmax(0, 1fr) auto 34px; }
    .fields.compact .field > label > select,
    .fields.compact .field > label > input[type="text"],
    .fields.compact .field > label > input[type="password"] { min-height: 44px; font-size: 16px; }
    .fields.compact .field > label > input[type="range"] { height: 44px; }
  }
</style>
