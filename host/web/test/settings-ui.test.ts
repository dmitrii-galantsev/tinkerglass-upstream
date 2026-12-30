import assert from "node:assert/strict";
import { test } from "node:test";
import type { ConfigField } from "../../core/src/mod/manifest.ts";
import { createDebouncer, enumStyle, intBounds, normalizeInt, settingGroups, settingsLayout, type ConfigFieldExt } from "../src/lib/settings-ui.ts";

const intField = (extra: Partial<ConfigField> = {}): ConfigField =>
  ({ type: "int", label: "Level", default: 100, min: 0, max: 200, step: 5, ...extra });

test("enum control: segmented for few options, select for many", () => {
  assert.equal(enumStyle({ type: "enum", label: "A", default: "x", options: ["x", "y"] }), "seg");
  assert.equal(enumStyle({ type: "enum", label: "A", default: "x", options: ["a", "b", "c", "d"] }), "seg");
  assert.equal(enumStyle({ type: "enum", label: "A", default: "x", options: ["a", "b", "c", "d", "e"] }), "select");
  assert.equal(enumStyle({ type: "bool", label: "A", default: true }), "seg");
});

test("int bounds default to 0..100 step 1 and reject non-positive steps", () => {
  assert.deepEqual(intBounds({ type: "int", label: "A", default: 3 }), { min: 0, max: 100, step: 1 });
  assert.deepEqual(intBounds(intField({ min: 10, max: 50, step: 0 })), { min: 10, max: 50, step: 1 });
});

test("int values clamp to range, snap to the step grid and fall back on garbage", () => {
  const f = intField();
  assert.equal(normalizeInt(123, f), 125);
  assert.equal(normalizeInt(-20, f), 0);
  assert.equal(normalizeInt(999, f), 200);
  assert.equal(normalizeInt(101.9, f), 100);
  assert.equal(normalizeInt(34, f), 35);
  assert.equal(normalizeInt(Number.NaN, f), 100);
  assert.equal(normalizeInt(17, intField({ min: 3, max: 23, step: 4 })), 19);
  assert.equal(normalizeInt(0.3, intField({ default: 0, min: 0, max: 1, step: 0.1 })), 0.3);
  assert.equal(normalizeInt(0.26, intField({ default: 0, min: 0, max: 1, step: 0.25 })), 0.25);
  assert.equal(normalizeInt(10, intField({ default: 0, min: 0, max: 10, step: 3 })), 9);
  assert.equal(normalizeInt(22, intField({ default: 3, min: 3, max: 22, step: 4 })), 19);
});

test("settings revealed by `when` nest under their parent; always-shown fields stay on top", () => {
  const config: Record<string, ConfigField> = {
    bandwidth: { type: "enum", label: "Bandwidth", default: "20 MHz", options: ["10 MHz", "20 MHz"] },
    picture_tuning: { type: "enum", label: "Picture tuning", default: "Off", options: ["Off", "On"] },
    saturation: intField({ label: "Saturation", when: { picture_tuning: ["On"] } }),
    contrast: intField({ label: "Contrast", when: { picture_tuning: ["On"] } }),
    multi: { type: "string", label: "Mixed", default: "", when: { picture_tuning: ["On"], bandwidth: ["10 MHz"] } },
  };
  const fields = Object.entries(config);

  const off = settingGroups(config, fields, {});
  assert.deepEqual(off.map((g) => g.key), ["bandwidth", "picture_tuning"]);
  assert.equal(off[1].children.length, 0);

  const on = settingGroups(config, fields, { picture_tuning: "On", bandwidth: "10 MHz" });
  assert.deepEqual(on.map((g) => g.key), ["bandwidth", "picture_tuning", "multi"]);
  const parent = on.find((g) => g.key === "picture_tuning")!;
  assert.deepEqual(parent.children.map((c) => c.key), ["saturation", "contrast"]);
  // a field gated by two settings is not a child of just one of them
  assert.equal(on.find((g) => g.key === "multi")!.children.length, 0);

  // a child listed before its parent still lands in the parent's group, in schema order
  const reordered = settingGroups(config, [fields[2], fields[1], fields[0], fields[3], fields[4]], { picture_tuning: "On" });
  assert.ok(reordered.some((g) => g.key === "picture_tuning" && g.children.map((c) => c.key).join(",") === "saturation,contrast"));
  assert.equal(reordered.some((g) => g.key === "saturation"), false);
});

