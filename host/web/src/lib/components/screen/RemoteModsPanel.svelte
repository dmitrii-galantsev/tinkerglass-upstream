<script lang="ts">
  import { untrack } from "svelte";
  import type { RemoteConfig, RemoteConfigField, RemoteConfigMod } from "#web/network-remote.ts";
  import { modIcon } from "#web/stack.ts";
  import Icon from "../Icon.svelte";
  import networkMod from "../../../../../../mods/network/mod.json" with { type: "json" };

  let { config, error = "", saving = false, onsave, onrefresh, guiUrl }: {
    config: RemoteConfig | null;
    error?: string;
    saving?: boolean;
    onsave: (mod: string, values: Record<string, string>) => Promise<unknown>;
    onrefresh?: () => void;
    guiUrl?: string;
  } = $props();

  let selectedId = $state<string | null>(null);
  let values = $state<Record<string, string>>({});
  let savedValues = $state<Record<string, string>>({});
  let changed = $state<string[]>([]);
  let busy = $state(false);

  const locked = $derived(saving || busy);
  const mods = $derived(config?.mods ?? []);
  const current = $derived(mods.find((m) => m.id === selectedId) ?? null);
  const hasDirty = $derived(changed.length > 0);

  $effect(() => {
    if (!mods.length) { selectedId = null; return; }
    if (selectedId && mods.some((m) => m.id === selectedId)) return;
    const pick = mods.find((m) => m.id === "analog") ?? mods.find((m) => m.id !== networkMod.id && m.fields.length) ?? mods[0];
    selectedId = pick.id;
    changed = [];
  });

  $effect(() => {
    const mod = current;
    if (!mod) return;
    const fresh: Record<string, string> = {};
    for (const f of mod.fields) {
      if (f.secret || f.type === "pin") continue;
      fresh[f.key] = f.value ?? "";
    }
    savedValues = { ...fresh };
    untrack(() => {
      for (const key of changed) if (values[key] !== undefined) fresh[key] = values[key];
    });
    values = fresh;
  });

  function editable(mod: RemoteConfigMod, field: RemoteConfigField) {
    return mod.id !== networkMod.id && !field.secret && field.type !== "pin";
  }

  function shown(field: RemoteConfigField) {
    if (!field.when) return true;
    return Object.entries(field.when).every(([ref, allowed]) => allowed.includes(values[ref] ?? ""));
  }

  function pickMod(id: string) {
    if (locked || (hasDirty && id !== selectedId)) return;
    selectedId = id;
    changed = [];
  }

  async function save(keys: string[]) {
    const mod = current;
    if (!mod || locked || !keys.length) return;
    const payload: Record<string, string> = {};
    for (const key of keys) payload[key] = values[key] ?? "";
    busy = true;
    try {
      await onsave(mod.id, payload);
      savedValues = { ...savedValues, ...payload };
      changed = changed.filter((key) => !keys.includes(key));
    } catch {
      // The page shows the transient result; a failed live edit also needs a manual retry.
      changed = [...new Set([...changed, ...keys])];
    } finally {
      busy = false;
    }
  }

  function edit(key: string, value: string, commit = true) {
    if (!current) return;
    const field = current.fields.find((f) => f.key === key);
    if (!field) return;
    values[key] = value;
    if (field.live) {
      if (!commit) return;
      changed = changed.filter((k) => k !== key);
      void save([key]);
    } else if (!changed.includes(key)) {
      changed = [...changed, key];
    }
  }

  function discard() {
    values = { ...savedValues };
    changed = [];
  }
</script>

