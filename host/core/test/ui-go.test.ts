// `tg ui go` moves; it must not change a setting on the way (it once toggled a switch it was sent to).
import assert from "node:assert/strict";
import { test } from "node:test";
import { UiDriver, type UiItem, type UiState, type UiTransport } from "../src/ui.ts";
import type { KeyName } from "../src/input.ts";

interface Row { label: string; kind: string; value?: string; options?: string[]; page?: Row[] }

/** The console as tg_ui reports it: a rail, a tab's rows, pages behind `submenu` rows; every key counted. */
class Console implements UiTransport {
  tab = 1;
  focus: "rail" | "content" = "rail";
  page: Row | null = null;
  sel = 0;
  keys = 0;
  oks = 0;
  readonly tabs: { label: string; rows: Row[] }[];
  constructor(tabs: { label: string; rows: Row[] }[]) { this.tabs = tabs; }

  private rows(): Row[] { return this.page ? this.page.page! : this.tabs[this.tab].rows; }

  state(): UiState {
    const items: UiItem[] = this.rows().map((r, index) => ({ index, kind: r.kind, selectable: true, danger: false, label: r.label,
      value: r.value ?? "", detail: "", tag: "", options: r.options ?? [] }));
    const tab = this.tabs[this.tab].label;
    return { req: "r", seq: this.keys, pid: 7, app: "core.settings", open: true, alive: true, keys: this.keys, dropped: 0, view: "pane",
      focus: this.focus, page: !!this.page, tab: this.tab, rail: this.tabs.map((t) => ({ label: t.label, value: "" })), screen: "",
      title: this.page?.label ?? tab, text: "", note: "", noteFailed: false, status: "", hint: "", sel: this.focus === "content" ? this.sel : -1,
      items, fields: {}, modal: null, path: this.page ? [tab, this.page.label] : [tab] };
  }

  private key(k: KeyName) {
    this.keys++;
    const rows = this.rows(), row = rows[this.sel];
    if (this.focus === "rail") {
      if (k === "DOWN") this.tab = Math.min(this.tab + 1, this.tabs.length - 1);
      if (k === "UP") this.tab = Math.max(this.tab - 1, 0);
      if (k === "RIGHT" || k === "OK") { this.focus = "content"; this.sel = 0; }
      return;
    }
    if (k === "DOWN") this.sel = Math.min(this.sel + 1, rows.length - 1);
    if (k === "UP") this.sel = Math.max(this.sel - 1, 0);
    if (k === "BACK") {
      if (this.page) { this.page = null; this.sel = 0; } else this.focus = "rail";
    }
    if (k === "OK") {
      this.oks++;
      if (row.kind === "submenu") { this.page = row; this.sel = 0; }
      if (row.kind === "toggle") row.value = row.value === "1" ? "0" : "1";
    }
    if (k === "RIGHT" && row.kind === "choice") row.value = row.options![(row.options!.indexOf(row.value!) + 1) % row.options!.length];
  }

  read = async () => this.state();
  press = async (keys: KeyName[]) => {
    for (const k of keys) this.key(k);
    return { done: keys.length, state: this.state() };
  };
  launch = async () => {};
  end = async () => {};
}

const goggles = () => new Console([
  { label: "Home", rows: [{ label: "Note", kind: "alert" }] },
  { label: "Mods", rows: [
    { label: "Analog FPV", kind: "submenu", page: [
      { label: "Band and channel", kind: "submenu", page: [] },
      { label: "Auto record", kind: "toggle", value: "1" },
      { label: "Bandwidth", kind: "choice", value: "20 MHz", options: ["10 MHz", "20 MHz"] },
    ] },
    { label: "Network", kind: "submenu", page: [
      { label: "Network", kind: "toggle", value: "0" },
      { label: "Sync clock", kind: "action" },
    ] },
  ] },
]);

const valueOf = (c: Console, page: string, label: string) =>
  c.tabs[1].rows.find((r) => r.label === page)!.page!.find((r) => r.label === label)!.value;

test("go to a switch, a choice or an action selects it and presses nothing on it", async () => {
  for (const [path, page, label] of [["Mods/Analog FPV/Auto record", "Analog FPV", "Auto record"], ["Mods/Analog FPV/Bandwidth", "Analog FPV", "Bandwidth"],
    ["Mods/Network/Network", "Network", "Network"], ["Mods/Network/Sync clock", "Network", "Sync clock"]]) {
    const c = goggles();
    const before = valueOf(c, page, label);
    const s = await new UiDriver(c).go(path);
    assert.equal(s.path.join("/"), `Mods/${page}`, path);
    assert.equal(s.items.find((i) => i.index === s.sel)?.label, label, path);
    assert.equal(valueOf(c, page, label), before, `${path}: value unchanged`);
    assert.equal(c.oks, 1, `${path}: the one OK opened the page`);
  }
});

test("go still opens pages, the last one included", async () => {
  const c = goggles();
  const s = await new UiDriver(c).go("Mods/Analog FPV");
  assert.equal(s.path.join("/"), "Mods/Analog FPV");
  assert.equal(c.oks, 1);
});

test("a row that is not a page in the middle of a path is refused before any press on it", async () => {
  const c = goggles();
  await assert.rejects(new UiDriver(c).go("Mods/Analog FPV/Auto record/More"), /"Auto record" is a toggle, not a page/);
  assert.equal(valueOf(c, "Analog FPV", "Auto record"), "1");
});