test("sections: a bool or Off/On enum owns the header and the other visible fields are adjustments", () => {
  const config: Record<string, ConfigFieldExt> = {
    bandwidth: { type: "enum", label: "Bandwidth", default: "20 MHz", options: ["10 MHz", "20 MHz"] },
    picture_tuning: { type: "enum", label: "Picture tuning", default: "Off", options: ["Off", "On"], section: "picture", glyph: "picture" },
    saturation: { ...intField({ label: "Saturation", default: 100, unit: "%" }), section: "picture", glyph: "saturation", when: { picture_tuning: ["On"] } },
    contrast: { ...intField({ label: "Contrast", default: 100, unit: "%" }), section: "picture", glyph: "contrast", when: { picture_tuning: ["On"] } },
    picture_calm: { type: "enum", label: "Picture calm", default: "Off", options: ["Off", "On"], section: "picture", glyph: "calm", when: { picture_tuning: ["On"] } },
    unknown: { ...intField({ label: "Loose" }), section: "nope", glyph: "gamma" },
  };
  const fields = Object.entries(config);
  const sections = { picture: { label: "Picture tuning", glyph: "picture", summary: "Your own picture adjustments", hint: "On to adjust colour, contrast, brightness, gamma, calm" } };

  const off = settingsLayout(sections, config, fields, {});
  assert.equal(off.sections.length, 1);
  const picture = off.sections[0];
  assert.equal(picture.id, "picture");
  assert.equal(picture.info.label, "Picture tuning");
  assert.equal(picture.info.glyph, "picture");
  assert.equal(picture.info.summary, "Your own picture adjustments");
  assert.equal(picture.control?.key, "picture_tuning");
  assert.equal(picture.valueHint, "");
  assert.equal(picture.hidden, 3);
  assert.equal(picture.info.hint, "On to adjust colour, contrast, brightness, gamma, calm");
  assert.deepEqual(picture.fields, []);
  // unknown section ids stay with the loose settings, with their glyph intact
  assert.deepEqual(off.loose.map((n) => n.key), ["bandwidth", "unknown"]);

  const on = settingsLayout(sections, config, fields, { picture_tuning: "On", saturation: 120 });
  const shown = on.sections[0];
  assert.equal(shown.control?.key, "picture_tuning");
  assert.equal(shown.hidden, 0);
  assert.equal(shown.valueHint, "");
  assert.deepEqual(shown.fields.map((f) => f.key), ["saturation", "contrast", "picture_calm"]);
  assert.deepEqual(shown.fields.map((f) => f.field.glyph), ["saturation", "contrast", "calm"]);

  const boolConfig: Record<string, ConfigFieldExt> = {
    enabled: { type: "bool", label: "On", default: true, section: "s" },
    level: { ...intField({ label: "Level" }), section: "s" },
  };
  const bools = settingsLayout({ s: { label: "Controls", glyph: "settings" } }, boolConfig, Object.entries(boolConfig), {});
  assert.equal(bools.sections[0].control?.key, "enabled");
  assert.deepEqual(bools.sections[0].fields.map((f) => f.key), ["level"]);

  const enumConfig: Record<string, ConfigFieldExt> = {
    mode: { type: "enum", label: "Mode", default: "A", options: ["A", "B"], section: "s" },
    enabled: { type: "bool", label: "Enabled", default: true, section: "s" },
  };
  const enums = settingsLayout({ s: { label: "Mode" } }, enumConfig, Object.entries(enumConfig), {});
  assert.equal(enums.sections[0].control, undefined);
  assert.equal(enums.sections[0].valueHint, "A");
  assert.deepEqual(enums.sections[0].fields.map((f) => f.key), ["mode", "enabled"]);
  // a section with no visible fields is omitted
  const empty = settingsLayout(sections, config, fields, {});
  const hiddenOnly: Record<string, ConfigFieldExt> = { x: { ...intField({ label: "X" }), section: "picture", when: { picture_tuning: ["On"] } } };
  assert.equal(settingsLayout(sections, hiddenOnly, Object.entries(hiddenOnly), { picture_tuning: "Off" }).sections.length, 0);
  assert.equal(empty.sections.length, 1);
});

test("section count includes only shown active bools and enums, and hidden drives the note", () => {
  const config: Record<string, ConfigFieldExt> = {
    click: { type: "enum", label: "Click", default: "Phase impulses", options: ["Off", "Phase impulses"], section: "signal" },
    enabled: { type: "bool", label: "Enabled", default: true, section: "signal" },
    disabled: { type: "bool", label: "Disabled", default: false, section: "signal" },
    conditional: { type: "bool", label: "Conditional", default: false, section: "signal", when: { click: ["Off"] } },
    level: { ...intField({ label: "Level" }), section: "signal" },
  };
  const sections = { signal: { label: "Signal filters", count: true, hint: "Shown while fields are hidden" } };
  const initial = settingsLayout(sections, config, Object.entries(config), {}).sections[0];
  assert.equal(initial.valueHint, "2 active");
  assert.equal(initial.hidden, 1);
  assert.equal(initial.info.hint, "Shown while fields are hidden");

  const off = settingsLayout(sections, config, Object.entries(config), { click: "Off" }).sections[0];
  assert.equal(off.valueHint, "1 active");
  assert.equal(off.hidden, 0);
});

test("debouncer coalesces rapid calls, sends only the latest after the wait, and flushes or cancels", () => {
  let now: { fn: () => void; ms: number; id: number } | null = null;
  let next = 0;
  const timers = {
    set(fn: () => void, ms: number) { now = { fn, ms, id: ++next }; this.lastMs = ms; return now.id; },
    clear(handle: unknown) { if (now?.id === handle) now = null; },
    lastMs: 0,
  };
  const sent: number[] = [];
  const d = createDebouncer((value: number) => sent.push(value), 250, timers);
  assert.equal(d.waitMs, 250);
  assert.equal(d.pending, false);

  d.schedule(1);
  d.schedule(2);
  d.schedule(3);
  assert.equal(d.pending, true);
  assert.equal(timers.lastMs, 250);
  assert.equal(now !== null, true);
  now!.fn();
  assert.deepEqual(sent, [3]);
  assert.equal(d.pending, false);

  d.schedule(4);
  d.flush();
  assert.deepEqual(sent, [3, 4]);
  assert.equal(now, null);
  assert.equal(d.pending, false);

  d.schedule(5);
  d.cancel();
  d.flush();
  assert.deepEqual(sent, [3, 4]);
  assert.equal(d.pending, false);
});
