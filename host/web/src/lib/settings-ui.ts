// Pure helpers behind the settings forms: control choice, number snapping, the
// `when`-revealed grouping and the debounced writer for live settings.
import { settingShown, type ConfigField } from "#core/mod/manifest.ts";

// The sections and per-setting glyph are an optional schema extension: read them without
// requiring the core manifest types to carry them yet.
export interface SectionInfo {
  label: string;
  glyph?: string;
  summary?: string;
  hint?: string;
  count?: boolean;
}
export interface ConfigFieldExt extends ConfigField {
  section?: string;
  glyph?: string;
}
export interface ManifestExt {
  sections?: Record<string, SectionInfo>;
  config?: Record<string, ConfigFieldExt>;
}

export interface SettingNode {
  key: string;
  field: ConfigFieldExt;
  children: SettingNode[];
}

export interface SectionGroup {
  id: string;
  info: SectionInfo;
  /** A bool or Off/On enum in the header; the remaining visible fields are its adjustments. */
  control?: { key: string; field: ConfigFieldExt };
  fields: { key: string; field: ConfigFieldExt }[];
  /** the first shown enum value, or the number of shown settings that are active */
  valueHint: string;
  /** settings hidden by `when`; the section note is shown while this is nonzero */
  hidden: number;
}

/** Segmented control for a few choices, a select when there are many. */
export function enumStyle(field: ConfigField): "seg" | "select" {
  return (field.options?.length ?? 0) <= 4 ? "seg" : "select";
}

export function intBounds(field: ConfigField): { min: number; max: number; step: number } {
  const min = field.min ?? 0;
  const max = field.max ?? 100;
  const step = field.step !== undefined && field.step > 0 ? field.step : 1;
  return { min, max, step };
}

function decimals(value: number): number {
  const [coefficient, exponent = "0"] = String(value).toLowerCase().split("e");
  return Math.max(0, (coefficient.split(".")[1]?.length ?? 0) - Number(exponent));
}

/** Clamp into the field's range and snap to its step, starting from `min`. */
export function normalizeInt(raw: number, field: ConfigField): number {
  const { min, max, step } = intBounds(field);
  const fallback = Number(field.default);
  const value = Number.isFinite(raw) ? raw : Number.isFinite(fallback) ? fallback : min;
  const clamped = Math.min(max, Math.max(min, value));
  let snapped = min + Math.round((clamped - min) / step) * step;
  if (snapped > max) snapped = min + Math.floor((max - min) / step) * step;
  const bounded = Math.min(max, Math.max(min, snapped));
  const precision = Math.min(100, Math.max(decimals(min), decimals(max), decimals(step)));
  return Number(bounded.toFixed(precision));
}

/**
 * Visible fields as a tree: a field whose `when` names exactly one other visible field
 * becomes a child of it, so the settings it reveals render as an indented section.
 */
export function settingGroups(
  config: Record<string, ConfigField>,
  fields: [string, ConfigFieldExt][],
  values: Record<string, unknown>,
): SettingNode[] {
  const visible = new Map<string, SettingNode>();
  for (const [key, field] of fields)
    if (settingShown(config, field, values)) visible.set(key, { key, field, children: [] });

  const parentOf = (key: string, field: ConfigField): string | undefined => {
    const refs = Object.keys(field.when ?? {});
    if (refs.length !== 1) return undefined;
    const parent = refs[0];
    if (parent === key || !visible.has(parent)) return undefined;
    // a cycle in `when` would hang the tree: stop at the first repeat
    const seen = new Set([key]);
    for (let at = visible.get(parent); at; at = at.field.when ? visible.get(Object.keys(at.field.when)[0]) : undefined) {
      if (seen.has(at.key)) return undefined;
      seen.add(at.key);
    }
    return parent;
  };

  const roots: SettingNode[] = [];
  for (const [key, node] of visible) {
    const parent = parentOf(key, node.field);
    if (parent) visible.get(parent)!.children.push(node);
    else roots.push(node);
  }
  return roots;
}

function sectionHint(fields: { key: string; field: ConfigFieldExt }[], values: Record<string, unknown>): string {
  const first = fields.find(({ field }) => field.type === "enum");
  if (!first) return "";
  return String(values[first.key] ?? first.field.default);
}