{#if !config && !error}
  <p class="small muted" role="status">Loading settings…</p>
{:else if !config}
  <div class="stack tight">
    <p class="small err" role="alert">{error}</p>
    {#if onrefresh}<div><button type="button" class="sm" onclick={onrefresh}>Retry</button></div>{/if}
  </div>
{:else if mods.length}
  <div class="mods-list" role="group" aria-label="Installed mods">
    {#each mods as mod (mod.id)}
      {@const active = mod.id === selectedId}
      <button type="button" class="modtab" class:active aria-pressed={active} disabled={locked || (hasDirty && !active)}
        title={hasDirty && !active ? "Save or discard changes before switching mods" : undefined} onclick={() => pickMod(mod.id)}>
        <Icon name={modIcon({ id: mod.id })} size={15} />
        <span class="name">{mod.name}</span>
      </button>
    {/each}
  </div>
  {#if hasDirty}<p class="small muted switch-note">Save or discard changes before switching mods.</p>{/if}
  {#if error}<p class="small err" role="alert">{error}</p>{/if}
  {#if current}
    {#if current.id === networkMod.id}
      <p class="blocked small muted">
        Network settings stay on the goggles' GUI.
        {#if guiUrl}<a href={guiUrl} target="_blank" rel="noopener noreferrer">Open goggle GUI</a>{/if}
      </p>
    {/if}
    {#if current.fields.length}
      <form class="stack fields compact" onsubmit={(e) => { e.preventDefault(); void save(changed); }}>
        {#each current.fields.filter(shown) as f (f.key)}
          {@const canEdit = editable(current, f)}
          <div class="field" class:readonly={!canEdit}>
            {#if f.type === "bool"}
              <label class="check">
                <input type="checkbox" id="remote-{current.id}-{f.key}" checked={(values[f.key] ?? "0") === "1"}
                  disabled={locked || !canEdit}
                  onchange={(e) => edit(f.key, e.currentTarget.checked ? "1" : "0")} /> {f.label}
              </label>
            {:else if f.type === "enum"}
              <label>
                {f.label}
                <select id="remote-{current.id}-{f.key}" value={values[f.key] ?? f.options?.[0] ?? ""}
                  disabled={locked || !canEdit}
                  onchange={(e) => edit(f.key, e.currentTarget.value)}>
                  {#each f.options ?? [] as o (o)}<option value={o}>{o}</option>{/each}
                </select>
              </label>
            {:else if f.type === "int"}
              <label>
                {f.label}
                <span class="val">{values[f.key] ?? "0"}{f.unit ?? ""}</span>
                <input type="range" id="remote-{current.id}-{f.key}" min={f.min ?? 0} max={f.max ?? 100} step={f.step ?? 1}
                  value={Number(values[f.key] ?? f.min ?? 0)} disabled={locked || !canEdit}
                  oninput={(e) => edit(f.key, e.currentTarget.value, false)}
                  onchange={(e) => edit(f.key, e.currentTarget.value)} />
              </label>
            {:else if f.secret || f.type === "pin"}
              <span class="flabel">{f.label}</span>
              <span class="fval mono">{f.type === "pin" ? "****" : f.set ? "Set" : "Not set"}</span>
            {:else}
              <label>
                {f.label}
                <input id="remote-{current.id}-{f.key}" type={f.secret ? "password" : "text"} value={values[f.key] ?? ""}
                  disabled={locked || !canEdit}
                  oninput={(e) => edit(f.key, e.currentTarget.value, false)}
                  onchange={(e) => edit(f.key, e.currentTarget.value)} />
              </label>
            {/if}
          </div>
        {/each}
        {#if hasDirty}
          <div class="save-bar">
            <span class="small">Unsaved changes.</span>
            <div class="row">
              <button type="button" class="ghost" onclick={discard} disabled={locked}>Discard</button>
              <button type="submit" class="primary" disabled={locked}>{busy ? "Saving…" : "Save"}</button>
            </div>
          </div>
        {/if}
      </form>
    {:else}
      <p class="small muted">This mod has no settings.</p>
    {/if}
  {/if}
{:else}
  <p class="small muted">No editable settings are installed.</p>
{/if}

<style>
  .mods-list { display: flex; flex-wrap: wrap; gap: 4px; margin-bottom: 8px; }
  .modtab {
    min-height: 36px; padding: 4px 12px; border-radius: 999px; border: 1px solid var(--line);
    background: var(--surface-2); color: var(--ink); font: 620 15px/1.1 var(--f-ui); gap: 6px;
  }
  .modtab:hover:not(:disabled) { border-color: var(--accent); color: var(--accent); background: var(--surface); }
  .modtab.active { border-color: var(--accent); background: var(--accent-soft); color: var(--accent); }
  .modtab .name { max-width: 18ch; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .blocked { margin: 0 0 8px; }
  .switch-note { margin: 0 0 8px; }
  .err { margin: 0 0 8px; color: var(--bad); }
  .fields.compact { gap: 0; }
  .fields.compact .field {
    position: relative; display: flex; align-items: center; min-height: 38px; max-width: none; padding: 2px 0;
    border-bottom: 1px solid color-mix(in srgb, var(--line) 65%, transparent);
  }
  .fields.compact .field:last-of-type { border-bottom: 0; }
  .fields.compact .field > label {
    flex: 1; min-width: 0; display: grid; grid-template-columns: minmax(0, 1fr) minmax(120px, 44%); align-items: center;
    gap: 8px; margin: 0; font-size: 15px; line-height: 1.25;
  }
  .fields.compact .field > label:has(> span) { grid-template-columns: minmax(0, 1fr) minmax(100px, 38%) auto; }
  .fields.compact .field > label > select,
  .fields.compact .field > label > input[type="text"],
  .fields.compact .field > label > input[type="password"] {
    grid-column: 2; grid-row: 1; width: 100%; min-width: 0; min-height: 38px; padding: 5px 8px; font-size: 15px;
  }
  .fields.compact .field > label > span {
    grid-column: 3; grid-row: 1; min-width: 52px; text-align: right; white-space: nowrap; font-variant-numeric: tabular-nums;
    color: var(--muted); font-size: 14px;
  }
  .fields.compact .field > label > input[type="range"] { grid-column: 2; grid-row: 1; width: 100%; height: 34px; margin: 0; }
  .fields.compact .field > label.check { grid-template-columns: minmax(0, 1fr) auto 34px; padding-block: 0; cursor: pointer; }
  .fields.compact .field > label.check > input { grid-column: 2; grid-row: 1; margin: 0; }
  .fields.compact .field > label.check::after { content: "Off"; grid-column: 3; grid-row: 1; color: var(--muted); font-size: 14px; text-align: right; }
  .fields.compact .field > label.check:has(input:checked)::after { content: "On"; color: var(--ink); }
  .fields.compact .field.readonly { justify-content: space-between; gap: 10px; }
  .fields.compact .field.readonly > label, .fields.compact .field.readonly input, .fields.compact .field.readonly select { opacity: 0.65; }
  .fields.compact .field.readonly > label.check { cursor: default; }
  .fields.compact .flabel { font-size: 15px; line-height: 1.25; min-width: 0; }
  .fields.compact .fval { margin-left: auto; color: var(--muted); font-size: 14px; white-space: nowrap; }
  .fields.compact .save-bar { margin-top: 8px; }
  .save-bar {
    display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 10px 14px;
    padding: 10px 12px; border-radius: var(--r-sm); background: var(--warn-soft);
    border: 1px solid color-mix(in srgb, var(--warn) 30%, transparent);
  }
  @media (pointer: coarse), (max-width: 600px) {
    .modtab { min-height: 44px; }
    .fields.compact .field { min-height: 46px; }
    .fields.compact .field > label { grid-template-columns: minmax(0, 1fr) minmax(140px, 52%); font-size: 16px; }
    .fields.compact .flabel { font-size: 16px; }
    .modtab { font-size: 16px; }
    .fields.compact .field > label:has(> span) { grid-template-columns: minmax(0, 1fr) minmax(100px, 42%) auto; }
    .fields.compact .field > label.check { grid-template-columns: minmax(0, 1fr) auto 34px; }
    .fields.compact .field > label > select,
    .fields.compact .field > label > input[type="text"],
    .fields.compact .field > label > input[type="password"] { min-height: 44px; font-size: 16px; }
    .fields.compact .field > label > span, .fields.compact .field > label.check::after { font-size: 14px; }
    .fields.compact .field > label > input[type="range"] { height: 44px; }
  }
  /* a phone on its side has the width for two columns of settings */
  @media (orientation: landscape) and (max-height: 520px) {
    .fields.compact { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); column-gap: 20px; }
    .fields.compact .save-bar { grid-column: 1 / -1; }
  }
</style>