function activeHint(fields: { key: string; field: ConfigFieldExt }[], values: Record<string, unknown>): string {
  let active = 0;
  for (const { key, field } of fields) {
    const value = values[key] ?? field.default;
    if (field.type === "bool" && value === true) active++;
    else if (field.type === "enum" && String(value) !== "Off") active++;
  }
  return `${active} active`;
}

/**
 * Split settings into schema-defined sections (each a collapsible panel with its own glyph
 * and value hint) and the loose fields, which keep the usual `when` grouping.
 */
export function settingsLayout(
  sections: Record<string, SectionInfo> | undefined,
  config: Record<string, ConfigField>,
  fields: [string, ConfigFieldExt][],
  values: Record<string, unknown>,
): { sections: SectionGroup[]; loose: SettingNode[] } {
  const defs: [string, SectionInfo][] = [];
  if (sections && typeof sections === "object")
    for (const [id, info] of Object.entries(sections))
      if (info && typeof info === "object" && typeof info.label === "string" && info.label.trim())
        defs.push([id, {
          label: info.label,
          ...(typeof info.glyph === "string" ? { glyph: info.glyph } : {}),
          ...(typeof info.summary === "string" ? { summary: info.summary } : {}),
          ...(typeof info.hint === "string" ? { hint: info.hint } : {}),
          ...(info.count === true ? { count: true } : {}),
        }]);
  const known = new Map(defs);
  const bySection = new Map<string, [string, ConfigFieldExt][]>();
  const looseFields: [string, ConfigFieldExt][] = [];
  for (const [key, raw] of fields) {
    const field: ConfigFieldExt = raw ?? ({} as ConfigFieldExt);
    const ext = field as ConfigFieldExt;
    if (typeof ext.section === "string" && known.has(ext.section)) {
      const list = bySection.get(ext.section) ?? [];
      list.push([key, field]);
      bySection.set(ext.section, list);
    } else {
      looseFields.push([key, field]);
    }
  }
  const out: SectionGroup[] = [];
  for (const [id, info] of defs) {
    const all = bySection.get(id) ?? [];
    const shown = all.filter(([, field]) => settingShown(config, field, values))
      .map(([key, field]) => ({ key, field }));
    if (!shown.length) continue;
    const first = shown.find(({ field }) => field.type === "bool" || field.type === "enum");
    const options = first?.field.type === "enum" ? first.field.options ?? [] : [];
    const control = first && (first.field.type === "bool" ||
      (options.length === 2 && options.includes("Off") && options.includes("On"))) ? first : undefined;
    const fields = control ? shown.filter(({ key }) => key !== control.key) : shown;
    const valueHint = info.count ? activeHint(shown, values) : control ? "" : sectionHint(shown, values);
    out.push({ id, info, control, fields, valueHint, hidden: all.length - shown.length });
  }
  return { sections: out, loose: settingGroups(config, looseFields, values) };
}

export interface Timers {
  set(fn: () => void, ms: number): unknown;
  clear(handle: unknown): void;
}

const defaultTimers: Timers = {
  set: (fn, ms) => setTimeout(fn, ms),
  clear: (handle) => clearTimeout(handle as ReturnType<typeof setTimeout>),
};

export interface Debouncer<A extends unknown[]> {
  /** remember the latest call and wait for quiet */
  schedule(...args: A): void;
  /** send the pending call now */
  flush(): void;
  /** drop the pending call */
  cancel(): void;
  readonly pending: boolean;
  readonly waitMs: number;
}

/** Coalesce calls into one trailing call after `waitMs`, or send at once on `flush`. */
export function createDebouncer<A extends unknown[]>(
  send: (...args: A) => void, waitMs: number, timers: Timers = defaultTimers,
): Debouncer<A> {
  let handle: unknown = undefined;
  let latest: A | null = null;
  const clear = () => {
    if (handle !== undefined) { timers.clear(handle); handle = undefined; }
  };
  const flush = () => {
    clear();
    if (!latest) return;
    const args = latest;
    latest = null;
    send(...args);
  };
  return {
    waitMs,
    get pending() { return latest !== null; },
    schedule(...args: A) {
      latest = args;
      clear();
      handle = timers.set(flush, waitMs);
    },
    flush,
    cancel() {
      clear();
      latest = null;
    },
  };
}
